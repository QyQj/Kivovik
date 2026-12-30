module;
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

module kivovik.tests;
import std;
import kivovik.session;

extern "C++" void checkRefinementResume(ID3D11Device& device, std::uint64_t luid, unsigned vendor);
extern "C++" void measureRefinementTransport(std::span<const kivovik::EncodedVideoFrame> frames, unsigned rate);

namespace kivovik::tests {
namespace {
using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;

constexpr int textWidth = 768, textHeight = 256;

void sampleText(std::span<std::uint32_t> pixels, int stride)
{
    auto dc = CreateCompatibleDC(nullptr);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), textWidth, -textHeight, 1, 32, BI_RGB};
    void* bits{};
    auto image = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    auto font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, FIXED_PITCH, L"Consolas");
    require(dc && image && font, "Prepare text and line sample");
    auto oldImage = SelectObject(dc, image);
    auto oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    PatBlt(dc, 0, 0, textWidth, textHeight, BLACKNESS);
    for (int i = 0; i < 14; ++i) {
        auto line = std::format(L"{}   const unsigned block = row * columns + x;   // tile[{}] -> weights.compute(offset);", i, i * 91);
        SetTextColor(dc, i < 7 ? RGB(236, 236, 236) : (i % 2 ? RGB(200, 120, 255) : RGB(45, 204, 235)));
        TextOutW(dc, 4, i * 16, line.c_str(), static_cast<int>(line.size()));
    }
    GdiFlush();
    for (int y = 0; y < textHeight; ++y)
        for (int x = 0; x < textWidth; ++x) {
            unsigned pixel = static_cast<unsigned*>(bits)[y * textWidth + x];
            if (y >= 224) pixel = x < textWidth / 2 ? (x % 2 ? 0xff0000 : 0x004c00) : (x % 5 ? 0 : 0xffffff);
            pixels[y * stride + x] = 0xff000000u | pixel;
        }
    SelectObject(dc, oldFont);
    SelectObject(dc, oldImage);
    DeleteObject(font);
    DeleteObject(image);
    DeleteDC(dc);
}

enum class SampleFormat { paired, native, video420, software };

void evaluate(ID3D11Device& device, const DXGI_ADAPTER_DESC1& adapter, VideoCodec codec, SampleFormat format,
              DisplayResolution size,
              unsigned rate, RefinementMode mode, bool mixed = false)
{
    const bool paired = format == SampleFormat::paired;
    const bool native = format == SampleFormat::native;
    const bool software = format == SampleFormat::software;
    CapturePipeline pipeline({.encoder = {.frameRate = 60, .bitrateBps = rate, .codec = codec,
        .preference = software ? EncoderPreference::software : EncoderPreference::hardware,
        .pairedChroma = paired, .native444 = native, .regionalChroma = paired},
        .offscreenAdapterLuid = std::bit_cast<std::uint64_t>(adapter.AdapterLuid),
        .externallyScheduled = true, .refinement = mode});
    VideoDecoder decoder(&device);
    ComPtr<ID3D11DeviceContext> context;
    device.GetImmediateContext(&context);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = textWidth + 64;
    desc.Height = textHeight;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    require(SUCCEEDED(device.CreateTexture2D(&desc, nullptr, &staging)), "Allocate refinement readback");
    std::vector<std::uint32_t> pixels(size.width * size.height, 0xff303030u);
    unsigned number = 0;
    using Clock = std::chrono::steady_clock;
    std::vector<EncodedVideoFrame> frames;
    auto changed = Clock::time_point{};
    long long firstImprovement = 0;
    std::uint64_t encodeUs = 0;
    unsigned passes = 0;
    std::vector<unsigned> fixed;
    const auto next = [&](bool measure, bool optionalPass = false) {
        pipeline.requestFrame({.bitrate = rate});
        auto frame = pipeline.waitFrame(optionalPass ? 80ms : 1500ms);
        if (optionalPass && !frame) return;
        require(frame.has_value(), "No encoded refinement sample");
        const auto payload = frame->payload();
        EncodedVideoFrame packet{size.width, size.height, {payload.begin(), payload.end()}, frame->result.isKeyFrame,
            software ? VideoEncoder::software : VideoEncoder::hardware, frame->streamStart, codec};
        packet.chroma444 = paired || native;
        packet.native444 = native;
        packet.timing.number = ++number;
        const auto views = packet.chromaSubframes();
        require(!paired || views.has_value(), "Parse regional sample");
        if (frame->result.refinedBlocks)
            require(!frame->result.isKeyFrame && !frame->result.vplReset && !frame->streamStart,
                "A refinement must not reset the encoder");
        auto image = decoder.decode(packet);
        require(image && image->hardwareDecoded && image->d3d11RgbaTexture, "Decode sample on the selected adapter");
        if (mixed) {
            frames.push_back(packet);
            encodeUs += frame->result.encodeTimeUs;
            if (frame->result.refinedBlocks) {
                firstImprovement = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - changed).count();
                ++passes;
            }
            measure = measure && ((!(*views)[1].empty() && fixed.empty()) || frame->result.refinedBlocks);
        }
        if (!measure) return;
        const D3D11_BOX area{0, 0, 0, desc.Width, desc.Height, 1};
        context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0,
            static_cast<ID3D11Texture2D*>(image->d3d11RgbaTexture.get()), 0, &area);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        require(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "Read sample pixels");
        double yError = 0, cError = 0;
        std::vector<unsigned> reference;
        for (int y = 0; y < textHeight; ++y) {
            auto* row = reinterpret_cast<const unsigned*>(static_cast<const std::byte*>(mapped.pData) + y * mapped.RowPitch);
            for (int x = 0; x < textWidth; ++x) {
                const unsigned source = pixels[y * size.width + x], out = row[x];
                int r = int(out & 255) - int((source >> 16) & 255);
                int g = int((out >> 8) & 255) - int((source >> 8) & 255);
                int b = int((out >> 16) & 255) - int(source & 255);
                double dy = .2126 * r + .7152 * g + .0722 * b;
                yError += std::abs(dy);
                cError += .5 * (std::abs((b - dy) / 1.8556) + std::abs((r - dy) / 1.5748));
            }
            reference.insert(reference.end(), row + textWidth + 16, row + desc.Width);
        }
        context->Unmap(staging.Get(), 0);
        if (fixed.empty()) fixed = reference;
        if (paired) require(fixed == reference, "Refinement must keep unselected pixels untouched");
        constexpr double count = textWidth * textHeight;
        const auto& r = frame->result;
        if (mixed) std::cout << "MixedSample ";
        std::cout << std::format("{:04x} format={} {}p {}M mode={} #{} {}/{} B us={} qp={} R={} roi={}{} Y={:.4f} C={:.4f}",
            adapter.VendorId, unsigned(format), size.height, rate / 1'000'000, unsigned(mode), number,
            views ? (*views)[0].size() : payload.size(), views ? (*views)[1].size() : 0,
            r.encodeTimeUs, r.avgQp, r.refinedBlocks, int(r.roiAttached), int(r.auxRoiAttached), yError / count, cError / count)
            << std::endl;
    };
    pipeline.submitBgra(size, pixels);
    next(false);
    pipeline.requestRecovery({});
    next(false);
    sampleText(pixels, size.width);
    pipeline.submitBgra(size, pixels);
    next(!paired);
    const bool candidate = pipeline.stats().refinementPending;
    changed = Clock::now();
    if (mixed) {
        for (int i = 1; i <= 120; ++i) {
            std::this_thread::sleep_until(changed + i * 16667us);
            for (int y = 0; y < 160; ++y)
                std::fill_n(&pixels[y * size.width + 1024], 256, i % 2 ? 0xff484848u : 0xffc8c8c8u);
            const auto previous = pipeline.stats().preprocessed;
            pipeline.submitBgra(size, pixels);
            const auto deadline = Clock::now() + 1500ms;
            while (pipeline.stats().preprocessed == previous && Clock::now() < deadline)
                std::this_thread::sleep_for(1ms);
            next(true);
        }
        std::cout << std::format("Mixed {:04x} mode={} samples={} passes={} firstMs={} meanEncodeUs={}",
            adapter.VendorId, unsigned(mode), number, passes, firstImprovement, encodeUs / number) << std::endl;
        require(passes <= 1 && firstImprovement <= 500, "One bounded text pass during continued motion");
        if (candidate && mode == RefinementMode::automatic)
            require(passes == 1, "Missing automatic refinement during motion");
        measureRefinementTransport(frames, rate);
        return;
    }
    if (paired) next(true);
    for (int i = 0; i < 2 && pipeline.stats().refinementPending; ++i) {
        std::this_thread::sleep_until(changed + (i + 1) * 140ms);
        // A second pass can run out of budget before the content expires.
        if (pipeline.stats().refinementPending) next(true, i != 0);
    }
}
}

void checkRefinementSamples(VideoCodec codec)
{
    ComPtr<IDXGIFactory1> factory;
    require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "Open DXGI");
    std::set<UINT> sampled;
    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(index, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc{};
        require(adapter && SUCCEEDED(adapter->GetDesc1(&desc)), "Read hardware sample adapter");
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE || !sampled.insert(desc.VendorId).second) continue;
        ComPtr<ID3D11Device> device;
        require(SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)), "Create sample decoder device");
        const auto caps = availableHardwareVideoDecoders(device.Get());
        if (!(caps.codecs & codecBit(codec))) continue;
        bool regionalAvc = false;
        for (const auto format : {SampleFormat::paired, SampleFormat::native, SampleFormat::video420, SampleFormat::software}) {
            const bool paired = format == SampleFormat::paired;
            if (paired && !(caps.paired444Codecs & codecBit(codec))) continue;
            if (format == SampleFormat::native && !(caps.native444Codecs & codecBit(codec))) continue;
            if (format == SampleFormat::software && (codec != VideoCodec::h264 || sampled.size() > 1)) continue;
            bool available = false;
            try {
                for (const auto mode : {RefinementMode::off, RefinementMode::predictive, RefinementMode::weighted, RefinementMode::twoPass, RefinementMode::automatic}) {
                    if (mode == RefinementMode::weighted && (!paired || codec == VideoCodec::av1)) continue;
                    if (mode == RefinementMode::twoPass && paired) continue;
                    for (auto size : {DisplayResolution{1920, 1080}, DisplayResolution{2560, 1440}})
                        for (unsigned rate : {8'000'000u, 14'000'000u}) {
                            evaluate(*device.Get(), desc, codec, format, size, rate, mode);
                            available = true;
                        }
                    if (paired && codec != VideoCodec::av1 && (mode == RefinementMode::off || mode == RefinementMode::automatic))
                        evaluate(*device.Get(), desc, codec, format, {1920, 1080}, 8'000'000, mode, true);
                }
                if (paired && codec == VideoCodec::h264) regionalAvc = true;
            } catch (const std::runtime_error& e) {
                if (available || !std::string_view(e.what()).contains("No hardware encoder for the requested format")) throw;
                std::cout << std::format("Unsupported encoder {:04x} codec={} format={}", desc.VendorId, unsigned(codec), unsigned(format))
                          << std::endl;
            }
        }
        if (regionalAvc && (desc.VendorId == 0x10de || desc.VendorId == 0x8086))
            checkRefinementResume(*device.Get(), std::bit_cast<std::uint64_t>(desc.AdapterLuid), desc.VendorId);
    }
}
}
