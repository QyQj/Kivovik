module;
#include <windows.h>
#include <d3d11_4.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext_d3d11va.h>
}
#include <wrl/client.h>
#include <QByteArray>
#include <QDebug>

module kivovik.video;

import :ffmpeg;
import :ffmpeg_encoder;
import :d3d11_encoder;
import :d3d11_decoder;
import :frame_payload;
import std;

namespace kivovik {

using Microsoft::WRL::ComPtr;

std::uint32_t availableVideoDecoders()
{
    std::uint32_t formats = 0;
    for (auto codec : videoCodecs) if (decoderFor(codec, false)) formats |= codecBit(codec);
    return formats;
}

struct VideoDecoder::Impl {
    explicit Impl(void* device) : displayDevice(static_cast<ID3D11Device*>(device)) {}

    ComPtr<ID3D11Device> displayDevice;
    std::optional<D3D11DecoderOutput> hardwareOutput;

    Context decoder;
    int width = 0, height = 0, frameRate = 0;
    std::unique_ptr<VideoDecoderBackend> backend;
    VideoCodec pairedCodec{};
    VideoCodec backendFormat{};
    DisplayResolution backendSize;
    bool backendSoftware = false;
    bool native444 = false;

    bool submit(const EncodedVideoFrame& frame)
    {
        if (!validVideoSize(frame.width, frame.height) || frame.bytes.size() > maxDesktopFrameBytes
            || frame.frameRate < minDesktopFrameRate || frame.frameRate > maxDesktopFrameRate)
            throw std::invalid_argument("Invalid video decoding parameters");
        if (!usesVideoPipeline(frame.codec) || frame.pairedChroma()
            || (frame.native444 && (!frame.chroma444 || frame.codec == VideoCodec::h264
                || frame.encoder != VideoEncoder::hardware)))
            throw std::invalid_argument("Expected a single video picture");
        decoder.reset();
        hardwareOutput.reset();
        if (backendFormat != frame.codec || native444 != frame.chroma444) {
            backend.reset();
            native444 = frame.chroma444;
            backendSoftware = false;
            backendFormat = frame.codec;
        }
        if (frame.codec == VideoCodec::av1 && (frame.ltrRecovery
            || (frame.keyFrame && !hasIndependentAv1Picture(frame.bytes, frame.native444)))) {
            backend.reset();
            throw KeyFrameRequired("Expected AV1 sequence header and visible key frame");
        }
        if (frame.codec == VideoCodec::hevc && (frame.ltrRecovery
            || (frame.keyFrame && !hasIndependentHevcPicture(frame.bytesWithoutFiller())))) {
            backend.reset();
            throw KeyFrameRequired("Expected HEVC VPS, SPS, PPS and IDR");
        }
        const DisplayResolution size{frame.width, frame.height};
        if ((!backend || backendSize != size || frame.streamStart) && !frame.keyFrame) {
            backend.reset();
            throw KeyFrameRequired("An independent key frame is required to establish the reference chain");
        }
        if ((backendSoftware || native444) && (backendSize != size || frame.streamStart)) backend.reset();
        try {
            if (native444) {
                if (!backend && displayDevice)
                    backend = frame.codec == VideoCodec::av1 ? makeNativeAv1HighDecoder(displayDevice.Get())
                                                             : makeNativeHevc444Decoder(displayDevice.Get());
            } else if (!backend && !backendSoftware) {
                backend = makeD3d11vaDecoder(frame.codec, displayDevice.Get());
            }
            if (!backend && !native444) {
                backendSoftware = true;
                backend = makeSoftwareDecoder(frame.codec);
            }
            if (!backend) throw std::runtime_error("video decoder unavailable");
            backendSize = size;
            const bool decoded = backend->decodePacket(frame.bytesWithoutFiller(),
                {static_cast<std::uint32_t>(frame.timing.number),
                    frame.sourceWidth ? frame.sourceWidth : frame.width, frame.sourceHeight ? frame.sourceHeight : frame.height,
                    frame.width, frame.height,
                    frame.keyFrame, frame.codec, frame.streamStart, native444});
            if (!decoded && (native444 || backendSoftware || frame.ltrRecovery))
                throw std::runtime_error("video decoder rejected an access unit");
            return decoded;
        } catch (const KeyFrameRequired&) {
            backend.reset();
            throw;
        } catch (const std::runtime_error& error) {
            backend.reset();
            if (displayDevice && FAILED(displayDevice->GetDeviceRemovedReason())) throw;
            if (native444 || std::exchange(backendSoftware, true)) throw;
            qWarning("Using software video decode: %s", error.what());
            if (!frame.keyFrame) throw;
            return submit(frame);
        }
    }

    std::optional<DecodedVideoFrame> present(const EncodedVideoFrame& frame)
    {
        if (!backend) return {};
        try {
            auto output = backend->presentLatest(frame.sourceWidth ? frame.sourceWidth : frame.width,
                frame.sourceHeight ? frame.sourceHeight : frame.height);
            if (!output.d3d11RgbaTexture && !output.pixels) return {};
            return DecodedVideoFrame{output.width, output.height, std::move(output.pixels), output.decodeTimeUs,
                output.hardwareDecoded, std::move(output.d3d11RgbaTexture), output.sourceWidth, output.sourceHeight};
        } catch (const std::runtime_error& error) {
            backend.reset();
            if (displayDevice && FAILED(displayDevice->GetDeviceRemovedReason())) throw;
            if (native444 || std::exchange(backendSoftware, true)) throw;
            qWarning("Using software video presentation: %s", error.what());
            if (!frame.keyFrame) throw;
            return submit(frame) ? present(frame) : std::nullopt;
        }
    }
    static AVPixelFormat chooseHardwareFormat(AVCodecContext* ctx, const AVPixelFormat* choices)
    {
        for (; *choices != AV_PIX_FMT_NONE; ++choices) {
            if (*choices != AV_PIX_FMT_D3D11) continue;
            AVBufferRef* frames = nullptr;
            if (avcodec_get_hw_frames_parameters(ctx, ctx->hw_device_ctx, *choices, &frames) < 0) break;
            auto* params = reinterpret_cast<AVHWFramesContext*>(frames->data);
            static_cast<AVD3D11VAFramesContext*>(params->hwctx)->BindFlags |= D3D11_BIND_SHADER_RESOURCE;
            if (av_hwframe_ctx_init(frames) < 0) {
                av_buffer_unref(&frames);
                break;
            }
            av_buffer_unref(&ctx->hw_frames_ctx);
            ctx->hw_frames_ctx = frames;
            return *choices;
        }
        return AV_PIX_FMT_NONE;
    }

    void configureChroma444(const EncodedVideoFrame& frame)
    {
        decoder.reset();
        hardwareOutput.reset();
        width = chroma444Dimension(frame.width);
        height = chroma444Dimension(frame.height);
        frameRate = frame.frameRate;
        if (!displayDevice || FAILED(displayDevice->GetDeviceRemovedReason()))
            throw std::runtime_error("4:4:4 requires an active D3D11 display");
        hardwareOutput.emplace(displayDevice.Get());
        pairedCodec = frame.codec;
        const auto* codec = decoderFor(pairedCodec, true);
        if (!codec) throw std::runtime_error("FFmpeg decoder unavailable");
        decoder.reset(allocated(avcodec_alloc_context3(codec)));
        decoder->thread_count = 1;
        decoder->flags |= AV_CODEC_FLAG_LOW_DELAY;
        decoder->max_pixels = static_cast<int64_t>(width + 128) * (height + 128);
        decoder->hw_device_ctx = allocated(av_buffer_ref(hardwareOutput->ffmpegDevice.get()));
        decoder->get_format = chooseHardwareFormat;
        avCheck(avcodec_open2(decoder.get(), codec, nullptr), codec->name);
    }

    Frame decodeUnit(std::span<const std::byte> bytes)
    {
        Packet packet(allocated(av_packet_alloc()));
        avCheck(av_new_packet(packet.get(), static_cast<int>(bytes.size())), "Allocate padded decoder packet");
        std::memcpy(packet->data, bytes.data(), bytes.size());
        avCheck(avcodec_send_packet(decoder.get(), packet.get()), "Submit FFmpeg decoder packet");
        Frame decoded(allocated(av_frame_alloc()));
        const int result = avcodec_receive_frame(decoder.get(), decoded.get());
        if (result == AVERROR(EAGAIN)) return {};
        avCheck(result, "Receive FFmpeg decoded image");
        if (!matchesDecodedSize(*decoded, decoder->codec_id, width, height)
            || (decoded->flags & AV_FRAME_FLAG_CORRUPT) || decoded->decode_error_flags)
            throw KeyFrameRequired("Invalid decoded subframe");
        return decoded;
    }

    std::optional<DecodedVideoFrame> decode(const EncodedVideoFrame& frame)
    {
        if (frame.bytes.empty()) {
            backend.reset();
            decoder.reset();
            hardwareOutput.reset();
            return {};
        }
        if (!frame.pairedChroma()) return submit(frame) ? present(frame) : std::nullopt;
        backend.reset();
        if (!usesVideoPipeline(frame.codec) || frame.ltrRecovery || frame.encoder != VideoEncoder::hardware
            || !validVideoSize(frame.width, frame.height) || frame.bytes.size() > maxDesktopFrameBytes
            || frame.frameRate < minDesktopFrameRate || frame.frameRate > maxDesktopFrameRate)
            throw std::invalid_argument("Invalid paired 4:4:4 decoding parameters");
        const auto start = Clock::now();
        if (!decoder || pairedCodec != frame.codec || frame.streamStart || frameRate != frame.frameRate
            || width != chroma444Dimension(frame.width) || height != chroma444Dimension(frame.height)) {
            if (!frame.keyFrame) return {};
            configureChroma444(frame);
        }
        const auto pair = frame.chromaSubframes();
        if (!pair) throw std::runtime_error("Invalid paired video frame");
        if (frame.keyFrame && ((frame.codec == VideoCodec::hevc && !hasIndependentHevcPicture((*pair)[0]))
            || (frame.codec == VideoCodec::av1 && !hasIndependentAv1Picture((*pair)[0]))))
            throw KeyFrameRequired("Expected an independent main subframe");
        const auto decodeView = [&](std::span<const std::byte> bytes) -> Frame {
            if (bytes.empty()) return {};
            auto view = decodeUnit(bytes);
            if (!view || view->format != AV_PIX_FMT_D3D11)
                throw KeyFrameRequired("Incomplete GPU decoded view");
            return view;
        };
        const auto maps = frame.chromaTileMaps();
        hardwareOutput->preparePair(frame.width, frame.height, !maps.empty());
        auto main = decodeView((*pair)[0]);
        auto aux = decodeView((*pair)[1]);
        DecodedVideoFrame image{frame.width, frame.height};
        image.sourceWidth = frame.sourceWidth ? frame.sourceWidth : frame.width;
        image.sourceHeight = frame.sourceHeight ? frame.sourceHeight : frame.height;
        image.d3d11RgbaTexture = hardwareOutput->combine(std::move(main), std::move(aux), image.width, image.height, maps);
        image.hardwareDecoded = true;
        image.decodeTimeUs = elapsedUs(start);
        return image;
    }
};

VideoDecoder::VideoDecoder(void* d3d11DisplayDevice) : impl(std::make_unique<Impl>(d3d11DisplayDevice)) {}
VideoDecoder::~VideoDecoder() = default;

EncodedVideoFrame native444DecoderSample(VideoCodec codec, bool keyFrame)
{
    // FFmpeg 8.1.4 libaom-av1, gray 640x384/60, yuv444p, realtime, cpu-used=8, lag-in-frames=0.
    constexpr auto av1Key = "12000a0b20000024c4ff7f36be4080322f100085a0041041080000b453c5e4a6"
                            "399306a293989432b872d9ba4e14ed5c33f86846b4a57d62dcf6760b6230d880";
    constexpr auto av1Delta = "1200321c30038080fdf80690001659658a000080009834de7da237a8455fcb10";
    // FFmpeg 8.1.4 libx265, two synthetic gray yuv444p frames at 640x384/60.
    // ultrafast, zerolatency, info=0:repeat-headers=1:pools=none. Annex B IDR then P.
    const auto data = QByteArray::fromHex(codec == VideoCodec::av1 ? (keyFrame ? av1Key : av1Delta) : keyFrame
        ? "0000000140010C01FFFF0408000003009E0800000300005ABA024000000001420101040800000300"
          "9E0800000300005A9000A040302CB7494985E02D010000030001000003003C08000000014401C070"
          "306011200000012801ADE0D117CE7322EEBAEDA718A0000003000003000003000003000003000003"
          "000003000003000003000003000003000003000003000003000003000003000003000003027E"
        : "000000010201D0097882709E8000000300000978");
    const auto bytes = std::as_bytes(std::span(data.constData(), data.size()));
    EncodedVideoFrame frame{640, 384, {bytes.begin(), bytes.end()}, keyFrame, VideoEncoder::hardware,
                            keyFrame, codec, 0, false, 60};
    frame.chroma444 = frame.native444 = true;
    return frame;
}

HardwareDecoderCapabilities availableHardwareVideoDecoders()
{
    ComPtr<ID3D11Device> device;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
            D3D11_SDK_VERSION, &device, nullptr, nullptr))) return {};
    return availableHardwareVideoDecoders(device.Get());
}

HardwareDecoderCapabilities availableHardwareVideoDecoders(void* d3d11DisplayDevice)
{
    HardwareDecoderCapabilities caps;
    ComPtr<ID3D11Device> device = static_cast<ID3D11Device*>(d3d11DisplayDevice);
    if (!device) return caps;

    // A registered FFmpeg decoder can still fall back to the CPU on this adapter.
    constexpr int width = 640, height = 384;
    const std::vector<std::uint32_t> sample(width * height, 0xff404040);
    for (const auto codec : videoCodecs) {
        try {
            SoftwareVideoEncoder encoder(width, height, {.codec = codec, .preference = EncoderPreference::software});
            const auto frame = encoder.encode(sample);
            if (!frame || !frame->keyFrame) continue;
            VideoDecoder decoder(device.Get());
            const auto image = decoder.decode(*frame);
            if (image && image->hardwareDecoded && image->d3d11RgbaTexture)
                caps.codecs |= codecBit(codec);
            const auto aux = encoder.encode(sample);
            if (!aux) continue;
            EncodedVideoFrame pair{width, height, packChromaSubframes(frame->bytesWithoutFiller(), aux->bytesWithoutFiller()),
                                   true, VideoEncoder::hardware, true, codec};
            pair.chroma444 = true;
            const auto combined = decoder.decode(pair);
            if (combined && combined->hardwareDecoded && combined->d3d11RgbaTexture)
                caps.paired444Codecs |= codecBit(codec);
        } catch (const std::runtime_error& error) {
            qInfo("Hardware decoder %u unavailable: %s", unsigned(codec), error.what());
        }
    }
    for (const auto codec : {VideoCodec::hevc, VideoCodec::av1}) {
        try {
            const auto vendor = adapterVendor(*device.Get());
            if (vendor != 0x8086 && !(vendor == 0x10de && codec == VideoCodec::hevc)) continue;
            VideoDecoder decoder(device.Get());
            const auto presents = [&](bool keyFrame) {
                const auto image = decoder.decode(native444DecoderSample(codec, keyFrame));
                return image && image->hardwareDecoded && image->d3d11RgbaTexture && !image->pixels;
            };
            if (presents(true) && presents(false)) caps.native444Codecs |= codecBit(codec);
        } catch (const std::runtime_error& error) {
            qInfo("Native 4:4:4 decoder %u unavailable: %s", unsigned(codec), error.what());
        }
    }
    return caps;
}
std::optional<DecodedVideoFrame> VideoDecoder::decode(const EncodedVideoFrame& frame) { return impl->decode(frame); }
bool VideoDecoder::decodePacket(const EncodedVideoFrame& frame) { return impl->submit(frame); }
std::optional<DecodedVideoFrame> VideoDecoder::presentLatest(const EncodedVideoFrame& frame) { return impl->present(frame); }
}
