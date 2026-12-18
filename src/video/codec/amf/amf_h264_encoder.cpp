module;
#include <windows.h>
#include <d3d11.h>
#include <core/Factory.h>
#include <components/ColorSpace.h>
#include <components/VideoEncoderVCE.h>
#include <QLoggingCategory>
#include <QScopeGuard>

module kivovik.video:native_amf;

import kivovik.video;
import :amf_output;
import :frame_payload;
import :h264_au_tracker;
import std;

namespace kivovik::native_amf {
using namespace std::chrono_literals;

constexpr std::span<const std::byte> stripFiller(std::span<const std::byte> bytes)
{
    // Read the filler RBSP from the end so the coded picture is never scanned.
    auto end = bytes.size();
    for (;;) {
        auto offset = end;
        while (offset && bytes[offset - 1] == std::byte{}) --offset;
        if (!offset || bytes[--offset] != std::byte{0x80}) break;
        while (offset && bytes[offset - 1] == std::byte{0xff}) --offset;
        if (offset < 4 || (std::to_integer<unsigned>(bytes[offset - 1]) & 31) != 12
            || bytes[offset - 2] != std::byte{1} || bytes[offset - 3] != std::byte{}
            || bytes[offset - 4] != std::byte{}) break;
        end = offset - 4;
        if (end && bytes[end - 1] == std::byte{}) --end;
    }
    return bytes.first(end);
}

static_assert(stripFiller(std::array{std::byte{0x65}, std::byte{0}, std::byte{0}, std::byte{1},
    std::byte{12}, std::byte{0xff}, std::byte{0x80}}).size() == 1);

class AmfH264Encoder final : public VideoEncoderBackend {
public:
    AmfH264Encoder(amf::AMFFactory& factory, std::shared_ptr<amf::AMFContext> context,
        const EncoderConfig& config)
        : config_(config), context_(std::move(context)), columns_((config.width + 15) / 16),
          rows_((config.height + 15) / 16)
    {
        checkAmf(factory.CreateComponent(context_.get(), AMFVideoEncoderVCE_AVC, &encoder_), L"Create H.264 component");
        const auto terminateOnFailure = qScopeGuard([&] { if (!ready_) encoder_->Terminate(); });
        set(AMF_VIDEO_ENCODER_USAGE, amf_int64(AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY));
        set(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD, amf_int64(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CBR));
        set(AMF_VIDEO_ENCODER_FRAMERATE, AMFConstructRate(config.pictureRate(), 1));
        set(AMF_VIDEO_ENCODER_B_PIC_PATTERN, amf_int64(0));
        // FFmpeg can drop POC type 2 pictures when frame_num 0 is missing across a wrap.
        set(AMF_VIDEO_ENCODER_LOWLATENCY_MODE, false);
        set(AMF_VIDEO_ENCODER_RATE_CONTROL_SKIP_FRAME_ENABLE, false);
        set(AMF_VIDEO_ENCODER_FILLER_DATA_ENABLE, false);
        set(AMF_VIDEO_ENCODER_ENFORCE_HRD, true);
        set(AMF_VIDEO_ENCODER_OUTPUT_FULL_RANGE_COLOR, false);
        set(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PROFILE, amf_int64(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
        set(AMF_VIDEO_ENCODER_OUTPUT_TRANSFER_CHARACTERISTIC, amf_int64(AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709));
        set(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PRIMARIES, amf_int64(AMF_COLOR_PRIMARIES_BT709));
        infiniteGop_ = trySet(AMF_VIDEO_ENCODER_IDR_PERIOD, 0);
        if (!infiniteGop_) setFallbackIdrPeriod();
        // AMF's ULL preset enables intra refresh, which conflicts with user-controlled LTR.
        const bool ltr = !config.pairedChroma && trySet(AMF_VIDEO_ENCODER_INTRA_REFRESH_NUM_MBS_PER_SLOT, 0)
            && trySet(AMF_VIDEO_ENCODER_MAX_NUM_REFRAMES, 3)
            && trySet(AMF_VIDEO_ENCODER_MAX_LTR_FRAMES, 2)
            && trySet(AMF_VIDEO_ENCODER_LTR_MODE, AMF_VIDEO_ENCODER_LTR_MODE_KEEP_UNUSED);
        if (!ltr) encoder_->SetProperty(AMF_VIDEO_ENCODER_MAX_LTR_FRAMES, amf_int64(0));
        amf::AMFCapsPtr caps;
        amf_bool queryWait = false, roi = false;
        if (encoder_->GetCaps(&caps) == AMF_OK && caps) {
            caps->GetProperty(AMF_VIDEO_ENCODER_CAP_QUERY_TIMEOUT_SUPPORT, &queryWait);
            caps->GetProperty(AMF_VIDEO_ENCODER_CAP_ROI, &roi);
        }
        waitsForOutput_ = queryWait && trySet(AMF_VIDEO_ENCODER_QUERY_TIMEOUT, 2);
        const auto componentStats = encoder_->SetProperty(AMF_VIDEO_ENCODER_STATISTICS_FEEDBACK, true);
        updateRate({});
        checkAmf(encoder_->Init(amf::AMF_SURFACE_NV12, config.width, config.height), L"Init H.264 encoder");
        caps_ = {.maxLtrFrames = static_cast<std::uint8_t>(ltr
                && read(AMF_VIDEO_ENCODER_MAX_LTR_FRAMES) == 2
                && read(AMF_VIDEO_ENCODER_LTR_MODE) == AMF_VIDEO_ENCODER_LTR_MODE_KEEP_UNUSED ? 2 : 0),
            .supportsLiveBitrate = true, .reportsFrameQp = true};
        if (roi && !config.pairedChroma) allocateRoi();
        waitsForOutput_ &= read(AMF_VIDEO_ENCODER_QUERY_TIMEOUT) == 2;
        if (infiniteGop_ && read(AMF_VIDEO_ENCODER_IDR_PERIOD) != 0) {
            infiniteGop_ = false;
            setFallbackIdrPeriod();
        }
        qInfo("AMF H.264 properties: IDR period=%lld, query timeout=%lld (wait=%d), LTR slots=%u, ROI slots=%u",
            read(AMF_VIDEO_ENCODER_IDR_PERIOD), read(AMF_VIDEO_ENCODER_QUERY_TIMEOUT), waitsForOutput_,
            unsigned(caps_.maxLtrFrames), caps_.roiBlockSize ? 3u : 0u);
        amf_bool componentReadback = false;
        const auto statsRead = encoder_->GetProperty(AMF_VIDEO_ENCODER_STATISTICS_FEEDBACK, &componentReadback);
        qInfo("AMF H.264 statistics component: set=%d get=%d enabled=%d",
            int(componentStats), int(statsRead), int(componentReadback));
        ready_ = true;
    }
    ~AmfH264Encoder() override { if (ready_) encoder_->Terminate(); }
    EncoderBackendCaps caps() const noexcept override { return caps_; }

    std::optional<EncodeFrameResult> encode(const EncodeFrameInput& input, const EncodeFrameParams& params,
        std::span<std::byte> dstBuffer) override
    {
        if (!ready_ || !input.gpuD3d11Nv12Texture || params.minQp > 51
            || (params.targetBitrateBps && (params.targetBitrateBps < minEncoderBitrate
                || params.targetBitrateBps > maxVideoBitrate))) return {};
        const auto start = std::chrono::steady_clock::now();
        updateRate(params);
        const bool recovering = params.refMode == ReferenceMode::RecoverFromLtr;
        const bool forceIdr = !sequence_ || params.refMode == ReferenceMode::ForceKeyFrame
            || (recovering && params.ltrSlot >= caps_.maxLtrFrames);
        const bool markLtr = !forceIdr && params.refMode == ReferenceMode::MarkLtr && params.ltrSlot < caps_.maxLtrFrames;
        amf::AMFSurfacePtr surface;
        checkAmf(context_->CreateSurfaceFromDX11Native(input.gpuD3d11Nv12Texture, &surface, nullptr), L"Wrap NV12 texture");
        surface->SetPts(sequence_ * AMF_SECOND / config_.pictureRate());
        const auto surfaceStats = surface->SetProperty(AMF_VIDEO_ENCODER_STATISTICS_FEEDBACK, true);
        const bool roiAttached = attachRoi(*surface, params.roiBlocks);
        if (forceIdr) {
            checkAmf(surface->SetProperty(AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE,
                amf_int64(AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR)), AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE);
            checkAmf(surface->SetProperty(AMF_VIDEO_ENCODER_INSERT_SPS, true), AMF_VIDEO_ENCODER_INSERT_SPS);
            checkAmf(surface->SetProperty(AMF_VIDEO_ENCODER_INSERT_PPS, true), AMF_VIDEO_ENCODER_INSERT_PPS);
        } else if (recovering) {
            checkAmf(surface->SetProperty(AMF_VIDEO_ENCODER_FORCE_LTR_REFERENCE_BITFIELD,
                amf_int64(1u << params.ltrSlot)), AMF_VIDEO_ENCODER_FORCE_LTR_REFERENCE_BITFIELD);
        } else if (markLtr) {
            checkAmf(surface->SetProperty(AMF_VIDEO_ENCODER_MARK_CURRENT_WITH_LTR_INDEX,
                amf_int64(params.ltrSlot)), AMF_VIDEO_ENCODER_MARK_CURRENT_WITH_LTR_INDEX);
        }

        if (forceIdr) setAccessUnitLimit(0);
        amf::AMFDataPtr output;
        try {
            output = encodeSurface(*encoder_.GetPtr(), *surface.GetPtr(), waitsForOutput_);
            if (forceIdr) setAccessUnitLimit(maxAuBits_);
        } catch (...) {
            // Terminate before releasing the borrowed texture if a submitted frame is still pending.
            encoder_->Terminate();
            ready_ = false;
            throw;
        }
        surface = nullptr;
        ++sequence_;
        amf::AMFBufferPtr packet(output);
        if (!packet) throw std::runtime_error("AMF H.264 output is not a buffer");
        const auto payload = stripFiller({static_cast<const std::byte*>(packet->GetNative()), packet->GetSize()});
        const bool idr = pictureProperty(*output, AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE, -1)
            == AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_IDR;
        if (payload.empty() || payload.size() > dstBuffer.size() || (forceIdr && !hasIndependentH264Picture(payload)))
            throw std::runtime_error("AMF did not produce the required complete H.264 access unit");
        if (idr && !forceIdr && infiniteGop_) {
            infiniteGop_ = false;
            setFallbackIdrPeriod();
            qWarning("AMF emitted a periodic IDR with IDR_PERIOD=0");
        }
        const auto returnedLtrSlot = pictureProperty(*packet, AMF_VIDEO_ENCODER_OUTPUT_MARKED_LTR_INDEX, -1);
        const auto markedSlot = returnedLtrSlot >= 0 && returnedLtrSlot < caps_.maxLtrFrames ? returnedLtrSlot
            : (idr && caps_.maxLtrFrames && h264IdrMarksLtr0(payload) ? 0 : -1);
        const auto averageQp = pictureProperty(*packet, AMF_VIDEO_ENCODER_STATISTIC_AVERAGE_QP, -1);
        const auto maxQp = pictureProperty(*packet, AMF_VIDEO_ENCODER_STATISTIC_MAX_QP, -1);
        const auto frameQp = pictureProperty(*packet, AMF_VIDEO_ENCODER_STATISTIC_FRAME_QP, -1);
        // Keep parameter sets current even when native statistics work on this picture.
        auto qp = qpTracker_.quantizers(payload);
        const char* qpSource = qp ? "slice-header" : "unavailable";
        if (averageQp >= 1 && averageQp <= maxQp && maxQp <= 51) {
            qp = H264AuTracker::Qp{static_cast<std::uint8_t>(averageQp), static_cast<std::uint8_t>(maxQp)};
            qpSource = "avg/max";
        } else if (frameQp >= 1 && frameQp <= 51) {
            qp = H264AuTracker::Qp{static_cast<std::uint8_t>(frameQp), static_cast<std::uint8_t>(frameQp)};
            qpSource = "frame";
        }
        if (sequence_ == 1 || sequence_ == 17) {
            qInfo("AMF H.264 QP at %u bps (frame %llu): surface set=%d, native avg/max/frame=%lld/%lld/%lld, %s=%u/%u",
                bitrate_, static_cast<unsigned long long>(sequence_), int(surfaceStats), averageQp, maxQp, frameQp,
                qpSource, qp ? unsigned(qp->average) : 0u, qp ? unsigned(qp->maximum) : 0u);
        }
        std::memcpy(dstBuffer.data(), payload.data(), payload.size());
        return EncodeFrameResult{.payloadBytes = payload.size(), .isKeyFrame = idr, .isHardware = true,
            .markedLtrSlot = static_cast<std::int8_t>(markedSlot),
            .referencedLtrMask = static_cast<std::uint8_t>(pictureProperty(*output, AMF_VIDEO_ENCODER_OUTPUT_REFERENCED_LTR_INDEX_BITFIELD, 0)),
            .avgQp = qp ? qp->average : std::uint8_t{},
            .maxQp = qp ? qp->maximum : std::uint8_t{},
            .encodeTimeUs = static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - start).count()),
            .appliedBitrateBps = bitrate_, .appliedMinQp = minQp_, .roiAttached = roiAttached, .qpReported = qp.has_value(),
            .maxAuBytes = idr ? 0 : static_cast<std::size_t>(maxAuBits_ / 8)};
    }

private:
    void set(const wchar_t* property, auto value) { checkAmf(encoder_->SetProperty(property, value), property); }

    static amf_int64 pictureProperty(amf::AMFData& data, const wchar_t* property, amf_int64 fallback)
    {
        amf_int64 result = 0;
        return data.GetProperty(property, &result) == AMF_OK ? result : fallback;
    }

    amf_int64 read(const wchar_t* property)
    {
        amf_int64 value = -1;
        return encoder_->GetProperty(property, &value) == AMF_OK ? value : -1;
    }

    bool trySet(const wchar_t* property, amf_int64 value)
    {
        return encoder_->SetProperty(property, value) == AMF_OK && read(property) == value;
    }

    void setFallbackIdrPeriod()
    {
        // An even period keeps a periodic refresh on the main picture.
        set(AMF_VIDEO_ENCODER_IDR_PERIOD, amf_int64(config_.pairedChroma ? 65534 : 65535));
    }

    void setAccessUnitLimit(amf_int64 limit)
    {
        if (!trySet(AMF_VIDEO_ENCODER_MAX_AU_SIZE, limit))
            throw std::runtime_error("AMF did not apply the access-unit limit");
    }

    void updateRate(const EncodeFrameParams& params)
    {
        const auto requested = params.targetBitrateBps ? params.targetBitrateBps : config_.bitrateBps;
        const bool changed = !bitrate_ || std::abs(std::int64_t(requested) - bitrate_) * 100 >= 3ll * bitrate_;
        if (!changed && vbvOverride_ == params.vbvBufferBits && auOverride_ == params.maxPFrameBits
            && minQp_ == params.minQp) return;
        const amf_int64 bitrate = changed ? requested : bitrate_;
        const amf_int64 vbv = params.vbvBufferBits ? params.vbvBufferBits : config_.vbvBufferBits;
        const amf_int64 limit = params.maxPFrameBits ? params.maxPFrameBits
            : std::min(bitrate / 8, 5 * bitrate / (2 * config_.pictureRate()));
        set(AMF_VIDEO_ENCODER_TARGET_BITRATE, bitrate);
        set(AMF_VIDEO_ENCODER_PEAK_BITRATE, bitrate);
        set(AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE, vbv ? vbv : std::max(3 * bitrate / config_.pictureRate(), bitrate / 16));
        setAccessUnitLimit(limit);
        set(AMF_VIDEO_ENCODER_MIN_QP, amf_int64(params.minQp));
        if (read(AMF_VIDEO_ENCODER_TARGET_BITRATE) != bitrate || read(AMF_VIDEO_ENCODER_MIN_QP) != params.minQp)
            throw std::runtime_error("AMF did not apply target bitrate or MinQP");
        bitrate_ = static_cast<std::uint32_t>(bitrate);
        maxAuBits_ = limit;
        minQp_ = params.minQp;
        vbvOverride_ = params.vbvBufferBits;
        auOverride_ = params.maxPFrameBits;
    }

    void allocateRoi()
    {
        auto context = amf::AMFContext1Ptr(context_.get());
        if (!context) return;
        for (auto& slot : roi_) {
            const auto status = context->AllocSurfaceEx(amf::AMF_MEMORY_HOST, amf::AMF_SURFACE_GRAY32, columns_, rows_,
                static_cast<amf::AMF_SURFACE_USAGE>(amf::AMF_SURFACE_USAGE_DEFAULT | amf::AMF_SURFACE_USAGE_LINEAR),
                amf::AMF_MEMORY_CPU_DEFAULT, &slot);
            if (status != AMF_OK) {
                roi_ = {};
                qWarning("AMF ROI surface allocation failed (%d)", int(status));
                return;
            }
        }
        caps_.roiBlockSize = 16;
    }

    bool attachRoi(amf::AMFSurface& surface, std::span<const RoiBlockClass> blocks)
    {
        if (!caps_.roiBlockSize || blocks.size() != std::size_t(columns_ * rows_)
            || std::ranges::all_of(blocks, [first = blocks.front()](auto block) { return block == first; })) return false;
        auto& slot = roi_[nextRoi_];
        // AMF may migrate the map to device memory before returning the packet.
        if (slot->GetMemoryType() != amf::AMF_MEMORY_HOST) {
            checkAmf(slot->Convert(amf::AMF_MEMORY_HOST), L"Restore host ROI map");
        }
        auto* plane = slot->GetPlaneAt(0);
        if (!plane || !plane->GetNative() || plane->GetHPitch() < columns_ * int(sizeof(std::uint32_t)))
            throw std::runtime_error("AMF ROI has no writable host plane");
        auto* base = static_cast<std::byte*>(plane->GetNative());
        for (int row = 0; row < rows_; ++row) {
            auto* weights = reinterpret_cast<std::uint32_t*>(base + row * plane->GetHPitch());
            for (int col = 0; col < columns_; ++col) {
                const auto block = blocks[row * columns_ + col];
                weights[col] = block == RoiBlockClass::MotionCompress ? 0u
                    : block == RoiBlockClass::StaticRefine ? 10u : 2u;
            }
        }
        checkAmf(surface.SetProperty(AMF_VIDEO_ENCODER_ROI_DATA, slot.GetPtr()), AMF_VIDEO_ENCODER_ROI_DATA);
        nextRoi_ = (nextRoi_ + 1) % roi_.size();
        return true;
    }

    const EncoderConfig config_;
    std::shared_ptr<amf::AMFContext> context_;
    amf::AMFComponentPtr encoder_;
    const int columns_, rows_;
    EncoderBackendCaps caps_;
    H264AuTracker qpTracker_;
    std::array<amf::AMFSurfacePtr, 3> roi_;
    std::size_t nextRoi_ = 0;
    amf_pts sequence_ = 0;
    amf_int64 maxAuBits_ = 0;
    std::uint32_t bitrate_ = 0, vbvOverride_ = 0, auOverride_ = 0;
    std::uint8_t minQp_ = 0;
    bool ready_ = false, waitsForOutput_ = false, infiniteGop_ = false;
};
}

namespace kivovik {
std::unique_ptr<VideoEncoderBackend> makeAmfH264Encoder(amf::AMFFactory& factory,
    std::shared_ptr<amf::AMFContext> context, const EncoderConfig& config)
{
    if (!validVideoSize(config.width, config.height)
        || config.frameRate < minDesktopFrameRate || config.frameRate > maxDesktopFrameRate
        || config.bitrateBps < minEncoderBitrate || config.bitrateBps > maxVideoBitrate) return {};
    return std::make_unique<native_amf::AmfH264Encoder>(factory, std::move(context), config);
}
}
