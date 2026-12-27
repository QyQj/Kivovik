module;
#include <windows.h>
#include <d3d11.h>
#include <vpl/mfxvideo.h>

module kivovik.video;
import :ffmpeg;
import :ffmpeg_encoder;
import :gpu_chroma444;
import :vpl_session;
import std;

namespace kivovik {
namespace {
class VplAv1Decoder final : public VideoDecoderBackend {
    static void release(mfxFrameSurface1* frame) { frame->FrameInterface->Release(frame); }

    VplSession session_;
    GpuChroma444 compositor_;
    std::unique_ptr<mfxFrameSurface1, decltype(&release)> latest_{nullptr, release};
    FrameMeta meta_{};
    std::uint32_t decodeTimeUs_ = 0;
    bool initialized_ = false;

    static bool matches(const mfxFrameInfo& info, const FrameMeta& meta)
    {
        return info.FourCC == MFX_FOURCC_AYUV && info.ChromaFormat == MFX_CHROMAFORMAT_YUV444
            && !info.CropX && !info.CropY && info.CropW == meta.encodedWidth && info.CropH == meta.encodedHeight;
    }

    void initialize(mfxBitstream header, const FrameMeta& meta)
    {
        mfxVideoParam video{};
        video.mfx.CodecId = MFX_CODEC_AV1;
        checkVpl(MFXVideoDECODE_DecodeHeader(session_.get(), &header, &video), "read AV1 sequence");
        const auto& info = video.mfx.FrameInfo;
        if (video.mfx.CodecProfile != MFX_PROFILE_AV1_HIGH || !matches(info, meta)
            || info.Width < info.CropW || info.Height < info.CropH
            || info.Width > ((meta.encodedWidth + 127) & ~127) || info.Height > ((meta.encodedHeight + 127) & ~127))
            throw std::runtime_error("Expected 8-bit AV1 High with the advertised dimensions");
        video.AsyncDepth = 1;
        video.IOPattern = MFX_IOPATTERN_OUT_VIDEO_MEMORY;
        checkVpl(MFXVideoDECODE_Init(session_.get(), &video), "open AV1 High decoder");
        initialized_ = true;
    }

public:
    explicit VplAv1Decoder(ID3D11Device& device) : session_(device), compositor_(device) {}
    ~VplAv1Decoder() override
    {
        latest_.reset();
        if (initialized_) MFXVideoDECODE_Close(session_.get());
    }

    bool decodePacket(std::span<const std::byte> bytes, const FrameMeta& meta) override
    {
        if (!meta.native444 || meta.codec != VideoCodec::av1 || !validVideoSize(meta.encodedWidth, meta.encodedHeight)
            || bytes.empty() || bytes.size() > maxDesktopFrameBytes) return false;
        if (!meta.isKeyFrame && (!initialized_ || (meta.frameId && meta_.frameId && meta.frameId - meta_.frameId > 1)))
            throw KeyFrameRequired("Missing AV1 High reference frame");
        const auto start = Clock::now();
        // The decoder advances DataOffset, leaving the borrowed input bytes untouched.
        mfxBitstream stream{};
        stream.Data = reinterpret_cast<mfxU8*>(const_cast<std::byte*>(bytes.data()));
        stream.DataLength = stream.MaxLength = static_cast<mfxU32>(bytes.size());
        stream.DataFlag = MFX_BITSTREAM_COMPLETE_FRAME;
        stream.TimeStamp = MFX_TIMESTAMP_UNKNOWN;
        if (!initialized_) initialize(stream, meta);

        latest_.reset();
        mfxFrameSurface1* output = nullptr;
        mfxSyncPoint sync = nullptr;
        const auto deadline = Clock::now() + std::chrono::milliseconds(100);
        mfxStatus status;
        mfxU32 headerBytesLeft = 0;
        do {
            status = MFXVideoDECODE_DecodeFrameAsync(session_.get(), &stream, nullptr, &output, &sync);
            if (sync || output) break;
            if (status == MFX_WRN_VIDEO_PARAM_CHANGED) {
                // Resume at the decoder's offset. Never resubmit consumed bytes
                // or spin on the same sequence header without making progress.
                if (!stream.DataLength || stream.DataLength == headerBytesLeft) break;
                headerBytesLeft = stream.DataLength;
                continue;
            }
            if (status != MFX_WRN_DEVICE_BUSY) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (Clock::now() < deadline);
        latest_.reset(output);
        if (status != MFX_WRN_VIDEO_PARAM_CHANGED) checkVpl(status, "submit AV1 High frame");
        if (!latest_ || !sync) return false;
        checkVpl(MFXVideoCORE_SyncOperation(session_.get(), sync, 1000), "decode AV1 High frame");
        if (latest_->Data.Corrupted || !matches(latest_->Info, meta)) {
            latest_.reset();
            return false;
        }
        meta_ = meta;
        decodeTimeUs_ = elapsedUs(start);
        return true;
    }

    DecodedPresentFrame presentLatest(int sourceWidth, int sourceHeight) override
    {
        if (!latest_) return {};
        const auto start = Clock::now();
        mfxHDL handle = nullptr;
        mfxResourceType type{};
        checkVpl(latest_->FrameInterface->GetNativeHandle(latest_.get(), &handle, &type), "get AV1 AYUV texture");
        if (!handle || type != MFX_RESOURCE_DX11_TEXTURE) throw std::runtime_error("Expected AV1 video memory");
        auto& texture = *static_cast<ID3D11Texture2D*>(handle);
        D3D11_TEXTURE2D_DESC desc{};
        texture.GetDesc(&desc);
        if (desc.ArraySize != 1) throw std::runtime_error("Expected an individual oneVPL surface");
        const auto width = meta_.encodedWidth, height = meta_.encodedHeight;
        auto rgba = compositor_.presentAyuv(texture, 0, width, height);
        return {.width = width, .height = height, .sourceWidth = sourceWidth, .sourceHeight = sourceHeight,
                .decodeTimeUs = decodeTimeUs_ + elapsedUs(start), .hardwareDecoded = true, .d3d11RgbaTexture = std::move(rgba)};
    }
};
}

std::unique_ptr<VideoDecoderBackend> makeNativeAv1HighDecoder(void* displayDevice)
{
    if (!displayDevice) return {};
    auto& device = *static_cast<ID3D11Device*>(displayDevice);
    if (adapterVendor(device) != 0x8086) return {};
    return std::make_unique<VplAv1Decoder>(device);
}
}
