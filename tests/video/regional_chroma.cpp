module;
#include <d3d11.h>
#include <wrl/client.h>

module kivovik.tests;
import std;
import kivovik.session;

namespace kivovik::tests {
void checkRegionalChroma(ID3D11Device& device, VideoCodec codec)
{
    using Microsoft::WRL::ComPtr;
    using namespace std::chrono_literals;
    constexpr DisplayResolution size{2560, 1440};
    constexpr unsigned rate = 28'446'506;
    CapturePipeline pipeline({.encoder = {.frameRate = 90, .bitrateBps = rate, .codec = codec,
        .preference = EncoderPreference::hardware, .pairedChroma = true, .regionalChroma = true},
        .externallyScheduled = true});
    VideoDecoder decoder(&device);
    ComPtr<ID3D11DeviceContext> context;
    device.GetImmediateContext(&context);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 128;
    desc.Height = 64;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    require(SUCCEEDED(device.CreateTexture2D(&desc, nullptr, &staging)), "Allocate a regional readback");
    std::vector<std::uint32_t> pixels(size.width * size.height, 0xff303030u);
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x)
            pixels[y * size.width + x] = (x % 7 < 2 || y % 11 < 2) ? 0xffeeeeeeu : 0xff111111u;
    std::vector<std::uint32_t> fixed;
    unsigned references = 0;
    int number = 0;
    std::size_t motionBytes = 0;
    unsigned motionFrames = 0;
    const auto next = [&](bool main, bool aux, bool key = false) {
        pipeline.requestFrame({.bitrate = rate});
        auto frame = pipeline.waitFrame(4s);
        require(frame && frame->result.isKeyFrame == key, "Produce a scheduled chroma update");
        references += frame->result.usedMainReference;
        const auto payload = frame->payload();
        EncodedVideoFrame packet{size.width, size.height, {payload.begin(), payload.end()}, key,
            VideoEncoder::hardware, frame->streamStart, codec};
        packet.chroma444 = true;
        packet.timing.number = ++number;
        const auto views = packet.chromaSubframes();
        require(views && !(*views)[0].empty() == main && !(*views)[1].empty() == aux
            && packet.chromaTileMaps().empty() == key, "Send exactly the scheduled views and tile maps");
        if (!key && main && !aux) {
            motionBytes += payload.size();
            ++motionFrames;
        }
        auto image = [&] {
            try {
                return decoder.decode(packet);
            } catch (const std::exception& error) {
                throw std::runtime_error(std::format("Regional frame {}, main {}, aux {}, LTR {}: {}",
                    number, main, aux, frame->result.usedMainReference, error.what()));
            }
        }();
        require(image && image->hardwareDecoded && image->d3d11RgbaTexture, "Decode the regional update");
        const D3D11_BOX area{0, 0, 0, desc.Width, desc.Height, 1};
        context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0,
            static_cast<ID3D11Texture2D*>(image->d3d11RgbaTexture.get()), 0, &area);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        require(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "Read regional output");
        std::vector<std::uint32_t> text;
        int stripes = 0;
        for (unsigned y = 0; y < desc.Height; ++y) {
            auto* row = reinterpret_cast<const std::uint32_t*>(static_cast<const std::byte*>(mapped.pData) + y * mapped.RowPitch);
            text.insert(text.end(), row, row + 64);
            for (int x = 68; x < 124; x += 2)
                stripes += int(row[x] & 255) - int(row[x+1] & 255);
        }
        context->Unmap(staging.Get(), 0);
        if (key) fixed = text;
        require(text == fixed, "Keep every pixel of static text unchanged across adjacent motion");
        return stripes;
    };
    const auto paint = [&](auto color) {
        for (int y = 0; y < 64; ++y)
            for (int x = 64; x < 128; ++x) pixels[y * size.width + x] = color(x);
        pipeline.submitBgra(size, pixels);
    };
    pipeline.submitBgra(size, pixels);
    next(true, true, true);
    for (int i = 0; i < 12; ++i) {
        paint([i](int) { return i % 2 ? 0xff303030u : 0xffeeeeeeu; });
        next(true, false);
    }
    pipeline.requestFrame({.bitrate = rate});
    require(!pipeline.waitFrame(110ms), "A luma-only update requires no refinement");
    for (int i = 0; i < 6; ++i) {
        paint([i](int x) { return (x + i) % 2 ? 0xffff0000u : 0xff0000ffu; });
        next(true, false);
    }
    require(next(false, true) > 100000, "Restore deferred per-pixel color when motion stops");
    paint([](int x) { return x % 2 ? 0xff004c00u : 0xffff0000u; });
    next(true, false);
    require(next(false, true) > 100000, "Restore equal-luma color stripes");
    paint([](int x) { return x % 2 ? 0xffff0000u : 0xff004c00u; });
    require(next(false, true) < -100000, "Swap equal-luma stripes without sending a main picture");
    paint([](int) { return 0xffeeeeeeu; });
    next(true, false);
    pipeline.requestRecovery({});
    next(true, true, true);
    pipeline.requestFrame({.bitrate = rate});
    require(!pipeline.waitFrame(160ms), "Recovery cancels delayed updates from the old picture");
    paint([](int) { return 0xff303030u; });
    next(true, false);
    std::cout << "Regional 1440p90: " << number << " frames, " << references
              << " confirmed main references, " << motionBytes / motionFrames << " B/main, static text unchanged.\n";
}
}
