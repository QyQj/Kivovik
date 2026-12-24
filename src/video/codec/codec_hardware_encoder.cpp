module;
#include <windows.h>
#include <d3d11_4.h>
#include <wrl/client.h>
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

bool checkNative444(ID3D11Device& device, VideoCodec codec)
{
    constexpr int width = 640, height = 360;
    HardwareVideoEncoder encoder(device, width, height, {.codec = codec, .preference = EncoderPreference::hardware,
        .chroma444 = true, .native444 = true});
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> bgra;
    check(device.CreateTexture2D(&desc, nullptr, &bgra), "Allocate native 4:4:4 test texture");
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
    check(device.CreateRenderTargetView(bgra.Get(), nullptr, &target), "Create native 4:4:4 test target");
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    device.GetImmediateContext(&context);
    constexpr float color[]{0.75f, 0.125f, 0.25f, 1.0f};
    context->ClearRenderTargetView(target.Get(), color);
    EncoderSurface source(bgra.Detach(), [](ID3D11Texture2D* v) { v->Release(); });
    const auto frame = encoder.encode({source, {}});
    return frame && frame->keyFrame && frame->native444 && hasFullChroma(codec, frame->bytesWithoutFiller());
}

bool checkHardwareCodec(VideoCodec codec, ID3D11Device& device, const EncoderSurface& surface, std::uint32_t vendor)
{
    if (!surface) return false;
    D3D11_TEXTURE2D_DESC desc{};
    surface->GetDesc(&desc);
    const int w = static_cast<int>(desc.Width), h = static_cast<int>(desc.Height);
    if (hardwarePath(vendor) == HardwarePath::compatibility) {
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

VideoCapabilities softwareEncoderCapabilities()
{
    VideoCapabilities caps;
    caps.softwareCodecs = 0;
    for (auto codec : videoCodecs)
        if (softwareEncoder(codec) && (codec == VideoCodec::h264 || checkSoftwareCodec(codec)))
            caps.softwareCodecs |= codecBit(codec);
    return caps;
}

bool probeEncoderFeature(ID3D11Device& device, std::string_view stage)
{
    const auto vendor = adapterVendor(device);
    if (stage == "roi") return vendor == 0x1002 && amfRoiAvailable(device);
    if (stage == "hevc444") return hardwarePath(vendor) == HardwarePath::nativeGpu && checkNative444(device, VideoCodec::hevc);
    if (stage == "av1-444") return vendor == 0x8086 && checkNative444(device, VideoCodec::av1);
    const bool hevcRoi = stage == "hevc-roi" && vendor == 0x1002;
    if (!hevcRoi && stage != "h264" && stage != "hevc" && stage != "av1") return false;
    const auto codec = stage == "h264" ? VideoCodec::h264 : stage == "hevc" ? VideoCodec::hevc : VideoCodec::av1;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 640;
    desc.Height = 384;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_NV12;
    const std::vector<std::uint8_t> gray(desc.Width * desc.Height * 3 / 2, 128);
    D3D11_SUBRESOURCE_DATA data{gray.data(), desc.Width, 0};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    check(device.CreateTexture2D(&desc, &data, &texture), "Allocate NV12 encoder test texture");
    EncoderSurface surface(texture.Detach(), [](ID3D11Texture2D* value) { value->Release(); });
    if (hevcRoi) {
        auto encoder = EncoderRegistry{}.create({.width = int(desc.Width), .height = int(desc.Height),
            .codec = VideoCodec::hevc, .preference = EncoderPreference::hardware,
            .adapterVendorId = vendor, .nativeD3d11Device = &device});
        if (!encoder || encoder->caps().roiBlockSize != 64) return false;
        std::vector<RoiBlockClass> blocks((desc.Width / 64) * (desc.Height / 64), RoiBlockClass::StaticNeutral);
        blocks.front() = RoiBlockClass::MotionCompress;
        std::vector<std::byte> buffer(maxDesktopFrameBytes);
        const auto result = encoder->encode({.gpuD3d11Nv12Texture = surface.get()}, {.roiBlocks = blocks}, buffer);
        return result && result->roiAttached && result->isKeyFrame;
    }
    return checkHardwareCodec(codec, device, surface, vendor);
}

struct HardwareVideoEncoder::Impl {
    const bool paired;
    std::optional<AmfH264Encoder> amf;
    std::optional<Encoder> ffmpeg;
    std::unique_ptr<VideoEncoderBackend> backend;
    std::unique_ptr<std::byte[]> accessUnit;
    std::vector<RoiBlockClass> roiBlocks;
    VideoSettings video;
    const int width, height;

    Impl(ID3D11Device& device, int w, int h, VideoSettings settings)
        : paired(settings.chroma444 && !settings.native444), video(settings), width(w), height(h)
    {
        const auto vendor = adapterVendor(device);
        const bool nativeDriver = hardwarePath(vendor) == HardwarePath::nativeGpu;
        const bool hevcRoi = settings.codec == VideoCodec::hevc && settings.roiEnabled;
        if (nativeDriver || hevcRoi || (paired && settings.codec != VideoCodec::h264 && vendor == 0x1002)) {
            backend = EncoderRegistry{}.create({.width = paired ? chroma444Dimension(w) : w,
                .height = paired ? chroma444Dimension(h) : h,
                .frameRate = settings.frameRate, .bitrateBps = settings.bitrate, .codec = settings.codec,
                .preference = EncoderPreference::hardware, .adapterVendorId = vendor, .nativeD3d11Device = &device,
                .pairedChroma = paired, .native444 = settings.native444});
            if (hevcRoi && (!backend || backend->caps().roiBlockSize != 64))
                throw std::runtime_error("AMF HEVC ROI unavailable");
            if (!backend && nativeDriver) throw std::runtime_error("Native GPU encoder unavailable");
            if (backend) {
                accessUnit = std::make_unique_for_overwrite<std::byte[]>(maxDesktopFrameBytes);
                return;
            }
        }
        if (settings.codec == VideoCodec::h264 && vendor == 0x1002) {
            try {
                amf.emplace(device, w, h, settings);
                return;
            } catch (const std::runtime_error& error) {
                qWarning("Native AMF H.264 unavailable: %s", error.what());
            }
        }
        ffmpeg.emplace(w, h, settings, &device);
    }

    std::optional<EncodedVideoFrame> encodeTexture(const EncoderSurface& surface, const VideoCaptureRate& rate,
        bool refresh = false, std::optional<std::span<const VideoRectangle>> roi = {})
    {
        if (amf) return amf->encode(*surface, roi, refresh, rate);
        if (backend) {
            EncodeFrameInput input;
            if (video.native444) input.gpuD3d11RgbTexture = surface.get();
            else input.gpuD3d11Nv12Texture = surface.get();
            // The compatibility capturer reports rectangles instead of the pipeline's 16x16 bitmap.
            roiBlocks.clear();
            if (roi && !roi->empty() && backend->caps().roiBlockSize == 64) {
                const int columns = (width + 63) / 64;
                roiBlocks.assign(columns * ((height + 63) / 64), RoiBlockClass::StaticNeutral);
                for (const auto& rect : *roi) {
                    const int left = rect.x / 64, right = (rect.x + rect.width + 63) / 64;
                    const int bottom = (rect.y + rect.height + 63) / 64;
                    for (int y = rect.y / 64; y < bottom; ++y)
                        std::fill_n(roiBlocks.begin() + y * columns + left, right - left, RoiBlockClass::MotionCompress);
                }
            }
            const auto result = backend->encode(input,
                {.targetBitrateBps = video.bitrate, .refMode = refresh ? ReferenceMode::ForceKeyFrame : ReferenceMode::NormalP,
                 .roiBlocks = roiBlocks},
                {accessUnit.get(), maxDesktopFrameBytes});
            if (!result || !result->payloadBytes || result->needsInput)
                throw std::runtime_error("Missing native hardware picture");
            EncodedVideoFrame frame{width, height, {}, result->isKeyFrame, VideoEncoder::hardware, false,
                video.codec, result->encodeTimeUs, false, video.frameRate};
            frame.chroma444 = frame.native444 = video.native444;
            frame.bytes.assign(accessUnit.get(), accessUnit.get() + result->payloadBytes);
            return frame;
        }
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
    return impl->amf || impl->backend || impl->ffmpeg->supportsIndependentRefresh();
}

bool HardwareVideoEncoder::tryUpdateBitrate(unsigned bitrate)
{
    if (impl->backend) {
        if (bitrate < minEncoderBitrate || bitrate > maxVideoBitrate) return false;
        impl->video.bitrate = bitrate;
        return true;
    }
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
    if (!surfaces[0] || (impl->paired && !surfaces[1])) return {};
    if (impl->paired && roi) throw std::runtime_error("Paired 4:4:4 does not support ROI");
    auto frame = impl->encodeTexture(surfaces[0], rate, refresh, roi);
    if (!frame || !impl->paired) return frame;

    // Both pictures share a reference chain. Only the main picture starts a refresh.
    const auto aux = impl->encodeTexture(surfaces[1], rate);
    if (!aux) throw std::runtime_error("Missing paired 4:4:4 auxiliary picture");
    const auto mainBytes = frame->bytesWithoutFiller(), auxBytes = aux->bytesWithoutFiller();
    if (mainBytes.empty() || auxBytes.empty()) throw std::runtime_error("Empty paired 4:4:4 picture");
    const auto packedBytes = mainBytes.size() + auxBytes.size() + chromaSubframeHeaderBytes;
    frame->chroma444 = true;
    frame->encodeTimeUs += aux->encodeTimeUs;
    if (auto& stats = frame->amfH264) {
        const auto& auxStats = *aux->amfH264;
        stats->outputBytes += auxStats.outputBytes;
        if (stats->averageQp && auxStats.averageQp)
            stats->averageQp = (*stats->averageQp + *auxStats.averageQp + 1) / 2;
        else stats->averageQp.reset();
    }
    if (packedBytes > maxDesktopFrameBytes) {
        frame->rejectedBytes = packedBytes;
        frame->bytes.clear();
        return frame;
    }
    frame->bytes = packChromaSubframes(mainBytes, auxBytes);
    return frame;
}
}
