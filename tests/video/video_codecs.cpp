module;
#include <d3d11.h>
#include <wrl/client.h>
#include <QCoreApplication>

module kivovik.tests;

import std;
import kivovik.session;

namespace kivovik::tests {
using namespace std::chrono_literals;

static void checkNativeChromaReference(VideoCodec codec)
{
    auto sampleReader = makeSoftwareDecoder(codec);
    for (const bool key : {true, false}) {
        const auto sample = native444DecoderSample(codec, key);
        require(sampleReader->decodePacket(sample.bytes, {.encodedWidth = sample.width, .encodedHeight = sample.height,
                    .isKeyFrame = key, .codec = codec, .native444 = true})
                && sampleReader->presentLatest(sample.width, sample.height).pixels,
                "Decode both prebuilt native access units without creating an encoder");
    }
    constexpr int w = 256, h = 144;
    std::vector<std::uint32_t> stripes(w * h);
    for (int i = 0; i < w * h; ++i) stripes[i] = i % 2 ? 0xffdc1840u : 0xff2040dcu;
    SoftwareVideoEncoder native(w, h, {.codec = codec, .preference = EncoderPreference::hardware,
                                       .chroma444 = true, .native444 = true});
    auto reader = makeSoftwareDecoder(codec);
    FrameMeta meta{.encodedWidth = w, .encodedHeight = h, .isKeyFrame = true, .codec = codec, .native444 = true};
    for (int i = 0; i < 3; ++i) {
        const auto unit = native.encode(stripes, i == 2);
        require(unit && unit->codec == codec && unit->chroma444 && !unit->chromaSubframes()
                && unit->keyFrame == (i != 1), "Encode one full-color picture including an independent refresh");
        if (i == 2) reader = makeSoftwareDecoder(codec);
        meta.isKeyFrame = unit->keyFrame;
        require(reader->decodePacket(unit->bytes, meta), "Decode native 4:4:4 with the reference decoder");
        const auto image = reader->presentLatest(w, h);
        require(image.pixels && image.width == w && image.height == h, "Decode a native 4:4:4 picture");
        const auto pixel = &image.pixels[w * (h / 2) + w / 2];
        require((pixel[0] & 255) > 160 && ((pixel[1] >> 16) & 255) > 160,
                "Preserve alternating red and blue columns without chroma subsampling");
        if (i == 2) {
            auto sent = *unit;
            sent.encoder = VideoEncoder::hardware;
            bool rejected = false;
            try { VideoDecoder{}.decode(sent); } catch (const std::runtime_error&) { rejected = true; }
            require(rejected, "Do not substitute a CPU decoder for native 4:4:4");
        }
    }
    auto wrong = SoftwareVideoEncoder(w, h, {.codec = codec}).encode(stripes);
    require(wrong.has_value(), "Generate a subsampled reference");
    require(!reader->decodePacket(wrong->bytes, meta), "Never report 4:2:0 output as native 4:4:4");
}

void checkNeutralText(bool softwareOnly)
{
    constexpr int width = 514, height = 290;
    constexpr std::array<std::string_view, 8> glyph{
        "0010000", "0100000", "1111111", "1000001", "1111111", "1000001", "1000001", "1111111"};
    std::vector<std::uint32_t> pixels(width * height, 0xff202020u);
    for (const auto [left, top] : {std::pair{0, 0}, std::pair{217, 143}, std::pair{width - 7, height - 8}}) {
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 7; ++x)
                if (glyph[y][x] == '1') pixels[(top + y) * width + left + x] = 0xffffffffu;
    }
    SoftwareVideoEncoder encoder(width, height);
    const auto packet = encoder.encode(pixels);
    require(packet.has_value(), "Encode the white text frame");
    const auto lost = encoder.encode(pixels);
    require(lost && !lost->keyFrame, "Encode a predictive picture to drop before recovery");
    const auto recovery = encoder.encode(pixels, true);
    const auto prediction = encoder.encode(pixels);
    require(recovery && recovery->keyFrame && !recovery->streamStart && prediction && !prediction->keyFrame,
            "Recover libx264 with one in-place IDR and continue with predictive pictures");
    VideoDecoder afterLoss;
    require(afterLoss.decode(*packet) && afterLoss.decode(*recovery) && afterLoss.decode(*prediction),
            "Decode libx264 after losing a predictive picture");
    require(VideoDecoder{}.decode(*recovery).has_value(), "Decode the libx264 IDR without earlier parameter sets");
    for (auto codec : videoCodecs) {
        VideoSettings settings;
        settings.codec = codec;
        settings.frameRate = minDesktopFrameRate;
        constexpr int side = 128;
        SoftwareVideoEncoder continuous(side, side, settings);
        std::vector<std::uint32_t> scene(side * side);
        for (int i = 0; i <= 10 * settings.frameRate + 2; ++i) {
            std::ranges::fill(scene, (i / 20) % 2 ? 0xffffffffu : 0xff000000u);
            auto unit = continuous.encode(scene);
            require(unit && unit->keyFrame == (i == 0), "Only the first image may be a keyframe in a continuous stream");
        }
    }
    for (const auto codec : {VideoCodec::hevc, VideoCodec::av1}) checkNativeChromaReference(codec);
    if (softwareOnly) return;
    VideoDecoder decoder;
    const auto frame = decoder.decode(*packet);
    require(frame && frame->pixels && frame->width == width && frame->height == height, "Decode the white text frame");
    for (int i = 0; i < width * height; ++i) {
        const auto pixel = frame->pixels[i];
        const int r = (pixel >> 16) & 255, g = (pixel >> 8) & 255, b = pixel & 255;
        require(std::max({r, g, b}) - std::min({r, g, b}) <= 3, "Keep white text and its background neutral");
        const bool whiteStroke = pixels[i] == 0xffffffffu;
        require(whiteStroke ? g >= 192 : g <= 96, "Preserve stroke contrast and position across padded rows");
    }
}

void checkDisplayTextures(const EncodedVideoFrame& red, const EncodedVideoFrame& blue)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                 &device, nullptr, &context))) return;
    VideoDecoder decoder(device.Get());
    const auto first = decoder.decode(red);
    const auto second = decoder.decode(blue);
    require(first && second, "Decode two consecutive frames for display");

    const auto checkCorners = [&](const DecodedVideoFrame& frame, bool expectRed) {
        if (!frame.d3d11RgbaTexture) {
            require(frame.pixels != nullptr, "Provide CPU pixels when native textures are unavailable");
            return;
        }
        require(!frame.pixels, "Keep native display frames entirely on the GPU");
        auto* rgba = static_cast<ID3D11Texture2D*>(frame.d3d11RgbaTexture.get());
        D3D11_TEXTURE2D_DESC desc{};
        rgba->GetDesc(&desc);
        require(desc.Width == frame.width && desc.Height == frame.height && desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM,
                "Crop decoder padding and produce a Qt-compatible RGBA texture");
        desc.Width = desc.Height = 1;
        desc.BindFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> pixel;
        require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &pixel)), "Allocate a display pixel for comparison");
        for (bool last : {false, true}) {
            const UINT x = last ? frame.width - 1 : 0;
            const UINT y = last ? frame.height - 1 : 0;
            const D3D11_BOX corner{x, y, 0, x + 1, y + 1, 1};
            context->CopySubresourceRegion(pixel.Get(), 0, 0, 0, 0, rgba, 0, &corner);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            require(SUCCEEDED(context->Map(pixel.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "Read a converted display pixel");
            const auto* rgb = static_cast<const unsigned char*>(mapped.pData);
            const bool matches = expectRed ? rgb[0] > 160 && rgb[2] < 100 : rgb[0] < 100 && rgb[2] > 160;
            context->Unmap(pixel.Get(), 0);
            require(matches, "Preserve channel order, the last visible pixel and an earlier frame still in use");
        }
    };
    checkCorners(*first, true);
    checkCorners(*second, false);
}

void checkRegionalChroma(ID3D11Device& device, VideoCodec codec);

static void checkHardwarePipeline(ID3D11Device& device, VideoCodec codec, bool paired, bool native)
{
    constexpr DisplayResolution source{640, 360}, smaller{480, 270};
    CapturePipeline pipeline({.encoder = {.frameRate = paired ? 90 : 60, .bitrateBps = 6'000'000, .codec = codec,
        .preference = EncoderPreference::hardware, .pairedChroma = paired, .native444 = native},
        .allowDynamicResolution = true, .enableAutoDrs = paired});
    VideoDecoder decoder(&device);
    std::int64_t frameId = 0;
    // 0.022 bits/pixel at 640x360p90, above the Intel AVC floor at 480x270.
    constexpr unsigned motionBps = 450'000;
    unsigned nativeFloor = 0;
    const auto check = [&](DisplayResolution size, unsigned bps, bool start, bool key) {
        const auto frame = pipeline.waitFrame(4s);
        require(frame.has_value(), "Timed out waiting for the hardware pipeline");
        // Intel AVC can clamp a high picture-rate pair above the requested
        // target. Verify its reported reset rate and require exact recovery
        // at the smaller size instead of treating a clamp as extra bandwidth.
        const auto& reset = frame->result.vplReset;
        if (paired && codec == VideoCodec::h264 && size == source && bps == motionBps
            && !nativeFloor && reset && reset->requestedBps == bps && reset->appliedBps > bps) {
            nativeFloor = reset->appliedBps;
            std::cout << "Paired rate clamped from " << bps << " to " << nativeFloor << " bps.\n";
        }
        if (size == source && bps == motionBps && nativeFloor) bps = nativeFloor;
        if (!frame->result.isHardware || frame->result.isKeyFrame != key || frame->streamStart != start
            || frame->result.appliedBitrateBps != bps || frame->sourceSize != source || frame->encodedSize != size)
            throw std::runtime_error(std::format("GPU frame {} paired={} native={} expected {}x{} {}bps start={} key={} "
                "received {}x{} {}bps start={} key={} reset={} reopened={}", frameId + 1, paired, native,
                size.width, size.height, bps, start, key, frame->encodedSize.width, frame->encodedSize.height,
                frame->result.appliedBitrateBps, frame->streamStart, frame->result.isKeyFrame,
                bool(frame->result.vplReset), frame->result.vplReset && frame->result.vplReset->reopened));
        const auto bytes = frame->payload();
        EncodedVideoFrame compressed{size.width, size.height, {bytes.begin(), bytes.end()}, key,
            VideoEncoder::hardware, start, codec};
        compressed.timing.number = ++frameId;
        compressed.sourceWidth = source.width;
        compressed.sourceHeight = source.height;
        compressed.chroma444 = paired || native;
        compressed.native444 = native;
        if (paired) {
            const auto views = compressed.chromaSubframes();
            require(views && !(*views)[0].empty() && !(*views)[1].empty() && compressed.chromaTileMaps().empty()
                    && !frame->result.roiAttached && frame->result.markedLtrSlot == -1,
                "Deliver both complete subframes together without region maps, ROI or LTR");
        }
        if (paired && frame->result.maxAuBytes)
            require(!key && frame->result.maxAuBytes == 2 * (5 * bps / (2 * 180) / 8),
                "Report the combined AMF P-picture limit at 180 pictures per second");
        const auto decoded = decoder.decode(compressed);
        require(decoded && decoded->hardwareDecoded && decoded->d3d11RgbaTexture && !decoded->pixels
            && decoded->width == size.width && decoded->height == size.height,
            "Decode each hardware pipeline transition into GPU video memory");
    };
    pipeline.submitBgra(source, std::vector<std::uint32_t>(source.width * source.height, 0xff3388cc));
    check(source, 6'000'000, true, true);
    pipeline.setEncoderRate(4'000'000, 0);
    pipeline.submitBgra(source, std::vector<std::uint32_t>(source.width * source.height, 0xff3388bb));
    check(source, 4'000'000, false, false);
    pipeline.requestRecovery({});
    check(source, 4'000'000, false, true);
    if (!paired) {
        pipeline.setEncodedSize(smaller);
        check(smaller, 4'000'000, true, true);
        pipeline.setEncodedSize({});
        check(source, 4'000'000, true, true);
        return;
    }

    pipeline.submitBgra(source, std::vector<std::uint32_t>(source.width * source.height, 0xff3377aa));
    check(source, 4'000'000, false, false);

    pipeline.setEncoderRate(motionBps, 0);
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!pipeline.stats().drsTier && std::chrono::steady_clock::now() < deadline) {
        const auto next = std::chrono::steady_clock::now() + 11ms;
        const auto color = frameId % 2 ? 0xff101010u : 0xffeeeeeeu;
        pipeline.submitBgra(source, std::vector<std::uint32_t>(source.width * source.height, color));
        check(source, motionBps, false, false);
        std::this_thread::sleep_until(next);
    }
    require(pipeline.stats().drsTier == 1, "Lower the paired desktop resolution under sustained motion");
    check(smaller, motionBps, true, true);
    check(source, motionBps, true, true);
    std::cout << "Paired hardware auto DRS: 640x360 -> 480x270 -> 640x360, both transitions decoded.\n";
}

bool checkHardwareDesktop(bool chroma444, VideoCodec codec, bool switchToDxgi, bool exerciseMotion)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                       nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)),
            "Create the D3D11 display device");
    DesktopVideo desktop;
    VideoSettings settings;
    settings.codec = codec;
    if (QCoreApplication::arguments().contains("--roi-desktop")) {
        settings.roiEnabled = true;
    }
    std::string capabilityError;
    auto capabilities = desktop.capabilities(capabilityError);
    if (!capabilities.canUseWgc && !capabilities.canUseDxgi) throw std::runtime_error(capabilityError);
    settings.capture = capabilities.selectCapture(switchToDxgi ? CaptureBackend::wgc : settings.capture);
    if (switchToDxgi && (!capabilities.canUseWgc || !capabilities.canUseDxgi))
        throw std::runtime_error("The capture switch test needs WGC and DXGI: " + capabilityError);
    if (!(capabilities.hardwareCodecs & availableVideoDecoders() & codecBit(codec))) return false;
    if (chroma444) {
        if (codec != VideoCodec::h264) checkNativeChromaReference(codec);
        const auto decoders = availableHardwareVideoDecoders();
        capabilities.native444Codecs &= decoders.native444Codecs;
        capabilities.paired444Codecs &= decoders.paired444Codecs;
        if (!(capabilities.chroma444Codecs() & codecBit(codec))) return false;
    }
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    require(SUCCEEDED(device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter))
        && SUCCEEDED(adapter->GetDesc(&desc)), "Identify the hardware pipeline adapter");
    const bool managedGpu = desc.VendorId == 0x1002 || desc.VendorId == 0x10de || desc.VendorId == 0x8086;
    if (managedGpu) {
        checkHardwarePipeline(*device.Get(), codec, false, false);
        if (chroma444 && (capabilities.paired444Codecs & codecBit(codec))) {
            checkHardwarePipeline(*device.Get(), codec, true, false);
            checkRegionalChroma(*device.Get(), codec);
        }
        if (chroma444 && (capabilities.native444Codecs & codecBit(codec)))
            checkHardwarePipeline(*device.Get(), codec, false, true);
    }
    if (exerciseMotion) settings.localCursor = true;
    HWND change = nullptr;
    if (exerciseMotion) {
        change = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
            L"STATIC", L"", WS_POPUP | SS_WHITERECT, 96, 96, 48, 32, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        require(change != nullptr, "Create a small temporary desktop update target");
    }
    const auto destroy = qScopeGuard([&] { if (change) DestroyWindow(change); });
    VideoDecoder decoder(device.Get());
    std::int64_t number = 0;
    const auto receive = [&] {
        const auto deadline = std::chrono::steady_clock::now() + 4s;
        std::string error;
        std::optional<CapturePickup> pickup;
        while (std::chrono::steady_clock::now() < deadline) {
            auto frame = desktop.capture(pickup, error);
            if (!error.empty()) throw std::runtime_error(error);
            if (frame && !frame->bytes.empty()) {
                require(frame->encoder == VideoEncoder::hardware, "Encode the desktop texture with hardware");
                require(frame->chroma444 == settings.chroma444 && frame->native444 == settings.native444
                        && frame->codec == codec, "Keep the requested codec and chroma mode");
                if (managedGpu && settings.chroma444) {
                    require(frame->pipelineTiming && desktop.pipelineStats(), "Use CapturePipeline for hardware 4:4:4");
                    if (desc.VendorId == 0x1002 && codec == VideoCodec::h264) {
                        const auto pair = frame->chromaSubframes();
                        require(pair && frame->amfH264 && frame->amfH264->frameBudgetRate == 2 * settings.frameRate
                            && frame->amfH264->targetBitrate == settings.bitrate
                            && frame->amfH264->outputBytes == (*pair)[0].size() + (*pair)[1].size(),
                            "Apply the AMF picture rate and a single bitrate to the desktop pair");
                    }
                }
                frame->timing.number = ++number;
                return *std::move(frame);
            }
        }
        throw std::runtime_error("No desktop frame from the hardware encoder");
    };
    const auto complete = [&](const DecodedVideoFrame& image) {
        return image.hardwareDecoded && image.d3d11RgbaTexture && !image.pixels;
    };
    const auto hasVisiblePixels = [&](const DecodedVideoFrame& image) {
        if (image.pixels) return std::ranges::any_of(std::span(image.pixels.get(), image.width * image.height),
            [](auto pixel) { return (pixel & 0x00F0F0F0u) != 0; });
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = 9;
        desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> samples;
        require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &samples)), "Allocate desktop pixel samples");

        ComPtr<ID3D11DeviceContext> context;
        device->GetImmediateContext(&context);
        auto* rgba = static_cast<ID3D11Texture2D*>(image.d3d11RgbaTexture.get());
        for (UINT i = 0; i < desc.Width; ++i) {
            const UINT x = image.width * (1 + i % 3) / 4;
            const UINT y = image.height * (1 + i / 3) / 4;
            const D3D11_BOX region{x, y, 0, x + 1, y + 1, 1};
            context->CopySubresourceRegion(samples.Get(), 0, i, 0, 0, rgba, 0, &region);
        }
        D3D11_MAPPED_SUBRESOURCE mapped{};
        require(SUCCEEDED(context->Map(samples.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "Read sampled desktop pixels");
        const bool visible = std::ranges::any_of(std::span(static_cast<const std::uint32_t*>(mapped.pData), desc.Width),
                                                [](auto pixel) { return (pixel & 0x00F0F0F0u) != 0; });
        context->Unmap(samples.Get(), 0);
        return visible;
    };
    constexpr std::array modes{false, true, false};
    std::shared_ptr<void> retainedTexture;
    bool visibleWgcDesktop = false;
    const auto check = [&](bool mode, std::optional<bool> expectStreamStart = true) {
        settings.preference = codec == VideoCodec::h264 && !mode && !settings.roiEnabled
            ? EncoderPreference::automatic : EncoderPreference::hardware;
        settings.chroma444 = mode;
        settings.selectChromaPath(capabilities);
        desktop.setSettings(settings);
        const auto first = receive();
        if (expectStreamStart)
            require(first.streamStart == *expectStreamStart, "Mark only an actual encoder change as a new stream");
        require(!first.streamStart || first.keyFrame, "Start a new hardware stream on a keyframe");
        const auto image = decoder.decode(first);
        require(image && complete(*image), "Decode the desktop frame through the selected chroma path");
        if (switchToDxgi) {
            if (settings.capture == CaptureBackend::wgc) visibleWgcDesktop = hasVisiblePixels(*image);
            else if (visibleWgcDesktop) require(hasVisiblePixels(*image), "DXGI must start with desktop pixels, not a pointer-only frame");
        }
        if (image->d3d11RgbaTexture)
            require(image->d3d11RgbaTexture != retainedTexture, "Keep the previous display texture alive during a switch");
        retainedTexture = image->d3d11RgbaTexture;
        desktop.restartEncoder();
        bool recovered = false;
        for (int i = 0; i < 5 && !recovered; ++i) {
            const auto frame = receive();
            const auto next = decoder.decode(frame);
            recovered = frame.keyFrame && next && complete(*next);
        }
        require(recovered, "Recover the hardware stream on a keyframe");
        if (exerciseMotion) {
            for (int step = 0; step < 8; ++step) {
                require(SetWindowPos(change, HWND_TOPMOST, 96 + 17 * step, 96 + step, 0, 0,
                                     SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW),
                        "Move the desktop update target without moving the pointer");
                UpdateWindow(change);
                const auto frame = receive();
                require(!frame.keyFrame && frame.width == first.width && frame.height == first.height,
                        "Moving a small window keeps the full-size predictive stream");
                const auto next = decoder.decode(frame);
                require(next && next->width == first.width && next->height == first.height,
                        "Display the complete decoded frame");
            }
            desktop.restartEncoder();
            const auto refresh = receive();
            require(refresh.keyFrame && decoder.decode(refresh).has_value(), "Recover the whole desktop after motion");
            ShowWindow(change, SW_HIDE);
        }
    };
    for (const bool mode : std::span(modes).first(chroma444 ? modes.size() : 1)) check(mode);
    if (switchToDxgi) {
        // A backend switch may select a different adapter on a multi-GPU host.
        settings.capture = CaptureBackend::dxgi;
        check(chroma444, std::nullopt);
        if (!exerciseMotion) {
            // The pipeline owns the capture source and encoder together. Compatibility capture only reopens the source.
            const bool restartsEncoder = desktop.pipelineStats().has_value();
            settings.localCursor = true;
            check(chroma444, restartsEncoder);
        }
        settings.capture = CaptureBackend::wgc;
        check(chroma444, std::nullopt);
    }
    return true;
}
}
