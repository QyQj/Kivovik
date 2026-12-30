module;
#include <windows.h>
#include <d3d11.h>
#include <malloc.h>
#include <wrl/client.h>
#include <vpl/mfxvideo.h>
#include <vpl/mfxmemory.h>
#include <QScopeGuard>

module kivovik.video;
import :encoder_backend;
import :frame_payload;
import :gpu_chroma444;
import :vpl_session;
import kivovik.tile_rectangles;
import std;

namespace kivovik {
namespace {
using Microsoft::WRL::ComPtr;

// A 16-bit kilobit field must cover the entire 100 Mbps range.
constexpr mfxU16 rateMultiplier = 2;
constexpr unsigned rateUnitBps = 1000u * rateMultiplier;
static_assert(maxVideoBitrate <= std::numeric_limits<mfxU16>::max() * rateUnitBps);

constexpr std::size_t bitstreamCapacity(mfxU16 bufferKB, mfxU16 multiplier)
{
    const auto bytes = std::size_t{bufferKB} * std::max<mfxU16>(multiplier, 1) * 1024;
    return std::max(maxDesktopFrameBytes, bytes);
}

static_assert(bitstreamCapacity(0, 0) == maxDesktopFrameBytes);
static_assert(bitstreamCapacity(2504, 2) == 5'128'192);
static_assert(bitstreamCapacity(8192, 0) == 8 * 1024 * 1024);

class VplEncoder final : public VideoEncoderBackend {
public:
    explicit VplEncoder(const EncoderConfig& config)
        : config_(config), device_(static_cast<ID3D11Device*>(config.nativeD3d11Device))
    {
        auto cleanup = qScopeGuard([&] { close(); });
        device_->GetImmediateContext(&context_);
        configure();
        if (config.codec != VideoCodec::av1) {
            reportsQp_ = queryFrameInfo();
            if (config.regionalWeights && config.regionalChroma) {
                regionSize_ = config.codec == VideoCodec::hevc ? 32 : 16;
                maxRegions_ = queryRegions();
            }
        }
        initialize();
        cleanup.dismiss();
    }

    ~VplEncoder() override { close(); }

    EncoderBackendCaps caps() const noexcept override
    {
        return {.inputMemory = config_.native444 ? EncoderInputMemory::GpuD3d11Rgb : EncoderInputMemory::GpuD3d11Nv12,
            .roiBlockSize = static_cast<std::uint16_t>(maxRegions_ ? regionSize_ : 0), .supportsLiveBitrate = true,
            .reportsFrameQp = reportsQp_, .maxRoiRectangles = static_cast<std::uint16_t>(maxRegions_)};
    }

    std::optional<EncodeFrameResult> encode(const EncodeFrameInput& input, const EncodeFrameParams& params,
        std::span<std::byte> destination) override
    {
        auto* texture = static_cast<ID3D11Texture2D*>(config_.native444
            ? input.gpuD3d11RgbTexture : input.gpuD3d11Nv12Texture);
        if (!texture || destination.empty()) return {};
        const auto start = std::chrono::steady_clock::now();
        const auto reset = updateRate(params.targetBitrateBps);
        mfxFrameSurface1* surface = nullptr;
        checkVpl(MFXMemory_GetSurfaceForEncode(session_.get(), &surface), "get input surface");
        const auto release = qScopeGuard([&] { surface->FrameInterface->Release(surface); });
        fillSurface(*surface, *texture);
        surface->Data.TimeStamp = sequence_ * 90000 / video_.mfx.FrameInfo.FrameRateExtN;
        mfxEncodeCtrl ctrl{};
        const bool force = !sequence_ || params.refMode == ReferenceMode::ForceKeyFrame;
        if (force) ctrl.FrameType = MFX_FRAMETYPE_I | MFX_FRAMETYPE_IDR | MFX_FRAMETYPE_REF;
        mfxExtBuffer* regionBuffer = &regions_.Header;
        if (!force && maxRegions_ && setRegions(params.roiBlocks)) {
            ctrl.ExtParam = &regionBuffer;
            ctrl.NumExtParam = 1;
        }
        auto& stream = bitstream_;
        stream = {};
        stream.Data = output_.get();
        stream.MaxLength = outputCapacity_;
        mfxExtAVCEncodedFrameInfo info{{MFX_EXTBUFF_ENCODED_FRAME_INFO, sizeof(info)}};
        mfxExtBuffer* feedback = &info.Header;
        if (reportsQp_) {
            info.QP = 0xffff;
            stream.ExtParam = &feedback;
            stream.NumExtParam = 1;
        }
        mfxSyncPoint done = nullptr;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
        for (;;) {
            const auto status = MFXVideoENCODE_EncodeFrameAsync(session_.get(), &ctrl, surface, &stream, &done);
            if (status == MFX_WRN_DEVICE_BUSY && !done && std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            if (status == MFX_ERR_NOT_ENOUGH_BUFFER)
                throw std::runtime_error(std::format("oneVPL bitstream buffer too small (-5): {} bytes at {} bps",
                    outputCapacity_, actualBps_));
            if (!done || status < 0) checkVpl(status, "submit low-delay picture");
            if (!done) throw std::runtime_error("oneVPL did not return a sync point");
            break;
        }
        checkVpl(MFXVideoCORE_SyncOperation(session_.get(), done, 1000), "complete picture");
        if (!stream.DataLength || stream.DataOffset > outputCapacity_
            || stream.DataLength > outputCapacity_ - stream.DataOffset)
            throw std::runtime_error("Invalid oneVPL access unit");
        if (stream.DataLength > destination.size())
            throw std::runtime_error(std::format("oneVPL picture exceeds transport capacity: {} > {} bytes",
                stream.DataLength, destination.size()));
        ++sequence_;
        std::memcpy(destination.data(), stream.Data + stream.DataOffset, stream.DataLength);
        const auto bytes = destination.first(stream.DataLength);
        const bool key = config_.codec == VideoCodec::av1 && config_.native444
            ? hasIndependentAv1Picture(bytes, true) : independentPicture(config_.codec, bytes);
        if (force && !key) throw std::runtime_error("oneVPL did not return an independent picture");
        const auto elapsed = std::chrono::steady_clock::now() - start;
        const bool qpReported = reportsQp_ && info.QP <= 51;
        return EncodeFrameResult{.payloadBytes = stream.DataLength, .isKeyFrame = key, .isHardware = true,
            .avgQp = static_cast<std::uint8_t>(qpReported ? info.QP : 0),
            .encodeTimeUs = static_cast<unsigned>(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count()),
            .appliedBitrateBps = actualBps_, .roiAttached = ctrl.NumExtParam != 0,
            .qpReported = qpReported, .vplReset = reset};
    }

private:
    bool queryFrameInfo()
    {
        // Mode 1 checks whether a per-picture output extension may be attached.
        mfxExtAVCEncodedFrameInfo info{{MFX_EXTBUFF_ENCODED_FRAME_INFO, sizeof(info)}};
        mfxExtBuffer* feedback = &info.Header;
        mfxVideoParam query{};
        query.mfx.CodecId = video_.mfx.CodecId;
        query.ExtParam = &feedback;
        query.NumExtParam = 1;
        return MFXVideoENCODE_Query(session_.get(), nullptr, &query) == MFX_ERR_NONE;
    }

    unsigned queryRegions()
    {
        auto in = video_, out = video_;
        mfxExtEncoderROI request{{MFX_EXTBUFF_ENCODER_ROI, sizeof(request)}};
        const auto cols = in.mfx.FrameInfo.Width / regionSize_;
        const auto rows = in.mfx.FrameInfo.Height / regionSize_;
        if (!cols || !rows) return 0;
        request.NumROI = static_cast<mfxU16>(std::min(256u, cols * rows));
        request.ROIMode = MFX_ROI_MODE_QP_DELTA;
        // Intel validates the geometry even in a capability query.
        for (unsigned i = 0; i < request.NumROI; ++i) {
            auto& roi = request.ROI[i];
            roi.Left = (i % cols) * regionSize_;
            roi.Top = (i / cols) * regionSize_;
            roi.Right = roi.Left + regionSize_;
            roi.Bottom = roi.Top + regionSize_;
            roi.DeltaQP = -6;
        }
        auto supported = request;
        mfxExtBuffer *input = &request.Header, *output = &supported.Header;
        in.ExtParam = &input;
        out.ExtParam = &output;
        in.NumExtParam = out.NumExtParam = 1;
        const auto status = MFXVideoENCODE_Query(session_.get(), &in, &out);
        // Even one desktop rectangle can need separate U and V regions.
        if (status < 0 || supported.ROIMode != MFX_ROI_MODE_QP_DELTA || supported.NumROI < 2) return 0;
        return std::min<unsigned>(supported.NumROI, 256);
    }

    bool setRegions(std::span<const RoiBlockClass> weights)
    {
        if (weights.empty()) return false;
        const auto columns = (config_.width + regionSize_ - 1) / regionSize_;
        const auto rows = (config_.height + regionSize_ - 1) / regionSize_;
        if (weights.size() != columns * rows || !collectTileRectangles(columns, rows,
                [&](unsigned i) { return weights[i] == RoiBlockClass::StaticRefine; }, maxRegions_, rectangles_)
            || rectangles_.empty()) return false;
        regions_.ROIMode = MFX_ROI_MODE_QP_DELTA;
        regions_.NumROI = 0;
        for (const auto& rect : rectangles_) {
            auto& region = regions_.ROI[regions_.NumROI++];
            region.Left = rect.left * regionSize_;
            region.Top = rect.top * regionSize_;
            region.Right = std::min<unsigned>(rect.right * regionSize_, config_.width);
            region.Bottom = std::min<unsigned>(rect.bottom * regionSize_, config_.height);
            region.DeltaQP = -6;
        }
        return true;
    }

    void configure()
    {
        video_.AsyncDepth = 1;
        video_.IOPattern = MFX_IOPATTERN_IN_VIDEO_MEMORY;
        auto& codec = video_.mfx;
        codec.TargetUsage = MFX_TARGETUSAGE_BALANCED;
        codec.RateControlMethod = MFX_RATECONTROL_CBR;
        codec.BRCParamMultiplier = rateMultiplier;
        codec.TargetKbps = codec.MaxKbps = rateUnits(config_.bitrateBps);
        codec.GopPicSize = config_.pairedChroma ? 65534 : 65535;
        codec.GopRefDist = 1;
        codec.GopOptFlag = MFX_GOP_STRICT;
        auto& info = codec.FrameInfo;
        info.FrameRateExtN = config_.pictureRate();
        info.FrameRateExtD = 1;
        info.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
        info.FourCC = config_.native444 ? MFX_FOURCC_AYUV : MFX_FOURCC_NV12;
        info.ChromaFormat = config_.native444 ? MFX_CHROMAFORMAT_YUV444 : MFX_CHROMAFORMAT_YUV420;
        info.BitDepthLuma = info.BitDepthChroma = 8;
        info.CropW = static_cast<mfxU16>(config_.width);
        info.CropH = static_cast<mfxU16>(config_.height);
        info.Width = (info.CropW + 15) & ~15;
        info.Height = (info.CropH + 15) & ~15;
        signal_.VideoFormat = 5;
        signal_.ColourDescriptionPresent = 1;
        signal_.ColourPrimaries = signal_.TransferCharacteristics = signal_.MatrixCoefficients = 1;
        video_.ExtParam = extensions_.data();
        extensions_[video_.NumExtParam++] = &signal_.Header;
        if (config_.codec != VideoCodec::av1) {
            // CBR rate changes must not require a new HRD sequence header.
            coding_.NalHrdConformance = MFX_CODINGOPTION_OFF;
            extensions_[video_.NumExtParam++] = &coding_.Header;
        }
        if (config_.codec == VideoCodec::h264) {
            codec.CodecId = MFX_CODEC_AVC;
            codec.CodecProfile = MFX_PROFILE_AVC_HIGH;
        } else if (config_.codec == VideoCodec::hevc) {
            codec.CodecId = MFX_CODEC_HEVC;
            codec.CodecProfile = config_.native444 ? MFX_PROFILE_HEVC_REXT : MFX_PROFILE_HEVC_MAIN;
            hevc_.PicWidthInLumaSamples = (info.CropW + 7) & ~7;
            hevc_.PicHeightInLumaSamples = (info.CropH + 7) & ~7;
            extensions_[video_.NumExtParam++] = &hevc_.Header;
        } else {
            codec.CodecId = MFX_CODEC_AV1;
            codec.CodecProfile = config_.native444 ? MFX_PROFILE_AV1_HIGH : MFX_PROFILE_AV1_MAIN;
            av1_.WriteIVFHeaders = MFX_CODINGOPTION_OFF;
            resolution_.FrameWidth = info.CropW;
            resolution_.FrameHeight = info.CropH;
            extensions_[video_.NumExtParam++] = &av1_.Header;
            extensions_[video_.NumExtParam++] = &resolution_.Header;
        }
        if (config_.native444) converter_.emplace(*device_.Get());
    }

    void initialize()
    {
        auto status = MFXVideoENCODE_Init(session_.get(), &video_);
        // Some AVC drivers reject high picture rates when writing VUI timing.
        // The session timestamps each pair, so omit only that metadata on retry.
        if (status == MFX_ERR_INVALID_VIDEO_PARAM && config_.codec == VideoCodec::h264
            && config_.pairedChroma && !config_.regionalChroma && timing_.TimingInfoPresent != MFX_CODINGOPTION_OFF) {
            timing_.TimingInfoPresent = MFX_CODINGOPTION_OFF;
            extensions_[video_.NumExtParam++] = &timing_.Header;
            status = MFXVideoENCODE_Init(session_.get(), &video_);
        }
        if (status != MFX_WRN_INCOMPATIBLE_VIDEO_PARAM) checkVpl(status, "initialize encoder");
        initialized_ = true;
        readSettings();
        sequence_ = 0;
    }

    void readSettings()
    {
        mfxVideoParam actual{};
        checkVpl(MFXVideoENCODE_GetVideoParam(session_.get(), &actual), "read encoder settings");
        if (config_.native444 && config_.codec == VideoCodec::av1
            && (actual.mfx.CodecProfile != MFX_PROFILE_AV1_HIGH || actual.mfx.FrameInfo.ChromaFormat != MFX_CHROMAFORMAT_YUV444))
            throw std::runtime_error("Intel did not accept AV1 High 4:4:4");
        if (actual.mfx.FrameInfo.FourCC != video_.mfx.FrameInfo.FourCC || actual.mfx.GopRefDist > 1
            || actual.mfx.FrameInfo.CropW != config_.width || actual.mfx.FrameInfo.CropH != config_.height
            || actual.mfx.RateControlMethod != MFX_RATECONTROL_CBR)
            throw std::runtime_error("Incompatible Intel low-delay configuration");
        if (config_.codec == VideoCodec::h264 && config_.pairedChroma && !config_.regionalChroma
            && (!actual.mfx.FrameInfo.FrameRateExtD || actual.mfx.FrameInfo.FrameRateExtN
                != std::uint64_t(config_.pictureRate()) * actual.mfx.FrameInfo.FrameRateExtD))
            throw std::runtime_error("Intel changed the paired AVC picture rate");
        if (config_.codec == VideoCodec::h264) {
            // AVC Reset needs the negotiated buffer size. The driver can return it in 1 KB units.
            avcResetParams_ = actual.mfx;
            const auto scale = std::max<unsigned>(actual.mfx.BRCParamMultiplier, 1);
            const auto bufferUnits = [scale](mfxU16 value) {
                const auto units = value * scale / rateMultiplier;
                if (units > std::numeric_limits<mfxU16>::max())
                    throw std::runtime_error("Intel AVC rate buffer exceeds the reset field");
                return static_cast<mfxU16>(units);
            };
            avcResetParams_.BufferSizeInKB = bufferUnits(actual.mfx.BufferSizeInKB);
            avcResetParams_.InitialDelayInKB = bufferUnits(actual.mfx.InitialDelayInKB);
            avcResetParams_.BRCParamMultiplier = rateMultiplier;
        }
        actualBps_ = actual.mfx.TargetKbps * 1000u * std::max<mfxU16>(actual.mfx.BRCParamMultiplier, 1);
        if (!actualBps_) throw std::runtime_error("Intel did not report a target bitrate");

        // Reset can raise the required bitstream capacity even for small P pictures.
        const auto bytes = bitstreamCapacity(actual.mfx.BufferSizeInKB, actual.mfx.BRCParamMultiplier);
        if (bytes > std::numeric_limits<mfxU32>::max())
            throw std::runtime_error("Intel bitstream capacity exceeds mfxBitstream::MaxLength");
        if (bytes > outputCapacity_) {
            auto* data = static_cast<mfxU8*>(_aligned_malloc(bytes, 32));
            if (!data) throw std::bad_alloc();
            output_.reset(data);
            outputCapacity_ = static_cast<mfxU32>(bytes);
        }
    }

    static mfxU16 rateUnits(unsigned bps)
    {
        if (bps < minEncoderBitrate || bps > maxVideoBitrate) throw std::runtime_error("Invalid oneVPL bitrate");
        return static_cast<mfxU16>((bps + rateUnitBps / 2) / rateUnitBps);
    }

    std::optional<VplResetTiming> updateRate(unsigned bps)
    {
        using namespace std::chrono;
        if (!bps) return {};
        const auto target = rateUnits(bps);
        if (target == video_.mfx.TargetKbps) return {};
        const auto previous = actualBps_;
        auto next = video_;
        if (config_.codec == VideoCodec::h264) next.mfx = avcResetParams_;
        next.mfx.TargetKbps = next.mfx.MaxKbps = target;
        mfxExtEncoderResetOption reset{{MFX_EXTBUFF_ENCODER_RESET_OPTION, sizeof(reset)}};
        // A large CBR increase can require new sequence headers. Let AVC/HEVC emit an IDR in place.
        reset.StartNewSequence = config_.codec == VideoCodec::av1 ? MFX_CODINGOPTION_OFF : MFX_CODINGOPTION_UNKNOWN;
        auto buffers = extensions_;
        buffers[next.NumExtParam++] = &reset.Header;
        next.ExtParam = buffers.data();
        const auto start = steady_clock::now();
        const auto status = MFXVideoENCODE_Reset(session_.get(), &next);
        const auto resetEnd = steady_clock::now();
        ++resetCount_;
        unsigned reopenUs = 0;
        video_.mfx.TargetKbps = video_.mfx.MaxKbps = target;
        const bool reopen = status == MFX_ERR_INCOMPATIBLE_VIDEO_PARAM || status == MFX_ERR_UNSUPPORTED
            || status == MFX_ERR_INVALID_VIDEO_PARAM;
        if (reopen) {
            // A larger buffer may require reallocation. Keep the device and emit a fresh IDR.
            checkVpl(MFXVideoENCODE_Close(session_.get()), "close before resize");
            initialized_ = false;
            initialize();
            reopenUs = static_cast<unsigned>(duration_cast<microseconds>(steady_clock::now() - resetEnd).count());
            ++reopenCount_;
        } else {
            if (status != MFX_WRN_INCOMPATIBLE_VIDEO_PARAM) checkVpl(status, "change bitrate");
            readSettings();
        }
        return VplResetTiming{previous, bps, actualBps_, int(status),
            static_cast<unsigned>(duration_cast<microseconds>(resetEnd - start).count()), reopenUs,
            resetCount_, reopenCount_, reopen};
    }

    void fillSurface(mfxFrameSurface1& surface, ID3D11Texture2D& source)
    {
        mfxHDL handle = nullptr;
        mfxResourceType type{};
        checkVpl(surface.FrameInterface->GetNativeHandle(&surface, &handle, &type), "get D3D11 texture");
        if (!handle || type != MFX_RESOURCE_DX11_TEXTURE) throw std::runtime_error("Expected oneVPL video memory");
        auto* texture = static_cast<ID3D11Texture2D*>(handle);
        D3D11_TEXTURE2D_DESC from{}, to{};
        source.GetDesc(&from);
        texture->GetDesc(&to);
        ComPtr<ID3D11Device> owner;
        texture->GetDevice(&owner);
        if (owner.Get() != device_.Get() || to.ArraySize != 1 || to.Width < from.Width || to.Height < from.Height
            || from.Width != config_.width || from.Height != config_.height
            || to.Format != (converter_ ? DXGI_FORMAT_AYUV : DXGI_FORMAT_NV12))
            throw std::runtime_error("Incompatible Intel D3D11 input texture");
        if (converter_) {
            if (!packed_) {
                to.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
                to.MiscFlags = 0;
                if (FAILED(device_->CreateTexture2D(&to, nullptr, &packed_)))
                    throw std::runtime_error("Cannot allocate AYUV shader target");
            }
            converter_->packAyuv(source, *packed_.Get());
            context_->CopyResource(texture, packed_.Get());
        } else {
            if (from.Format != DXGI_FORMAT_NV12) throw std::runtime_error("Expected Intel NV12 input");
            context_->CopySubresourceRegion(texture, 0, 0, 0, 0, &source, 0, nullptr);
        }
    }

    void close()
    {
        if (initialized_) MFXVideoENCODE_Close(session_.get());
    }

    EncoderConfig config_;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11Texture2D> packed_;
    std::optional<GpuChroma444> converter_;
    VplSession session_{*device_.Get()};
    bool initialized_ = false;
    mfxVideoParam video_{};
    mfxInfoMFX avcResetParams_{};
    bool reportsQp_ = false;
    unsigned regionSize_ = 0;
    unsigned maxRegions_ = 0;
    mfxExtEncoderROI regions_{{MFX_EXTBUFF_ENCODER_ROI, sizeof(regions_)}};
    std::vector<TileRectangle> rectangles_;
    mfxExtVideoSignalInfo signal_{{MFX_EXTBUFF_VIDEO_SIGNAL_INFO, sizeof(signal_)}};
    mfxExtCodingOption coding_{{MFX_EXTBUFF_CODING_OPTION, sizeof(coding_)}};
    mfxExtCodingOption3 timing_{{MFX_EXTBUFF_CODING_OPTION3, sizeof(timing_)}};
    mfxExtHEVCParam hevc_{{MFX_EXTBUFF_HEVC_PARAM, sizeof(hevc_)}};
    mfxExtAV1BitstreamParam av1_{{MFX_EXTBUFF_AV1_BITSTREAM_PARAM, sizeof(av1_)}};
    mfxExtAV1ResolutionParam resolution_{{MFX_EXTBUFF_AV1_RESOLUTION_PARAM, sizeof(resolution_)}};
    std::array<mfxExtBuffer*, 4> extensions_{};
    std::uint64_t sequence_ = 0;
    unsigned actualBps_ = 0;
    unsigned resetCount_ = 0, reopenCount_ = 0;
    // The session slab and the second subframe have arbitrary offsets. oneVPL
    // requires 32-byte alignment and owns this output until synchronization.
    std::unique_ptr<mfxU8, decltype(&_aligned_free)> output_{nullptr, &_aligned_free};
    mfxU32 outputCapacity_ = 0;
    mfxBitstream bitstream_{};
};
}

std::unique_ptr<VideoEncoderBackend> makeVplEncoder(const EncoderConfig& config)
{
    return std::make_unique<VplEncoder>(config);
}
}
