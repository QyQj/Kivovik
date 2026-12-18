module;
#include <windows.h>
#include <d3d11_4.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/opt.h>
}
#include <wrl/client.h>

module kivovik.video:ffmpeg_encoder;

import kivovik.video;
import :ffmpeg;
import :d3d11_encoder;
import :frame_payload;
import std;

namespace kivovik {

using Microsoft::WRL::ComPtr;

UINT adapterVendor(ID3D11Device& device)
{
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    check(device.QueryInterface(IID_PPV_ARGS(&dxgi)), "Get capture device adapter");
    check(dxgi->GetAdapter(&adapter), "Get capture adapter");
    check(adapter->GetDesc(&desc), "Identify capture adapter");
    return desc.VendorId;
}

const AVCodec* softwareEncoder(VideoCodec codec)
{
    constexpr const char* names[] = {"libx264", "libx265", "libaom-av1"};
    return avcodec_find_encoder_by_name(names[std::to_underlying(codec)]);
}

const AVCodec* hardwareEncoder(ID3D11Device& device, VideoCodec codec)
{
    const auto vendor = adapterVendor(device);
    const char* prefix = codec == VideoCodec::h264 ? "h264" : codec == VideoCodec::hevc ? "hevc" : "av1";
    // The FFmpeg MF backend also accepts native D3D11 textures.
    const char* backend = vendor == 0x1002 ? "amf" : vendor == 0x10de ? "nvenc" : "mf";
    return avcodec_find_encoder_by_name(std::format("{}_{}", prefix, backend).c_str());
}

// Validate the SPS rather than accepting a driver that silently subsampled RGB input.
bool hevcHasFullChroma(std::span<const std::byte> accessUnit)
{
    if (accessUnit.empty() || accessUnit.size() > maxDesktopFrameBytes) return false;
    std::unique_ptr<AVCodecParserContext, decltype(&av_parser_close)> parser(
        av_parser_init(AV_CODEC_ID_HEVC), av_parser_close);
    if (!parser) return false;
    parser->flags |= PARSER_FLAG_COMPLETE_FRAMES;
    Context ctx(allocated(avcodec_alloc_context3(decoderFor(VideoCodec::hevc, false))));
    Packet packet(allocated(av_packet_alloc()));
    avCheck(av_new_packet(packet.get(), static_cast<int>(accessUnit.size())), "Allocate HEVC format check packet");
    std::memcpy(packet->data, accessUnit.data(), accessUnit.size());
    std::uint8_t* parsed = nullptr;
    int length = 0;
    const auto consumed = av_parser_parse2(parser.get(), ctx.get(), &parsed, &length, packet->data,
        packet->size, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    return consumed == packet->size && length > 0 && parser->format == AV_PIX_FMT_YUV444P;
}

class Encoder {
public:
    Context context;
    VideoSettings settings;
    int width, height;
    std::int64_t sequence = 0;
    bool hardware = false;

    Encoder(int w, int h, VideoSettings video, ID3D11Device* device)
        : settings(video), width(w), height(h)
    {
        if (!validVideoSize(w, h) || !validVideoSettings(video, minEncoderBitrate)) throw std::invalid_argument("Invalid encoder configuration");
        hardware = device != nullptr;
        const bool native444 = video.nativeHevc444;
        const bool paired = video.chroma444 && !native444;
        if (paired && !device) throw std::invalid_argument("Paired 4:4:4 requires hardware encoding");
        const auto* codec = device ? hardwareEncoder(*device, video.codec) : softwareEncoder(video.codec);
        if (native444 && device) throw std::runtime_error("Native HEVC 4:4:4 requires a native GPU provider");
        if (!codec) throw std::runtime_error("FFmpeg encoder unavailable");
        context.reset(allocated(avcodec_alloc_context3(codec)));
        auto& ctx = *context;
        ctx.width = paired ? chroma444Dimension(w) : w;
        ctx.height = paired ? chroma444Dimension(h) : h;
        ctx.framerate = {video.frameRate * (paired ? 2 : 1), 1};
        ctx.time_base = av_inv_q(ctx.framerate);
        ctx.gop_size = INT_MAX;
        ctx.max_b_frames = 0;
        ctx.flags |= AV_CODEC_FLAG_LOW_DELAY;
        ctx.pix_fmt = device ? AV_PIX_FMT_D3D11 : AV_PIX_FMT_YUV420P;
        ctx.colorspace = AVCOL_SPC_BT709;
        ctx.color_range = AVCOL_RANGE_MPEG;
        ctx.color_primaries = AVCOL_PRI_BT709;
        ctx.color_trc = AVCOL_TRC_BT709;
        setRate(video.bitrate);
        const auto option = [&](const char* name, const char* value) {
            avCheck(av_opt_set(ctx.priv_data, name, value, 0), name);
        };
        const std::string_view name(codec->name);
        if (native444) ctx.pix_fmt = AV_PIX_FMT_YUV444P;
        if (device) {
            auto gpu = deviceContext(*device);
            if (name == "h264_amf" && !video.chroma444) {
                AVBufferRef* amf = nullptr;
                avCheck(av_hwdevice_ctx_create_derived(&amf, AV_HWDEVICE_TYPE_AMF, gpu.get(), 0),
                        "Share the capture device with FFmpeg AMF");
                gpu.reset(amf);
                ctx.pix_fmt = AV_PIX_FMT_AMF_SURFACE;
            }
            ctx.hw_frames_ctx = allocated(av_hwframe_ctx_alloc(gpu.get()));
            auto* frames = reinterpret_cast<AVHWFramesContext*>(ctx.hw_frames_ctx->data);
            frames->format = ctx.pix_fmt;
            frames->sw_format = AV_PIX_FMT_NV12;
            frames->width = ctx.width;
            frames->height = ctx.height;
            avCheck(av_hwframe_ctx_init(ctx.hw_frames_ctx), "Initialize encoder texture context");
        }
        if (device) {
            if (name.ends_with("_amf")) {
                option("usage", "ultralowlatency");
                option("async_depth", "1");
                option("rc", "cbr");
                option("forced_idr", "1");
                if (video.codec == VideoCodec::h264) {
                    const bool lowBitsPerPixel = amfH264LowBitsPerPixel(video.bitrate, ctx.framerate.num, ctx.width * ctx.height);
                    ctx.rc_buffer_size = amfH264BufferBits(video.bitrate, ctx.framerate.num, lowBitsPerPixel);
                    option("max_au_size", std::to_string(amfH264AccessUnitBits(video.bitrate, ctx.framerate.num)).c_str());
                    option("enforce_hrd", "1");
                }
            } else if (name.ends_with("_nvenc")) {
                option("tune", "ull");
                option("zerolatency", "1");
                option("delay", "0");
                option("rc", "cbr");
            } else {
                option("hw_encoding", "1");
                option("rate_control", "cbr");
            }
        } else if (video.codec == VideoCodec::av1) {
            option("usage", "realtime");
            option("cpu-used", "8");
            option("lag-in-frames", "0");
            option("row-mt", "1");
            ctx.thread_count = std::clamp<int>(std::thread::hardware_concurrency(), 1, 8);
        } else {
            option("preset", "veryfast");
            option("tune", "zerolatency");
            if (video.codec == VideoCodec::h264) {
                option("forced-idr", "1");
                option("x264-params", "keyint=infinite:scenecut=0:repeat-headers=1");
            } else {
                option("forced-idr", "1");
                std::string params = "keyint=-1:scenecut=0:repeat-headers=1:strict-cbr=1:open-gop=0:log-level=error";
                if (std::min(w, h) < 64) params += ":ctu=32";
                option("x265-params", params.c_str());
            }
        }
        avCheck(avcodec_open2(&ctx, codec, nullptr), codec->name);
    }

    void setRate(unsigned bitrate)
    {
        settings.bitrate = bitrate;
        auto& ctx = *context;
        ctx.bit_rate = ctx.rc_min_rate = ctx.rc_max_rate = bitrate;
        ctx.rc_buffer_size = std::max<int>(bitrate / 2, 2 * bitrate / ctx.framerate.num);
    }

    bool supportsIndependentRefresh() const
    {
        const std::string_view name(context->codec->name);
        return (!settings.chroma444 || settings.nativeHevc444) && (name == "libx264" || name == "h264_amf" || name == "libx265" || name == "libaom-av1");
    }

    std::optional<EncodedVideoFrame> encode(AVFrame& input, bool refresh = false)
    {
        if (refresh && !supportsIndependentRefresh()) return {};
        const auto start = Clock::now();
        input.pts = sequence++;
        input.pict_type = input.pts == 0 || refresh ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_P;
        input.color_range = context->color_range;
        input.colorspace = context->colorspace;
        avCheck(avcodec_send_frame(context.get(), &input), "Submit frame to FFmpeg");
        Packet packet(allocated(av_packet_alloc()));
        const auto status = avcodec_receive_packet(context.get(), packet.get());
        if (status == AVERROR(EAGAIN) && settings.codec != VideoCodec::h264 && !hardware) return {};
        avCheck(status, "Receive low-delay FFmpeg packet");
        if (packet->pts != input.pts)
            throw std::runtime_error("FFmpeg reordered the low-delay stream");
        const auto bytes = std::as_bytes(std::span(packet->data, packet->size));
        const bool key = packet->flags & AV_PKT_FLAG_KEY;
        const bool independent = key && (settings.codec == VideoCodec::av1 ? hasIndependentAv1Picture(bytes)
            : settings.codec == VideoCodec::hevc ? hasIndependentHevcPicture(bytes)
            : !supportsIndependentRefresh() || hasIndependentH264Picture(bytes));
        if (input.pts == 0 && !independent)
            throw std::runtime_error("FFmpeg did not start with an independent frame");
        if ((refresh || key) && !independent) throw std::runtime_error("Missing independent refresh frame");
        EncodedVideoFrame frame{width, height, {}, refresh || key,
            hardware ? VideoEncoder::hardware : VideoEncoder::software, false, settings.codec};
        frame.chroma444 = frame.nativeHevc444 = settings.nativeHevc444;
        frame.bytes.assign(bytes.begin(), bytes.end());
        frame.encodeTimeUs = elapsedUs(start);
        frame.frameRate = settings.frameRate;
        return frame;
    }
};
}
