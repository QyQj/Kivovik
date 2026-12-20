module;
#include <windows.h>
#include <d3d11.h>
#include <core/Factory.h>
#include <components/ColorSpace.h>
#include <components/VideoEncoderAV1.h>
#include <QScopeGuard>

module kivovik.video:amf_av1;

import kivovik.video;
import :amf_output;
import :frame_payload;
import std;

namespace kivovik::native_amf {
class AmfAv1Encoder final : public VideoEncoderBackend {
public:
    AmfAv1Encoder(amf::AMFFactory& factory, std::shared_ptr<amf::AMFContext> context, const EncoderConfig& config)
        : context_(std::move(context)), frameRate_(config.pictureRate())
    {
        checkAmf(factory.CreateComponent(context_.get(), AMFVideoEncoder_AV1, &encoder_), L"Create AV1 encoder");
        const auto terminateOnFailure = qScopeGuard([&] { if (!ready_) encoder_->Terminate(); });
        set(AMF_VIDEO_ENCODER_AV1_USAGE, amf_int64(AMF_VIDEO_ENCODER_AV1_USAGE_ULTRA_LOW_LATENCY));
        set(AMF_VIDEO_ENCODER_AV1_PROFILE, amf_int64(AMF_VIDEO_ENCODER_AV1_PROFILE_MAIN));
        set(AMF_VIDEO_ENCODER_AV1_FRAMERATE, AMFConstructRate(frameRate_, 1));
        set(AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD, amf_int64(AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_METHOD_CBR));
        set(AMF_VIDEO_ENCODER_AV1_RATE_CONTROL_SKIP_FRAME, false);
        set(AMF_VIDEO_ENCODER_AV1_FILLER_DATA, false);
        set(AMF_VIDEO_ENCODER_AV1_ENFORCE_HRD, true);
        set(AMF_VIDEO_ENCODER_AV1_GOP_SIZE, amf_int64(0));
        set(AMF_VIDEO_ENCODER_AV1_ENCODING_LATENCY_MODE,
            amf_int64(AMF_VIDEO_ENCODER_AV1_ENCODING_LATENCY_MODE_LOWEST_LATENCY));
        set(AMF_VIDEO_ENCODER_AV1_ALIGNMENT_MODE,
            amf_int64(AMF_VIDEO_ENCODER_AV1_ALIGNMENT_MODE_NO_RESTRICTIONS));
        set(AMF_VIDEO_ENCODER_AV1_HEADER_INSERTION_MODE,
            amf_int64(AMF_VIDEO_ENCODER_AV1_HEADER_INSERTION_MODE_KEY_FRAME_ALIGNED));
        set(AMF_VIDEO_ENCODER_AV1_OUTPUT_COLOR_PROFILE, amf_int64(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
        set(AMF_VIDEO_ENCODER_AV1_OUTPUT_TRANSFER_CHARACTERISTIC, amf_int64(AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709));
        set(AMF_VIDEO_ENCODER_AV1_OUTPUT_COLOR_PRIMARIES, amf_int64(AMF_COLOR_PRIMARIES_BT709));
        set(AMF_VIDEO_ENCODER_AV1_VBV_BUFFER_SIZE, amf_int64(config.vbvBufferBits ? config.vbvBufferBits
            : std::max(3u * config.bitrateBps / frameRate_, config.bitrateBps / 16)));
        if (config.regionalChroma) {
            const auto trySet = [&](const wchar_t* key, amf_int64 value) {
                amf_int64 applied = -1;
                return encoder_->SetProperty(key, value) == AMF_OK
                    && encoder_->GetProperty(key, &applied) == AMF_OK && applied == value;
            };
            mainReference_ = trySet(AMF_VIDEO_ENCODER_AV1_INTRA_REFRESH_MODE,
                AMF_VIDEO_ENCODER_AV1_INTRA_REFRESH_MODE__DISABLED)
                && trySet(AMF_VIDEO_ENCODER_AV1_MAX_NUM_REFRAMES, 3)
                && trySet(AMF_VIDEO_ENCODER_AV1_LTR_MODE, AMF_VIDEO_ENCODER_AV1_LTR_MODE_KEEP_UNUSED)
                && trySet(AMF_VIDEO_ENCODER_AV1_MAX_LTR_FRAMES, 2);
        }
        setRate(config.bitrateBps);
        waitsForOutput_ = encoder_->SetProperty(AMF_VIDEO_ENCODER_AV1_QUERY_TIMEOUT, amf_int64(2)) == AMF_OK;
        checkAmf(encoder_->Init(amf::AMF_SURFACE_NV12, config.width, config.height), L"Init AV1 encoder");
        amf_int64 slots = 0;
        mainReference_ = mainReference_ && encoder_->GetProperty(AMF_VIDEO_ENCODER_AV1_MAX_LTR_FRAMES, &slots) == AMF_OK
            && slots == 2;
        ready_ = true;
    }

    ~AmfAv1Encoder() override { if (ready_) encoder_->Terminate(); }
    EncoderBackendCaps caps() const noexcept override
    {
        return {.maxLtrFrames = static_cast<std::uint8_t>(mainReference_ ? 2 : 0),
            .supportsLiveBitrate = true};
    }

    std::optional<EncodeFrameResult> encode(const EncodeFrameInput& input, const EncodeFrameParams& params,
        std::span<std::byte> destination) override
    {
        if (!ready_ || !input.gpuD3d11Nv12Texture || (params.targetBitrateBps
            && (params.targetBitrateBps < minEncoderBitrate || params.targetBitrateBps > maxVideoBitrate))) return {};
        const auto start = std::chrono::steady_clock::now();
        if (params.targetBitrateBps) setRate(params.targetBitrateBps);
        const bool refresh = !sequence_ || params.refMode == ReferenceMode::ForceKeyFrame
            || (params.refMode == ReferenceMode::RecoverFromLtr && !mainReference_);
        amf::AMFSurfacePtr surface;
        checkAmf(context_->CreateSurfaceFromDX11Native(input.gpuD3d11Nv12Texture, &surface, nullptr), L"Wrap NV12");
        surface->SetPts(sequence_ * AMF_SECOND / frameRate_);
        if (refresh) {
            checkAmf(surface->SetProperty(AMF_VIDEO_ENCODER_AV1_FORCE_FRAME_TYPE,
                amf_int64(AMF_VIDEO_ENCODER_AV1_FORCE_FRAME_TYPE_KEY)), L"Force AV1 key frame");
            checkAmf(surface->SetProperty(AMF_VIDEO_ENCODER_AV1_FORCE_INSERT_SEQUENCE_HEADER, true), L"Insert AV1 headers");
        } else if (mainReference_ && params.refMode == ReferenceMode::RecoverFromLtr) {
            mainReference_ = surface->SetProperty(AMF_VIDEO_ENCODER_AV1_FORCE_LTR_REFERENCE_BITFIELD,
                amf_int64(1u << params.ltrSlot)) == AMF_OK;
        } else if (mainReference_ && params.refMode == ReferenceMode::MarkLtr) {
            mainReference_ = surface->SetProperty(AMF_VIDEO_ENCODER_AV1_MARK_CURRENT_WITH_LTR_INDEX,
                amf_int64(params.ltrSlot)) == AMF_OK;
        }
        amf::AMFDataPtr output;
        try {
            output = encodeSurface(*encoder_.GetPtr(), *surface.GetPtr(), waitsForOutput_);
        } catch (...) {
            encoder_->Terminate();
            ready_ = false;
            throw;
        }
        ++sequence_;
        amf::AMFBufferPtr packet(output);
        if (!packet) throw std::runtime_error("AMF AV1 returned no buffer");
        amf_int64 type = -1;
        checkAmf(output->GetProperty(AMF_VIDEO_ENCODER_AV1_OUTPUT_FRAME_TYPE, &type), L"Read AV1 frame type");
        bool independent = false;
        const auto bytes = av1Payload({static_cast<const std::byte*>(packet->GetNative()), packet->GetSize()}, &independent);
        if (bytes.empty() || bytes.size() > destination.size() || (refresh && !independent)
            || independent != (type == AMF_VIDEO_ENCODER_AV1_OUTPUT_FRAME_TYPE_KEY)) return {};
        std::memcpy(destination.data(), bytes.data(), bytes.size());
        const auto time = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
        amf_int64 marked = -1, referenced = 0;
        if (mainReference_) {
            output->GetProperty(AMF_VIDEO_ENCODER_AV1_OUTPUT_MARKED_LTR_INDEX, &marked);
            output->GetProperty(AMF_VIDEO_ENCODER_AV1_OUTPUT_REFERENCED_LTR_INDEX_BITFIELD, &referenced);
        }
        return EncodeFrameResult{.payloadBytes = bytes.size(), .isKeyFrame = independent, .isHardware = true,
            .markedLtrSlot = static_cast<std::int8_t>(marked >= 0 && marked < 2 ? marked : -1),
            .referencedLtrMask = static_cast<std::uint8_t>(referenced > 0 ? referenced & 3 : 0),
            .encodeTimeUs = static_cast<unsigned>(time.count()), .appliedBitrateBps = bitrate_};
    }

private:
    void set(const wchar_t* property, auto value) { checkAmf(encoder_->SetProperty(property, value), property); }
    void setRate(unsigned target)
    {
        if (target == bitrate_) return;
        set(AMF_VIDEO_ENCODER_AV1_TARGET_BITRATE, amf_int64(target));
        set(AMF_VIDEO_ENCODER_AV1_PEAK_BITRATE, amf_int64(target));
        amf_int64 actual = 0;
        checkAmf(encoder_->GetProperty(AMF_VIDEO_ENCODER_AV1_TARGET_BITRATE, &actual), L"Read AV1 bitrate");
        if (actual != target) throw std::runtime_error("AMF rejected the AV1 bitrate");
        bitrate_ = target;
    }

    std::shared_ptr<amf::AMFContext> context_;
    amf::AMFComponentPtr encoder_;
    bool mainReference_ = false;
    int frameRate_;
    unsigned bitrate_ = 0;
    amf_pts sequence_ = 0;
    bool ready_ = false, waitsForOutput_ = false;
};
}

namespace kivovik {
std::unique_ptr<VideoEncoderBackend> makeAmfAv1Encoder(amf::AMFFactory& factory,
    std::shared_ptr<amf::AMFContext> context, const EncoderConfig& config)
{
    if (!validVideoSize(config.width, config.height)
        || config.frameRate < minDesktopFrameRate || config.frameRate > maxDesktopFrameRate
        || config.bitrateBps < minEncoderBitrate || config.bitrateBps > maxVideoBitrate) return {};
    return std::make_unique<native_amf::AmfAv1Encoder>(factory, std::move(context), config);
}
}
