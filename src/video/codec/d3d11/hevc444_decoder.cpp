module;
#include <d3d11_4.h>
#include <wrl/client.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/opt.h>
}

module kivovik.video;

import :ffmpeg;
import :ffmpeg_encoder;
import :gpu_chroma444;
import :cuda_d3d11;
import std;

namespace kivovik {
namespace {
class Hevc444Decoder final : public VideoDecoderBackend {
    Context context_;
    Frame decoded_{allocated(av_frame_alloc())};
    Packet packet_{allocated(av_packet_alloc())};
    GpuChroma444 compositor_;
    // Unregister the D3D11 buffer before the FFmpeg device releases the CUDA context.
    std::optional<CudaD3d11> cuda_;
    FrameMeta meta_;
    std::uint32_t decodeTimeUs_ = 0;

public:
    Hevc444Decoder(ID3D11Device& device, const AVCodec* codec, bool qsv)
        : context_(allocated(avcodec_alloc_context3(codec))), compositor_(device)
    {
        context_->thread_count = 1;
        context_->flags |= AV_CODEC_FLAG_LOW_DELAY;
        context_->max_pixels = desktopFrameMaxPixels + 256 * desktopFrameMaxDimension;
        if (qsv) {
            auto d3d = deviceContext(device);
            avCheck(av_hwdevice_ctx_create_derived(&context_->hw_device_ctx, AV_HWDEVICE_TYPE_QSV, d3d.get(), 0),
                    "Share display device with QSV");
            avCheck(av_opt_set_int(context_->priv_data, "async_depth", 1, 0), "Set QSV low delay");
        } else {
            // CUVID uses the requested chroma format for its capability check before seeing an SPS.
            context_->pix_fmt = AV_PIX_FMT_YUV444P;
            cuda_.emplace(device);
            const auto ordinal = std::to_string(cuda_->ordinal());
            avCheck(av_hwdevice_ctx_create(&context_->hw_device_ctx, AV_HWDEVICE_TYPE_CUDA, ordinal.c_str(), nullptr, 0),
                    "Open NVDEC on the display adapter");
        }
        context_->get_format = [](AVCodecContext* ctx, const AVPixelFormat* choices) {
            const auto* device = reinterpret_cast<const AVHWDeviceContext*>(ctx->hw_device_ctx->data);
            const auto desired = device->type == AV_HWDEVICE_TYPE_CUDA ? AV_PIX_FMT_CUDA : AV_PIX_FMT_QSV;
            for (; *choices != AV_PIX_FMT_NONE; ++choices)
                if (*choices == desired) return desired;
            return AV_PIX_FMT_NONE;
        };
        avCheck(avcodec_open2(context_.get(), codec, nullptr), codec->name);
    }

    bool decodePacket(std::span<const std::byte> bytes, const FrameMeta& meta) override
    {
        if (!meta.native444 || meta.codec != VideoCodec::hevc || !validVideoSize(meta.encodedWidth, meta.encodedHeight)
            || bytes.empty() || bytes.size() > maxDesktopFrameBytes) return false;
        if (!meta.isKeyFrame && meta.frameId && meta_.frameId && meta.frameId - meta_.frameId > 1)
            throw KeyFrameRequired("Missing native HEVC reference frame");
        if (meta.isKeyFrame && !hasFullChroma(meta.codec, bytes)) throw std::runtime_error("Expected 8-bit HEVC 4:4:4");
        const auto start = Clock::now();
        av_frame_unref(decoded_.get());
        avCheck(av_new_packet(packet_.get(), static_cast<int>(bytes.size())), "Allocate native HEVC packet");
        std::memcpy(packet_->data, bytes.data(), bytes.size());
        const auto result = avcodec_send_packet(context_.get(), packet_.get());
        av_packet_unref(packet_.get());
        avCheck(result, "Submit native HEVC packet");
        avCheck(avcodec_receive_frame(context_.get(), decoded_.get()), "Receive native HEVC GPU frame");
        if (!decoded_->hw_frames_ctx || (decoded_->flags & AV_FRAME_FLAG_CORRUPT) || decoded_->decode_error_flags
            || !matchesDecodedSize(*decoded_, AV_CODEC_ID_HEVC, meta.encodedWidth, meta.encodedHeight)) return false;
        const auto* frames = reinterpret_cast<const AVHWFramesContext*>(decoded_->hw_frames_ctx->data);
        if (decoded_->format != (cuda_ ? AV_PIX_FMT_CUDA : AV_PIX_FMT_QSV)
            || frames->sw_format != (cuda_ ? AV_PIX_FMT_YUV444P : AV_PIX_FMT_VUYX)) return false;
        meta_ = meta;
        decodeTimeUs_ = elapsedUs(start);
        return true;
    }

    DecodedPresentFrame presentLatest(int sourceWidth, int sourceHeight) override
    {
        if (!decoded_->hw_frames_ctx) return {};
        const auto start = Clock::now();
        const auto width = meta_.encodedWidth, height = meta_.encodedHeight;
        std::shared_ptr<void> rgba;
        if (cuda_) {
            rgba = compositor_.presentPlanes(cuda_->copyPlanes(*decoded_), width, height);
        } else {
            Frame texture(allocated(av_frame_alloc()));
            texture->format = AV_PIX_FMT_D3D11;
            avCheck(av_hwframe_map(texture.get(), decoded_.get(), AV_HWFRAME_MAP_READ | AV_HWFRAME_MAP_DIRECT),
                    "Map QSV AYUV to D3D11");
            if (!texture->data[0]) throw std::runtime_error("QSV returned no D3D11 texture");
            rgba = compositor_.presentAyuv(*reinterpret_cast<ID3D11Texture2D*>(texture->data[0]),
                static_cast<UINT>(reinterpret_cast<std::uintptr_t>(texture->data[1])), width, height);
        }
        if (!rgba) return {};
        return {.width = width, .height = height,
                .sourceWidth = sourceWidth > 0 ? sourceWidth : width, .sourceHeight = sourceHeight > 0 ? sourceHeight : height,
                .decodeTimeUs = decodeTimeUs_ + elapsedUs(start), .hardwareDecoded = true, .d3d11RgbaTexture = std::move(rgba)};
    }
};
}

std::unique_ptr<VideoDecoderBackend> makeNativeHevc444Decoder(void* displayDevice)
{
    if (!displayDevice) return {};
    auto& device = *static_cast<ID3D11Device*>(displayDevice);
    const auto vendor = adapterVendor(device);
    if (vendor != 0x10de && vendor != 0x8086) return {};
    const bool qsv = vendor == 0x8086;
    const auto* codec = avcodec_find_decoder_by_name(qsv ? "hevc_qsv" : "hevc_cuvid");
    if (!codec) return {};
    return std::make_unique<Hevc444Decoder>(device, codec, qsv);
}
}
