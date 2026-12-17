module;
#include <windows.h>
#include <d3d11_4.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext_d3d11va.h>
}
#include <QLoggingCategory>

module kivovik.video;

import :ffmpeg;
import :ffmpeg_encoder;
import :d3d11_encoder;
import :amf_encoder;
import :frame_payload;
import std;

namespace kivovik {

namespace {
bool checkSoftwareCodec(VideoCodec codec)
{
    try {
        constexpr int width = 128, height = 96;
        SoftwareVideoEncoder encoder(width, height, {.codec = codec, .preference = EncoderPreference::software});
        const auto first = encoder.encode(std::vector<std::uint32_t>(width * height, 0xff808080));
        return first && first->keyFrame && VideoDecoder{}.decode(*first).has_value();
    } catch (const std::runtime_error& error) {
        qInfo("Software codec %u unavailable: %s", unsigned(codec), error.what());
        return false;
    }
}

bool checkHardwareCodec(VideoCodec codec, ID3D11Device& device, const EncoderSurface& surface, bool& compatibility)
{
    if (!surface) return false;
    D3D11_TEXTURE2D_DESC desc{};
    surface->GetDesc(&desc);
    const int w = static_cast<int>(desc.Width), h = static_cast<int>(desc.Height);
    const auto vendor = adapterVendor(device);
    compatibility = vendor != 0x1002;
    if (compatibility) {
        HardwareVideoEncoder encoder(device, w, h, {.codec = codec, .preference = EncoderPreference::hardware});
        const auto frame = encoder.encode({surface, {}});
        return frame && frame->keyFrame && VideoDecoder{}.decode(*frame).has_value();
    }
    auto encoder = EncoderRegistry{}.create({.width = w, .height = h, .codec = codec,
        .preference = EncoderPreference::hardware, .adapterVendorId = vendor, .nativeD3d11Device = &device});
    if (!encoder) return false;
    std::vector<std::byte> buffer(maxDesktopFrameBytes);
    const auto result = encoder->encode({.gpuD3d11Nv12Texture = surface.get()},
        {.refMode = ReferenceMode::ForceKeyFrame}, buffer);
    if (!result || !result->isHardware || !result->isKeyFrame) return false;
    buffer.resize(result->payloadBytes);
    return VideoDecoder{}.decode({w, h, std::move(buffer), true, VideoEncoder::hardware, true, codec}).has_value();
}
}

VideoCapabilities encoderCapabilities(ID3D11Device* device, const EncoderSurface& surface, bool* compatibilityHardware)
{
    VideoCapabilities caps;
    caps.softwareCodecs = 0;
    for (auto codec : videoCodecs) {
        if (!device && softwareEncoder(codec) && (codec == VideoCodec::h264 || checkSoftwareCodec(codec)))
            caps.softwareCodecs |= codecBit(codec);
        if (device && codec == VideoCodec::h264) {
            caps.hardwareCodecs |= codecBit(codec); // The desktop startup check already encoded this format.
        } else if (device) {
            try {
                if (compatibilityHardware && checkHardwareCodec(codec, *device, surface, *compatibilityHardware))
                    caps.hardwareCodecs |= codecBit(codec);
            } catch (const std::runtime_error& e) {
                qInfo("Hardware codec %u unavailable: %s", unsigned(codec), e.what());
            }
        }
    }
    caps.chroma444 = device && canWriteNv12Planes(*device);
    caps.canUseAmfRoi = device && adapterVendor(*device) == 0x1002 && amfRoiAvailable(*device);
    return caps;
}

struct HardwareVideoEncoder::Impl {
    std::optional<AmfH264Encoder> amf;
    std::optional<Encoder> ffmpeg;

    Impl(ID3D11Device& device, int w, int h, VideoSettings settings)
    {
        if (settings.codec == VideoCodec::h264 && !settings.chroma444 && adapterVendor(device) == 0x1002) {
            try {
                amf.emplace(device, w, h, settings);
                return;
            } catch (const std::runtime_error& error) {
                qWarning("Native AMF H.264 unavailable: %s", error.what());
            }
        }
        ffmpeg.emplace(w, h, settings, &device);
    }

    std::optional<EncodedVideoFrame> encodeTexture(const EncoderSurface& surface, bool refresh = false,
                                                   std::optional<std::span<const VideoRectangle>> roi = {})
    {
        Frame input(allocated(av_frame_alloc()));
        input->width = ffmpeg->context->width;
        input->height = ffmpeg->context->height;
        input->format = ffmpeg->context->pix_fmt;
        input->hw_frames_ctx = allocated(av_buffer_ref(ffmpeg->context->hw_frames_ctx));
        if (input->format == AV_PIX_FMT_AMF_SURFACE) {
            wrapAmfInput(*input, surface, roi);
            return ffmpeg->encode(*input, refresh);
        }
        if (roi) throw std::runtime_error("The active hardware encoder does not support AMF ROI");
        input->data[0] = reinterpret_cast<uint8_t*>(surface.get());
        auto owner = std::make_unique<EncoderSurface>(surface);
        input->buf[0] = allocated(av_buffer_create(input->data[0], 1, [](void* p, uint8_t*) {
            delete static_cast<EncoderSurface*>(p);
        }, owner.get(), AV_BUFFER_FLAG_READONLY));
        owner.release();
        return ffmpeg->encode(*input, refresh);
    }
};

HardwareVideoEncoder::HardwareVideoEncoder(ID3D11Device& device, int w, int h, VideoSettings settings)
    : impl(std::make_unique<Impl>(device, w, h, settings)) {}
HardwareVideoEncoder::~HardwareVideoEncoder() = default;

bool HardwareVideoEncoder::supportsIndependentRefresh() const
{
    return impl->amf || impl->ffmpeg->supportsIndependentRefresh();
}

bool HardwareVideoEncoder::tryUpdateBitrate(unsigned bitrate)
{
    if (!impl->amf) return false;
    try {
        impl->amf->updateBitrate(bitrate);
        return true;
    } catch (const std::runtime_error& error) {
        qWarning("Native AMF H.264 bitrate update failed: %s", error.what());
        return false;
    }
}

std::optional<EncodedVideoFrame> HardwareVideoEncoder::encode(const EncoderSurfaces& surfaces,
    std::optional<std::span<const VideoRectangle>> roi, bool refresh, VideoCaptureRate rate)
{
    if (!surfaces[0]) return {};
    if (impl->amf) return impl->amf->encode(*surfaces[0], roi, refresh, rate);
    auto frame = impl->encodeTexture(surfaces[0], refresh, roi);
    if (!frame || !impl->ffmpeg->settings.chroma444) return frame;

    const auto aux = impl->encodeTexture(surfaces[1]);
    const auto mainBytes = frame->bytesWithoutFiller(), auxBytes = aux->bytesWithoutFiller();
    const auto packedBytes = mainBytes.size() + auxBytes.size() + chromaSubframeHeaderBytes;
    frame->chroma444 = true;
    if (packedBytes > maxDesktopFrameBytes) {
        frame->rejectedBytes = packedBytes;
        frame->bytes.clear();
        return frame;
    }
    frame->bytes = packChromaSubframes(mainBytes, auxBytes);
    frame->encodeTimeUs += aux->encodeTimeUs;
    return frame;
}
}
