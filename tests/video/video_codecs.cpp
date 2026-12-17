module;
#include <d3d11.h>
#include <wrl/client.h>
#include <QCoreApplication>

module kivovik.tests;

import std;
import kivovik.session;

namespace kivovik::tests {
using namespace std::chrono_literals;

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

bool checkHardwareDesktop(bool chroma444, VideoCodec codec, bool switchToDxgi, bool exerciseMotion)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                       nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)),
            "Create the D3D11 display device");
    DesktopVideo desktop;
    VideoSettings settings;
    settings.preference = EncoderPreference::hardware;
    settings.codec = codec;
    if (QCoreApplication::arguments().contains("--roi-desktop")) {
        settings.roiEnabled = true;
    }
    settings.chroma444 = chroma444;
    if (codec != VideoCodec::h264) {
        std::string error;
        const auto capabilities = desktop.capabilities(error);
        if (!error.empty()) throw std::runtime_error(error);
        if (!(capabilities.hardwareCodecs & availableVideoDecoders() & codecBit(codec))) return false;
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
                require(frame->chroma444 == settings.chroma444 && frame->codec == codec, "Keep the requested codec and chroma mode");
                frame->timing.number = ++number;
                return *std::move(frame);
            }
        }
        throw std::runtime_error("No desktop frame from the hardware encoder");
    };
    const auto hasVisiblePixels = [&](const DecodedVideoFrame& image) {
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
        settings.chroma444 = mode;
        desktop.setSettings(settings);
        const auto first = receive();
        if (expectStreamStart)
            require(first.streamStart == *expectStreamStart, "Mark only an actual encoder change as a new stream");
        require(!first.streamStart || first.keyFrame, "Start a new hardware stream on a keyframe");
        const auto image = decoder.decode(first);
        require(image && image->hardwareDecoded && image->d3d11RgbaTexture && !image->pixels,
                "Decode the desktop frame to a native display texture on the GPU");
        if (switchToDxgi) {
            if (settings.capture == CaptureBackend::wgc) visibleWgcDesktop = hasVisiblePixels(*image);
            else if (visibleWgcDesktop) require(hasVisiblePixels(*image), "DXGI must start with desktop pixels, not a pointer-only frame");
        }
        require(image->d3d11RgbaTexture != retainedTexture, "Keep the previous display texture alive during a switch");
        retainedTexture = image->d3d11RgbaTexture;
        desktop.restartEncoder();
        bool recovered = false;
        for (int i = 0; i < 5 && !recovered; ++i) {
            const auto frame = receive();
            const auto next = decoder.decode(frame);
            recovered = frame.keyFrame && next && next->hardwareDecoded && next->d3d11RgbaTexture;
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
            settings.localCursor = true;
            check(chroma444, false);
        }
        settings.capture = CaptureBackend::wgc;
        check(chroma444, std::nullopt);
    }
    return true;
}
}
