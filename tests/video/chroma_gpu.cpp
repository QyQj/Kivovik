module;
#include <d3d11_4.h>
#include <wrl/client.h>

module kivovik.video;

import std;
import :d3d11_encoder;
import :dirty_roi;
import :ffmpeg_encoder;
import :frame_payload;
import :gpu_chroma444;

namespace {
using Microsoft::WRL::ComPtr;

static_assert([] {
    using namespace kivovik;
    for (const auto codec : videoCodecs) {
        const VideoSettings automatic{.codec = codec};
        const VideoSettings software{.codec = codec, .preference = EncoderPreference::software};
        const VideoSettings full{.codec = codec, .preference = EncoderPreference::hardware, .chroma444 = true};
        for (const auto vendor : {0x1002, 0x10de, 0x8086}) {
            const auto path = hardwarePath(vendor);
            if (!useCapturePipeline(automatic, path) || !useCapturePipeline(software, path)
                || !useCapturePipeline(full, path)) return false;
        }
        if (useCapturePipeline(automatic, hardwarePath(0xffff)) || useCapturePipeline(full, hardwarePath(0xffff)))
            return false;
    }
    const VideoSettings native{.codec = VideoCodec::hevc, .preference = EncoderPreference::hardware,
        .chroma444 = true, .native444 = true};
    return !useCapturePipeline(native, hardwarePath(0x1002)) && useCapturePipeline(native, hardwarePath(0x10de))
        && useCapturePipeline(native, hardwarePath(0x8086));
}(), "Use the shared pipeline for registered GPUs and restrict native HEVC 4:4:4 to NVIDIA and Intel");

void requireGpu(bool success, std::string_view message)
{
    if (!success) throw std::runtime_error(std::string(message));
}
}

extern "C" void checkHevcRoi()
{
    using namespace kivovik;
    using namespace std::chrono_literals;
    constexpr DisplayResolution size{1366, 768};
    CapturePipeline pipeline({.encoder = {.frameRate = 90, .bitrateBps = 30'000'000,
        .codec = VideoCodec::hevc, .preference = EncoderPreference::hardware}, .enableRoi = true});
    std::vector<std::uint32_t> pixels(size.width * size.height, 0xff202020u);
    VideoDecoder decoder;
    const auto submit = [&](int index, bool expectRoi) {
        pipeline.submitBgra(size, pixels);
        auto frame = pipeline.waitFrame(2s);
        requireGpu(frame && frame->result.isHardware && frame->timing.roiBuilt == expectRoi
            && frame->result.roiAttached == expectRoi && !frame->result.appliedMinQp,
            "Only attach HEVC ROI to small changes without applying AVC min QP");
        const auto bytes = frame->payload();
        EncodedVideoFrame packet{size.width, size.height, {bytes.begin(), bytes.end()},
            frame->result.isKeyFrame, VideoEncoder::hardware, index == 1, VideoCodec::hevc};
        packet.frameRate = 90;
        packet.timing.number = index;
        requireGpu(decoder.decode(packet).has_value(), "Decode HEVC after native AMF ROI submission");
    };
    submit(1, false);
    for (int i = 2; i <= 6; ++i) {
        pixels.back() ^= 0x00ffffffu;
        submit(i, true);
    }
    std::ranges::fill(pixels, 0xff888888u);
    submit(7, false);
    std::cout << "AMF HEVC ROI: five local changes, partial right edge, map reuse and full motion passed.\n";
}

extern "C" void checkAmfRoi()
{
    using namespace kivovik;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    requireGpu(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)),
        "Create AMF ROI test device");
    ComPtr<ID3D11Multithread> multithread;
    requireGpu(SUCCEEDED(context.As(&multithread)), "Get D3D11 multithread protection");
    multithread->SetMultithreadProtected(TRUE);
    const VideoSettings settings{.bitrate = 1'000'000, .preference = EncoderPreference::hardware, .roiEnabled = true};

    const auto measure = [&](bool prioritizeStill, bool lowBitrateLarge = false, int sampleMinQp = 0) {
        const int w = lowBitrateLarge ? 2560 : 640;
        const int h = lowBitrateLarge ? 1440 : 360;
        const VideoRectangle motion{w / 2, 0, w / 2, h};
        const VideoRectangle full{0, 0, w, h};
        const std::span changes(prioritizeStill ? &motion : &full, 1);

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_NV12;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        ID3D11Texture2D* texture = nullptr;
        requireGpu(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)), "Allocate AMF input texture");
        EncoderSurfaces surfaces{EncoderSurface(texture, [](ID3D11Texture2D* value) { value->Release(); })};

        desc.BindFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ComPtr<ID3D11Texture2D> upload;
        requireGpu(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &upload)), "Allocate NV12 upload texture");

        auto active = settings;
        if (lowBitrateLarge) {
            active.bitrate = 2'000'000;
            active.frameRate = 30;
        }
        HardwareVideoEncoder encoder(*device.Get(), w, h, active);
        VideoDecoder decoder, decoderAfterLoss;
        const auto stillPixel = [](int x, int y) { return (x % 9 < 2 || y % 13 < 2) && ((x / 9 + y / 13) % 3) ? 32 : 224; };
        const int count = lowBitrateLarge ? 45 : 30;
        double error = 0;
        std::size_t maxBytes = 0, maxPredictedBytes = 0, sampleBytes = 0;
        for (int index = 0; index < count; ++index) {
            D3D11_MAPPED_SUBRESOURCE data{};
            requireGpu(SUCCEEDED(context->Map(upload.Get(), 0, D3D11_MAP_WRITE, 0, &data)), "Write both NV12 planes");
            auto* row = static_cast<std::uint8_t*>(data.pData);
            for (int y = 0; y < h; ++y, row += data.RowPitch) {
                for (int x = 0; x < w / 2; ++x) {
                    row[x] = stillPixel(x, y);
                    const int shiftedX = (x + index * 7) % (w / 2);
                    row[w / 2 + x] = lowBitrateLarge && index >= 30
                        ? stillPixel(shiftedX, y + index * 5)
                        : 32 + ((shiftedX / 24 + y / 24) % 6) * 35;
                }
            }
            for (int y = 0; y < h / 2; ++y, row += data.RowPitch) std::fill_n(row, w, 128);
            context->Unmap(upload.Get(), 0);
            context->CopyResource(surfaces[0].get(), upload.Get());
            context->Flush();

            const bool refresh = lowBitrateLarge && (index == 24 || index == 36);
            std::optional<std::span<const VideoRectangle>> roi = changes;
            if (lowBitrateLarge && (index < 10 || index >= 30)) roi.reset();
            if (lowBitrateLarge && (index == 12 || index == 32)) {
                requireGpu(encoder.tryUpdateBitrate(index == 12 ? 1'500'000 : active.bitrate),
                           "Apply a new native AMF CBR target without rebuilding");
                std::cout << "Updated native AMD target bitrate at frame " << index << std::endl;
            }
            const bool constrained = lowBitrateLarge && index >= 12 && index < 24;
            const int expectedFps = constrained && index >= 16 ? 20 : active.frameRate;
            const bool sampling = lowBitrateLarge && index >= 3 && index < 10;
            const int expectedMinQp = constrained ? 46 : sampling ? sampleMinQp : 0;
            const auto frame = encoder.encode(surfaces, roi, refresh, {active.bitrate, expectedFps, expectedMinQp});
            requireGpu(frame && frame->keyFrame == (index == 0 || refresh), "AMF selects IDR at startup and on demand");
            if (lowBitrateLarge) {
                requireGpu(frame->amfH264 && frame->frameRate == active.frameRate
                    && frame->amfH264->targetBitrate == (index >= 12 && index < 32 ? 1'500'000 : active.bitrate)
                    && frame->amfH264->outputBytes == frame->bytes.size()
                    && frame->amfH264->frameBudgetRate == expectedFps
                    && frame->amfH264->minQp == (index == 0 ? 48 : expectedMinQp),
                    "Update AMF MinQP and frame rate in place while retaining the negotiated cadence");
                if (index == 0 || index == 11 || index == 12 || index == 16 || index == 18 || index == 24) {
                    const auto& stats = *frame->amfH264;
                    std::cout << "Native AMF frame " << index << ": " << stats.frameBudgetRate << " budget fps, MinQP "
                              << stats.minQp << ", average QP " << stats.averageQp.value_or(-1)
                              << ", " << frame->bytesWithoutFiller().size() << " bytes" << std::endl;
                }
            }
            if (lowBitrateLarge && index != 23 && index != 35)
                requireGpu(decoderAfterLoss.decode(*frame).has_value(), "Decode the in-place IDR after losing a reference");
            if (refresh)
                requireGpu(VideoDecoder{}.decode(*frame).has_value(), "Decode the AMF refresh without earlier parameter sets");
            const auto bytes = frame->bytesWithoutFiller().size();
            if (sampling) sampleBytes += bytes;
            if (refresh) std::cout << "In-place AMF IDR at 2 Mbps: " << bytes << " bytes" << std::endl;
            else maxBytes = std::max(maxBytes, bytes);
            if (!frame->keyFrame) maxPredictedBytes = std::max(maxPredictedBytes, bytes);
            const auto image = decoder.decode(*frame);
            requireGpu(image && image->pixels, "Decode each AMF ROI frame");
            const auto pixel = image->pixels[40 * w + 40];
            requireGpu(std::abs(int(pixel & 255) - int((pixel >> 16) & 255)) < 20, "Preserve neutral chroma in the AMF stream");
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w / 2; ++x) {
                    const int expected = ((stillPixel(x, y) - 16) * 255 + 109) / 219;
                    const double diff = int(image->pixels[y * w + x] & 255) - expected;
                    error += diff * diff;
                }
            }
        }
        if (lowBitrateLarge) {
            std::cout << "Native AMF largest frame and P frame at 2 Mbps: "
                      << maxBytes << " / " << maxPredictedBytes << std::endl;
            requireGpu(maxBytes <= 110'000, "Reduce low-bitrate IDR bursts in the native encoder");
        }
        return std::pair{error / (count * w * h / 2), sampleBytes};
    };
    const double stillFirst = measure(true).first;
    const double equalWeight = measure(false).first;
    std::cout << "AMF CBR static MSE with weight 10/0: " << stillFirst << " / " << equalWeight << std::endl;
    requireGpu(stillFirst < equalWeight, "AMF importance 10 preserves more static detail than importance 0");
    const auto unrestrictedBytes = measure(true, true).second;
    const auto constrainedBytes = measure(true, true, 46).second;
    std::cout << "Native AMF P-frame bytes at fixed 2 Mbps with MinQP 0 / 46: "
              << unrestrictedBytes << " / " << constrainedBytes << std::endl;
}

extern "C" void checkChromaGpu(kivovik::VideoCodec codec)
{
    using namespace kivovik;
    constexpr int width = 514, height = 290;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    requireGpu(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
        &device, nullptr, &context)), "Create the GPU for the paired 4:4:4 image comparison");
    ComPtr<ID3D11Multithread> lock;
    requireGpu(SUCCEEDED(context.As(&lock)), "Read the paired 4:4:4 test device context lock");
    lock->SetMultithreadProtected(TRUE);

    std::vector<std::uint32_t> pixels(width * height);
    constexpr std::array colors{0xfff01040u, 0xff2020e0u, 0xff30a030u, 0xffe09010u};
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            pixels[y * width + x] = x < 32 ? (x < 16 ? 0xff404040u : 0xffffffffu) : colors[(y % 2) * 2 + x % 2];

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data{pixels.data(), width * 4, 0};
    ComPtr<ID3D11Texture2D> desktop;
    requireGpu(SUCCEEDED(device->CreateTexture2D(&desc, &data, &desktop)), "Create the generated BGRA test image");

    desc.Width = chroma444Dimension(width);
    desc.Height = chroma444Dimension(height);
    desc.Format = DXGI_FORMAT_NV12;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    EncoderSurfaces surfaces;
    for (auto& surface : surfaces) {
        ComPtr<ID3D11Texture2D> texture;
        requireGpu(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)), "Create the generated NV12 output surface");
        surface = EncoderSurface(texture.Detach(), [](ID3D11Texture2D* texture) { texture->Release(); });
    }

    Chroma444Packer packer(*device.Get());
    Chroma444Compositor compositor(*device.Get(), false);
    packer.pack(*desktop.Get(), surfaces);
    const auto combined = compositor.combine(*surfaces[0], 0, *surfaces[1], 0, width, height);
    std::vector<std::uint32_t> reference;
    const auto compare = [&](const std::shared_ptr<void>& image, bool exact = false) {
        auto* rgba = static_cast<ID3D11Texture2D*>(image.get());
        rgba->GetDesc(&desc);
        requireGpu(desc.Width == width && desc.Height == height, "Crop the combined texture to the visible test dimensions");
        desc.BindFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        requireGpu(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)), "Create the test-only readback texture");
        context->CopyResource(staging.Get(), rgba);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        requireGpu(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "Read the combined test image");
        int maximumError = 0;
        std::uint64_t totalError = 0;
        bool identical = true;
        for (int y = 0; y < height; ++y) {
            const auto* row = static_cast<const unsigned char*>(mapped.pData) + y * mapped.RowPitch;
            if (image == combined) {
                const auto* start = reinterpret_cast<const std::uint32_t*>(row);
                reference.insert(reference.end(), start, start + width);
            } else if (exact && std::memcmp(reference.data() + y * width, row, width * 4)) {
                identical = false;
            }
            for (int x = 0; x < width; ++x) {
                const auto color = pixels[y * width + x];
                for (int channel = 0; channel < 3; ++channel) {
                    const int expected = (color >> (16 - channel * 8)) & 255;
                    const int error = std::abs(int(row[x * 4 + channel]) - expected);
                    maximumError = std::max(maximumError, error);
                    totalError += error;
                }
            }
        }
        context->Unmap(staging.Get(), 0);
        requireGpu(identical, "Match every RGBA pixel from the legacy and regional shaders");
        return std::pair{maximumError, double(totalError) / (width * height * 3)};
    };
    if (codec == VideoCodec::hevc || codec == VideoCodec::av1) {
        GpuChroma444 gpu(*device.Get());
        // Use padded surfaces and alternating chroma even on machines with neither CUDA nor QSV.
        D3D11_TEXTURE2D_DESC ayuvDesc = desc;
        UINT support = 0;
        const bool hasAyuv = SUCCEEDED(device->CheckFormatSupport(DXGI_FORMAT_AYUV, &support))
            && (support & D3D11_FORMAT_SUPPORT_TEXTURE2D) && (support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW);
        // AYUV exposes the very same R8G8B8A8 V/U/Y/A shader view. Test it even on non-QSV adapters.
        ayuvDesc.Format = hasAyuv ? DXGI_FORMAT_AYUV : DXGI_FORMAT_R8G8B8A8_UNORM;
        ayuvDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | (hasAyuv ? D3D11_BIND_RENDER_TARGET : D3D11_BIND_SHADER_RESOURCE);
        ComPtr<ID3D11Texture2D> ayuv;
        requireGpu(SUCCEEDED(device->CreateTexture2D(&ayuvDesc, nullptr, &ayuv)), "Allocate AYUV test texture");
        gpu.packAyuv(*desktop.Get(), *ayuv.Get());
        const auto packed = hasAyuv ? gpu.presentAyuv(*ayuv.Get(), 0, width, height)
                                    : gpu.presentVuyx(*ayuv.Get(), width, height);
        requireGpu(packed && compare(packed).first <= 3, "Preserve every BGRA column through GPU AYUV");

        constexpr UINT pitch = (width + 255) & ~255;
        constexpr UINT plane = pitch * height;
        std::vector<std::uint8_t> yuv(3 * plane);
        for (UINT y = 0; y < height; ++y) {
            for (UINT x = 0; x < width; ++x) {
                const auto rgb = pixels[y * width + x];
                const double r = ((rgb >> 16) & 255) / 255., g = ((rgb >> 8) & 255) / 255., b = (rgb & 255) / 255.;
                const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                const auto i = y * pitch + x;
                yuv[i] = static_cast<std::uint8_t>(std::lround(16 + 219 * luma));
                yuv[plane + i] = static_cast<std::uint8_t>(std::lround(128 + 224 * (b - luma) / 1.8556));
                yuv[2 * plane + i] = static_cast<std::uint8_t>(std::lround(128 + 224 * (r - luma) / 1.5748));
            }
        }
        D3D11_BUFFER_DESC bufferDesc{};
        bufferDesc.ByteWidth = 3 * plane;
        bufferDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA planes{yuv.data()};
        ComPtr<ID3D11Buffer> buffer;
        requireGpu(SUCCEEDED(device->CreateBuffer(&bufferDesc, &planes, &buffer)), "Allocate pitched YUV444P test buffer");
        const auto planar = gpu.presentPlanes(*buffer.Get(), width, height);
        requireGpu(planar && planar != packed && compare(planar).first <= 3, "Display pitched YUV444P on the GPU");

        VideoSettings reference{.codec = codec, .preference = EncoderPreference::hardware,
                                .chroma444 = true, .native444 = true};
        const auto full = SoftwareVideoEncoder(width, height, reference).encode(pixels);
        const auto sub = SoftwareVideoEncoder(width, height, {.codec = codec}).encode(pixels);
        requireGpu(full && sub && hasFullChroma(codec, full->bytesWithoutFiller()) && !hasFullChroma(codec, sub->bytesWithoutFiller()),
                   "Identify native 4:4:4 from the bitstream without decoding to CPU pixels");
        if (codec == VideoCodec::av1) {
            const auto high = native444DecoderSample(codec, true);
            requireGpu(hasIndependentAv1Picture(high.bytes, true) && !hasIndependentAv1Picture(high.bytes)
                       && hasIndependentAv1Picture(sub->bytes) && !hasIndependentAv1Picture(sub->bytes, true)
                       && !hasIndependentAv1Picture(native444DecoderSample(codec, false).bytes, true),
                       "Keep AV1 High refreshes separate from Main and predicted pictures");
        }
        if (availableHardwareVideoDecoders(device.Get()).native444Codecs & codecBit(codec)) {
            auto sample = *full;
            sample.encoder = VideoEncoder::hardware;
            const auto image = VideoDecoder(device.Get()).decode(sample);
            requireGpu(image && image->hardwareDecoded && !image->pixels && image->d3d11RgbaTexture
                       && compare(image->d3d11RgbaTexture).second < 18,
                       "Decode native 4:4:4 into a full-color D3D11 texture on the display adapter");
            std::cout << "Native GPU decoder color check passed.\n";
        }
        std::cout << "Native 4:4:4 GPU " << (hasAyuv ? "AYUV" : "V/U/Y/A shader layout (AYUV unavailable)")
                  << ", pitched YUV444P and bitstream format checks passed.\n";
    }
    // A map-free refresh still has to seed history on the regional path.
    Chroma444Compositor regional(*device.Get(), true);
    const auto refresh = regional.combine(*surfaces[0], 0, *surfaces[1], 0, width, height);
    constexpr auto words = ((width + 15) / 16 * ((height + 15) / 16) + 31) / 32;
    std::array<std::uint32_t, 2 * words> maps{};
    maps[0] = 1;
    const auto update = std::as_bytes(std::span(maps));
    for (const auto bytes : {update.size() - 1, update.size() - sizeof(std::uint32_t)}) {
        bool rejected = false;
        try {
            regional.combine(*surfaces[0], 0, *surfaces[1], 0, width, height, update.first(bytes), true, false);
        } catch (const KeyFrameRequired&) {
            rejected = true;
        }
        requireGpu(rejected, "Reject truncated maps before touching the history buffer");
    }
    bool failedResize = false;
    try {
        regional.combine(*surfaces[0], 1, *surfaces[1], 0, width + 2, height);
    } catch (const std::runtime_error&) {
        failedResize = true;
    }
    requireGpu(failedResize, "An invalid decoder slice fails after allocating new history");
    const auto partial = regional.combine(*surfaces[0], 0, *surfaces[1], 0, width, height, update, true, false);
    const auto [maximumError, meanError] = compare(combined);
    compare(refresh, true);
    compare(partial, true);
    const auto rejectsPartial = [&](Chroma444Compositor& target, int visibleWidth) {
        try {
            target.combine(*surfaces[0], 0, *surfaces[1], 0, visibleWidth, height, update, true, false);
        } catch (const KeyFrameRequired&) {
            return true;
        }
        return false;
    };
    requireGpu(rejectsPartial(compositor, width) && rejectsPartial(regional, width + 2),
        "Never reuse history from a legacy pair or a different visible size");
    const auto resized = regional.combine(*surfaces[0], 0, *surfaces[1], 0, width + 2, height);
    requireGpu(resized && rejectsPartial(regional, width), "A resized full pair replaces the previous history");
    regional.combine(*surfaces[0], 0, *surfaces[1], 0, width, height);
    const auto resumed = regional.combine(*surfaces[0], 0, *surfaces[1], 0, width, height, update, true, false);
    compare(resumed, true);
    std::cout << "Legacy and regional 4:4:4 composition, resize and resync passed.\n";
    requireGpu(maximumError <= 6, std::format("Compare all paired 4:4:4 test pixels with the RGB source (maximum error {})", maximumError));

    // Composition and software references above also apply to decode-only adapters.
    std::string capabilityError;
    const auto caps = DesktopVideo{}.capabilities(capabilityError);
    if (!caps.canUseWgc && !caps.canUseDxgi) throw std::runtime_error(capabilityError);
    if (!(caps.paired444Codecs & codecBit(codec))) {
        std::cout << "No paired encoder on the display adapter for this codec.\n";
        return;
    }
    VideoSettings settings;
    settings.preference = EncoderPreference::hardware;
    settings.chroma444 = true;
    settings.codec = codec;
    settings.bitrate = 20'000'000;
    const bool amd = adapterVendor(*device.Get()) == 0x1002;
    if (amd) settings.frameRate = 90;
    HardwareVideoEncoder encoder(*device.Get(), width, height, settings);
    requireGpu(!encoder.encode({surfaces[0], {}}), "Reject a missing auxiliary texture before submitting the main picture");
    auto frame = encoder.encode(surfaces);
    requireGpu(frame && frame->chroma444 && frame->keyFrame && frame->codec == codec, "Encode the generated paired 4:4:4 image as a complete keyframe");
    requireGpu(frame->width == width && frame->height == height && frame->frameRate == settings.frameRate
        && frame->chromaSubframes(), "Preserve the unpadded desktop dimensions and frame rate for each complete pair");
    if (amd && codec == VideoCodec::h264) {
        const auto pair = *frame->chromaSubframes();
        requireGpu(frame->amfH264 && frame->amfH264->frameBudgetRate == 2 * settings.frameRate
            && frame->amfH264->targetBitrate == settings.bitrate
            && frame->amfH264->outputBytes >= pair[0].size() + pair[1].size(),
            "Encode and account for both paired 4:4:4 pictures using one native AMF bitrate");
    }
    VideoDecoder decoder(device.Get());
    const auto decoded = decoder.decode(*frame);
    requireGpu(decoded && decoded->hardwareDecoded && decoded->d3d11RgbaTexture, "Decode both generated video access units on the GPU");
    const auto [lossyMaximum, lossyMean] = compare(decoded->d3d11RgbaTexture);
    requireGpu(lossyMean < 18, std::format("Preserve paired 4:4:4 colors through hardware encoding (mean RGB error {:.2f})", lossyMean));
    for (int i = 0; i <= 10 * settings.frameRate; ++i) {
        const auto next = encoder.encode(surfaces);
        requireGpu(next && !next->keyFrame && next->chromaSubframes(), "Keep a continuous hardware stream free of periodic keyframes");
    }
    if (hardwarePath(adapterVendor(*device.Get())) != HardwarePath::compatibility) {
        constexpr unsigned bitrate = 12'000'000;
        requireGpu(encoder.tryUpdateBitrate(bitrate), "Change the paired 4:4:4 bitrate in place");
        const auto next = encoder.encode(surfaces, {}, false, {.frameRate = 60});
        requireGpu(next && !next->keyFrame && next->frameRate == settings.frameRate && next->chromaSubframes()
            && (!amd || codec != VideoCodec::h264 || (next->amfH264 && next->amfH264->targetBitrate == bitrate
                && next->amfH264->frameBudgetRate == 120)),
            "Budget both hardware pictures at the capture rate without restarting the stream");
        requireGpu(encoder.supportsIndependentRefresh(), "Allow an in-place paired 4:4:4 refresh");
        const auto refresh = encoder.encode(surfaces, {}, true);
        requireGpu(refresh && refresh->keyFrame && refresh->chromaSubframes()
            && (!amd || codec != VideoCodec::h264 || (refresh->amfH264 && refresh->amfH264->frameBudgetRate == 2 * settings.frameRate)),
            "Start a complete paired 4:4:4 pair with an independent main picture");
        const auto recovered = VideoDecoder(device.Get()).decode(*refresh);
        requireGpu(recovered && recovered->hardwareDecoded && recovered->d3d11RgbaTexture
            && compare(recovered->d3d11RgbaTexture).second < 18,
            "Reconstruct both paired 4:4:4 pictures after losing prior references");
        std::cout << "Native hardware paired 4:4:4: " << settings.frameRate << " FPS, mean RGB error " << lossyMean
                  << ", live bitrate change and independent refresh passed.\n";
    }
}

extern "C" void checkNv12ChromaGpu()
{
    using namespace kivovik;
    constexpr int width = 514, height = 290;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    requireGpu(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
        &device, nullptr, &context)), "Create the GPU for the NV12 preprocessing comparison");
    ComPtr<ID3D11Multithread> lock;
    requireGpu(SUCCEEDED(context.As(&lock)), "Read the NV12 test context lock");
    lock->SetMultithreadProtected(TRUE);

    Nv12Preprocessor preprocessor(*device.Get(), width, height, 30);
    Nv12SurfaceViews filteredViews;
    auto filtered = preprocessor.createSurface(filteredViews);
    if (!filteredViews.chroma) {
        std::cout << "The device does not expose a writable NV12 chroma plane for preprocessing.\n";
        return;
    }

    constexpr std::uint32_t warm = 0xffd46780, cool = 0xff2c9980;
    std::vector<std::uint32_t> pixels(width * height, warm);
    for (int y = 0; y < height; ++y)
        for (int x = 1; x < 256; x += 2)
            pixels[y * width + x] = cool;

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data{pixels.data(), width * 4, 0};
    ComPtr<ID3D11Texture2D> desktop;
    requireGpu(SUCCEEDED(device->CreateTexture2D(&desc, &data, &desktop)), "Create the alternating BGRA test image");

    Nv12SurfaceViews unfilteredViews;
    auto unfiltered = preprocessor.createSurface(unfilteredViews);
    unfilteredViews.chroma.reset();
    requireGpu(!preprocessor.prepare(*desktop.Get(), unfilteredViews), "Process the same image without a UV view");
    requireGpu(preprocessor.prepare(*desktop.Get(), filteredViews), "Run the UV preprocessing pass");

    desc.Format = DXGI_FORMAT_NV12;
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    const auto read = [&](const EncoderSurface& texture) {
        ComPtr<ID3D11Texture2D> staging;
        requireGpu(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)), "Allocate NV12 pixel readback");
        context->CopyResource(staging.Get(), texture.get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        requireGpu(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "Read NV12 preprocessing output");
        std::vector<unsigned char> bytes(width * height * 3 / 2);
        const auto* from = static_cast<const unsigned char*>(mapped.pData);
        for (int row = 0; row < height * 3 / 2; ++row)
            std::copy_n(from + std::size_t(row) * mapped.RowPitch, width, bytes.data() + row * width);
        context->Unmap(staging.Get(), 0);
        return bytes;
    };
    const auto before = read(unfiltered);
    const auto after = read(filtered);
    requireGpu(std::ranges::equal(std::span(before).first(width * height), std::span(after).first(width * height)),
               "Keep every NV12 luma sample identical to the video processor output");

    for (int y = 0; y < height / 2; ++y) {
        const auto* uv = after.data() + (height + y) * width;
        for (int x = 2; x < 254; x += 2)
            requireGpu(uv[x] == 128 && uv[x + 1] == 128, "Neutralize alternating one-pixel chroma stripes");
        const auto* original = before.data() + (height + y) * width;
        requireGpu(std::abs(int(uv[width - 1]) - original[width - 1]) <= 1,
                   "Keep solid chroma through the right and bottom dispatch boundaries");
    }
    std::cout << "NV12 chroma preprocessing pixel checks passed.\n";
}

extern "C" void checkDesktopChangesGpu()
{
    using namespace kivovik;
    constexpr int width = 130, height = 98;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    requireGpu(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &device, nullptr, &context)), "Create the GPU for ROI change detection");

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    std::vector<std::uint32_t> pixels(width * height, 0xff404040);
    const D3D11_SUBRESOURCE_DATA data{pixels.data(), width * 4, 0};
    ComPtr<ID3D11Texture2D> desktop;
    requireGpu(SUCCEEDED(device->CreateTexture2D(&desc, &data, &desktop)), "Create the full-size ROI image");
    DirtyRoi changes(*device.Get(), width, height);
    const auto compare = [&] {
        changes.submit(*desktop.Get());
        changes.finish();
    };
    compare();
    requireGpu(changes.stats.dirtyBlocks == 63 && changes.rectangles.size() == 6,
               "Detect all blocks of the first desktop frame, including the partial edges");
    compare();
    requireGpu(changes.rectangles.empty(), "Skip an unchanged desktop");

    const auto pixel = [&](UINT x, UINT y, std::uint32_t color) {
        const D3D11_BOX area{x, y, 0, x + 1, y + 1, 1};
        context->UpdateSubresource(desktop.Get(), 0, &area, &color, sizeof(color), 0);
    };
    pixel(1, 1, 0xff404041);
    pixel(62, 62, 0xff404041);
    pixel(129, 97, 0xff404041);
    pixel(82, 1, 0x00404040);
    compare();
    const VideoRectangle edge{128, 96, 2, 2};
    requireGpu(changes.rectangles == std::vector{VideoRectangle{0, 0, 64, 64}, edge}
               && changes.stats.dirtyBlocks == 3 && changes.stats.addedBlocks == 14,
               "Match the 64x64 tile ROI coverage and ignore alpha changes");

    for (int y = 0; y < 64; y += 16) {
        for (int x = 0; x < 64; x += 16) {
            pixel(x + 15, y + 15, 0xff414040);
            compare();
            requireGpu(changes.rectangles == std::vector{VideoRectangle{x, y, 16, 16}},
                       "Read each macroblock bit from its last pixel in a 64x64 GPU tile");
        }
    }
}
