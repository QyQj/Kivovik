module;
#include <d3d11.h>
#include <wrl/client.h>

module kivovik.session;
import std;
import :regional_rectangles;
import kivovik.transport;
import kivovik.stream_transport;

namespace {
using namespace kivovik;
using namespace std::chrono_literals;
using namespace kivovik::stream;
using Clock = std::chrono::steady_clock;

void waitFor(auto ready)
{
    const auto deadline = Clock::now() + 3s;
    while (!ready()) {
        if (Clock::now() >= deadline) throw std::runtime_error("Refinement UDP loopback timeout");
        std::this_thread::sleep_for(1ms);
    }
}

class RefinementLoopback {
    static UdpTransportConfig local()
    {
        std::random_device random;
        std::array<std::byte, 32> secret;
        std::ranges::generate(secret, [&] { return std::byte(random() & 255); });
        return {"127.0.0.1", deriveSessionKeys(secret)};
    }

    UdpTransportConfig config_ = local();
    std::binary_semaphore ready_{0};
    UdpReceiver receiver_{config_, [this] { ready_.release(); }};
    UdpGsoSender sender_{config_, {config_.localAddress, receiver_.localPort()}};
    session_detail::RegionalRectangles regions_;
    unsigned peer_, id_ = 0;
    std::size_t main_ = 0, aux_ = 0, maps_ = 0;
    std::uint64_t before_ = 0;
    double peakQueueMs_ = 0;
    Clock::duration conversion_{};

public:
    RefinementLoopback(unsigned rate, unsigned peer) : peer_(peer)
    {
        sender_.setPacingRate(rate);
        sender_.setFec(10, 1);
        if (!receiver_.start({config_.localAddress, sender_.localPort()})) throw std::runtime_error("Open loopback");
        waitFor([&] { return receiver_.videoReady() && sender_.videoReady(); });
        before_ = sender_.stats().wireBytes;
    }

    EncodedVideoFrame roundTrip(const EncodedVideoFrame& frame)
    {
        const auto w = static_cast<std::uint16_t>(frame.width), h = static_cast<std::uint16_t>(frame.height);
        const unsigned paired = frame.codec == VideoCodec::h264 ? 0x1c : 0x9c;
        const auto flags = static_cast<std::uint8_t>(paired | (frame.keyFrame ? idrCodecFlag : 0)
            | (frame.streamStart ? 0x40 : 0));
        TransportFrame packet{++id_, {w, h, w, h, 60, flags}};
        const auto start = Clock::now();
        regions_.pack(frame, peer_, packet.bytes);
        conversion_ += Clock::now() - start;
        const auto parts = frame.chromaSubframes().value();
        main_ += parts[0].size();
        aux_ += parts[1].size();
        maps_ += packet.bytes.size() - 8 - parts[0].size() - parts[1].size();
        if (!sender_.enqueue(std::move(packet))) throw std::runtime_error("Enqueue regional frame");
        peakQueueMs_ = std::max(peakQueueMs_, sender_.pendingMs());
        if (!ready_.try_acquire_for(3s)) throw std::runtime_error("No UDP frame notification");
        auto received = receiver_.takeFrame();
        if (!received) throw std::runtime_error("Missing completed frame");
        EncodedVideoFrame restored{frame.width, frame.height, std::move(received->bytes), received->isIdr(),
            VideoEncoder::hardware, frame.streamStart, frame.codec};
        restored.chroma444 = true;
        restored.timing.number = id_;
        if (received->frameId != id_ || received->header.codecFlags != flags
            || !regions_.expand(restored, peer_) || restored.bytes != frame.bytes)
            throw std::runtime_error("Loopback failed to preserve masks and video bytes");
        return restored;
    }

    void report()
    {
        waitFor([&] { return sender_.pendingMs() == 0; });
        std::cout << std::format("Loopback rectangles={} frames={} main={} aux={} regions={} wire={} mtu={} packUs={:.1f} peakMs={:.2f} scratch={}",
            bool(peer_), id_, main_, aux_, maps_, sender_.stats().wireBytes - before_, sender_.mtu(),
            std::chrono::duration<double, std::micro>(conversion_).count() / id_, peakQueueMs_, regions_.scratchBytes())
            << std::endl;
    }
};
}

extern "C++" void measureRefinementTransport(std::span<const kivovik::EncodedVideoFrame> frames, unsigned rate)
{
    for (unsigned peer : {0u, kivovik::codecBit(frames.front().codec)}) {
        RefinementLoopback loopback(rate, peer);
        for (const auto& frame : frames) loopback.roundTrip(frame);
        loopback.report();
    }
}

// Time a new synthetic desktop change through capture, encode, real UDP and
// hardware decode. This excludes physical mouse sampling and monitor scanout.
extern "C++" void checkRefinementResume(ID3D11Device& device, std::uint64_t luid, unsigned vendor)
{
    using namespace kivovik;
    using Microsoft::WRL::ComPtr;
    constexpr DisplayResolution size{1920, 1080};
    constexpr unsigned rate = 8'000'000;
    const std::unique_ptr<void, decltype(&CloseHandle)> timer(CreateWaitableTimerExW(nullptr, nullptr,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE), CloseHandle);
    const auto waitUntil = [&](Clock::time_point deadline) {
        if (!timer) return std::this_thread::sleep_until(deadline);
        using Tick = std::chrono::duration<long long, std::ratio<1, 10'000'000>>;
        LARGE_INTEGER due{};
        due.QuadPart = -std::chrono::ceil<Tick>(deadline - Clock::now()).count();
        if (due.QuadPart < 0 && (!SetWaitableTimer(timer.get(), &due, 0, nullptr, nullptr, FALSE)
            || WaitForSingleObject(timer.get(), 1500) != WAIT_OBJECT_0))
            throw std::runtime_error("Wait for timed motion");
    };
    ComPtr<ID3D11DeviceContext> context;
    device.GetImmediateContext(&context);
    D3D11_TEXTURE2D_DESC pixel{};
    pixel.Width = pixel.Height = pixel.MipLevels = pixel.ArraySize = pixel.SampleDesc.Count = 1;
    pixel.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    pixel.Usage = D3D11_USAGE_STAGING;
    pixel.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device.CreateTexture2D(&pixel, nullptr, &staging))) throw std::runtime_error("Allocate motion readback");
    const auto verify = [&](const auto& image, bool light) {
        const D3D11_BOX spot{64, 64, 0, 65, 65, 1};
        context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0,
            static_cast<ID3D11Texture2D*>(image.d3d11RgbaTexture.get()), 0, &spot);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
            throw std::runtime_error("Read resumed motion pixel");
        const auto red = *static_cast<const unsigned char*>(mapped.pData);
        context->Unmap(staging.Get(), 0);
        if ((red > 128) != light) throw std::runtime_error("Stale pixel after resuming motion");
    };
    for (const auto mode : {RefinementMode::off, RefinementMode::automatic}) {
        for (unsigned peer : {0u, codecBit(VideoCodec::h264)}) {
            RefinementLoopback loopback(rate, peer);
            CapturePipeline pipeline({.encoder = {.frameRate = 60, .bitrateBps = rate,
                .preference = EncoderPreference::hardware, .pairedChroma = true, .regionalChroma = true},
                .offscreenAdapterLuid = luid, .externallyScheduled = true, .refinement = mode});
            VideoDecoder decoder(&device);
            Clock::time_point stopped, receivedAt;
            unsigned passes = 0;
            bool light = false;
            std::vector<std::uint32_t> pixels(size.width * size.height, 0xff202020u);
            const auto consume = [&](PipelineEncodedFrame frame) {
                const auto payload = frame.payload();
                EncodedVideoFrame packet{size.width, size.height, {payload.begin(), payload.end()},
                    frame.result.isKeyFrame, VideoEncoder::hardware, frame.streamStart};
                packet.chroma444 = true;
                auto received = loopback.roundTrip(packet);
                receivedAt = Clock::now();
                auto image = decoder.decode(received);
                if (!image || !image->hardwareDecoded || !image->d3d11RgbaTexture)
                    throw std::runtime_error("Decode resumed motion");
                if (frame.result.refinedBlocks) ++passes;
                if (!frame.timing.reused) {
                    verify(*image, light);
                    stopped = frame.timing.encodeFinish;
                }
                return frame.timing.reused;
            };
            const auto submit = [&] {
                pipeline.submitBgra(size, pixels);
                pipeline.requestFrame({.bitrate = rate});
            };
            const auto receiveMotion = [&](Clock::time_point resume) {
                for (int i = 0; i < 3; ++i) {
                    auto output = pipeline.waitFrame(1500ms);
                    if (!output) throw std::runtime_error("No fresh output on resume");
                    if (!consume(std::move(*output))) return;
                    if (Clock::now() >= resume) pipeline.requestFrame({.bitrate = rate});
                }
                throw std::runtime_error("Extra work starved new motion");
            };
            submit();
            receiveMotion(Clock::now());
            for (const auto pause : {100ms, 130ms, 250ms}) {
                const auto before = passes;
                std::array<double, 20> latency{}, encoded{}, delivered{}, decoded{}, pauses{};
                for (std::size_t i = 0; i < latency.size(); ++i) {
                    const auto origin = stopped;
                    const auto resume = origin + pause;
                    light = !light;
                    // The source owns the timer and pixels. Keep sending and decoding
                    // completed idle pictures even in the last 40 ms before motion.
                    auto source = std::async(std::launch::async, [&, origin, resume] {
                        // Phase the 60 Hz budget ticks so the first eligible one lands at 121 ms.
                        for (auto tick = origin + 4331us; tick < resume; tick += 16667us) {
                            if (tick < Clock::now()) continue;
                            waitUntil(tick);
                            pipeline.requestFrame({.bitrate = rate});
                        }
                        waitUntil(resume);
                        const auto start = Clock::now();
                        for (int y = 0; y < 160; ++y)
                            std::fill_n(&pixels[y * size.width], 256, light ? 0xffe0e0e0u : 0xff202020u);
                        submit();
                        return start;
                    });
                    receiveMotion(resume);
                    const auto finish = Clock::now();
                    const auto start = source.get();
                    pauses[i] = std::chrono::duration<double, std::milli>(start - origin).count();
                    using Ms = std::chrono::duration<double, std::milli>;
                    latency[i] = Ms(finish - start).count();
                    encoded[i] = Ms(stopped - start).count();
                    delivered[i] = Ms(receivedAt - stopped).count();
                    decoded[i] = Ms(finish - receivedAt).count();
                }
                const auto p95 = [](auto values) { std::ranges::sort(values); return values[18]; };
                std::cout << std::format("Resume {:04x} mode={} rectangles={} pause={} samples=20 passes={} p95Ms={:.3f}"
                    " encode={:.3f} deliver={:.3f} decode={:.3f} actualPause={:.2f}",
                    vendor, unsigned(mode), bool(peer), pause.count(), passes - before, p95(latency),
                    p95(encoded), p95(delivered), p95(decoded), p95(pauses)) << std::endl;
            }
            if (mode == RefinementMode::off && passes) throw std::runtime_error("Unexpected idle pass");
        }
    }
}
