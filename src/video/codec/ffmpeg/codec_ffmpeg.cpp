module;
#include <windows.h>
#include <d3d11_4.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext_d3d11va.h>
}

module kivovik.video:ffmpeg;

import kivovik.video;
import std;

namespace kivovik {

const AVCodec* decoderFor(VideoCodec codec, bool hardware)
{
    if (codec == VideoCodec::av1)
        return avcodec_find_decoder_by_name(hardware ? "av1" : "libdav1d");
    return avcodec_find_decoder(codec == VideoCodec::hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
}

void check(HRESULT result, std::string_view operation)
{
    if (FAILED(result))
        throw std::runtime_error(std::format("{} (0x{:08X})", operation, static_cast<std::uint32_t>(result)));
}


void avCheck(int result, const char* operation)
{
    if (result >= 0) return;
    char reason[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(result, reason, sizeof(reason));
    throw std::runtime_error(std::format("{}: {}", operation, reason));
}

template<auto Free> struct AvDeleter {
    template<class T> void operator()(T* p) const { Free(&p); }
};
using Context = std::unique_ptr<AVCodecContext, AvDeleter<avcodec_free_context>>;
using Frame = std::unique_ptr<AVFrame, AvDeleter<av_frame_free>>;
using Packet = std::unique_ptr<AVPacket, AvDeleter<av_packet_free>>;
using Buffer = std::unique_ptr<AVBufferRef, AvDeleter<av_buffer_unref>>;
using Clock = std::chrono::steady_clock;

template<class T> T* allocated(T* p)
{
    if (!p) throw std::bad_alloc{};
    return p;
}

std::uint32_t elapsedUs(Clock::time_point start)
{
    return static_cast<std::uint32_t>(std::max<std::int64_t>(1, std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count()));
}

bool matchesDecodedSize(const AVFrame& picture, AVCodecID codec, int width, int height)
{
    if (picture.width == width && picture.height == height) return true;
    if (codec != AV_CODEC_ID_AV1) return false;
    // AMF also uses the 1080 -> 1082 padding pattern at scaled sizes such as 640x360.
    if (width % 64 == 0 && height % 16 == 8 && picture.width == width && picture.height == height + 2) return true;
    return picture.width == ((width + 63) & ~63) && picture.height == ((height + 15) & ~15);
}

bool receiveD3d11vaPicture(AVCodecContext& decoder, AVPacket& packet, AVFrame& frame,
    std::span<const std::byte> bytes, int width, int height)
{
    avCheck(av_new_packet(&packet, static_cast<int>(bytes.size())), "Allocate D3D11VA packet");
    std::memcpy(packet.data, bytes.data(), bytes.size());
    const auto submitted = avcodec_send_packet(&decoder, &packet);
    av_packet_unref(&packet);
    avCheck(submitted, "Submit D3D11VA packet");
    const auto received = avcodec_receive_frame(&decoder, &frame);
    if (received == AVERROR(EAGAIN)) return false;
    avCheck(received, "Receive D3D11VA picture");
    if (frame.format != AV_PIX_FMT_D3D11 || !matchesDecodedSize(frame, decoder.codec_id, width, height)
        || (frame.flags & AV_FRAME_FLAG_CORRUPT) || frame.decode_error_flags)
        throw std::runtime_error(std::format("Invalid D3D11VA picture {}x{} for {}x{} (format {}, errors {})",
            frame.width, frame.height, width, height, frame.format, frame.decode_error_flags));
    return true;
}

Buffer deviceContext(ID3D11Device& device, ID3D11VideoContext* videoContext = nullptr)
{
    Buffer buffer(allocated(av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA)));
    auto* context = reinterpret_cast<AVHWDeviceContext*>(buffer->data);
    device.AddRef();
    auto* d3d11 = static_cast<AVD3D11VADeviceContext*>(context->hwctx);
    d3d11->device = &device;
    if (videoContext) videoContext->AddRef();
    d3d11->video_context = videoContext;
    avCheck(av_hwdevice_ctx_init(buffer.get()), "Share D3D11 device with FFmpeg");
    return buffer;
}
}
