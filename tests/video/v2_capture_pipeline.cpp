#include <dxgi1_2.h>
#include <wrl/client.h>

import std;
import kivovik.video;
import kivovik.tests;

namespace kivovik::tests {

namespace {
// Return the parameters received by each encoder instance through its own output frame.
class ObservedEncoder final : public EncoderProvider, public VideoEncoderBackend {
public:
    ObservedEncoder(std::uint32_t vendor, std::atomic<std::uint8_t>& qp) : vendor_(vendor), qp_(qp) {}
    std::string_view name() const noexcept override { return "Observed encoder"; }
    std::uint32_t vendorId() const noexcept override { return vendor_; }
    bool isHardware() const noexcept override { return true; }
    bool supports(VideoCodec codec) const noexcept override { return codec == format; }
    EncoderBackendCaps caps() const noexcept override
    {
        return {.inputMemory = rgb ? EncoderInputMemory::GpuD3d11Rgb : EncoderInputMemory::GpuD3d11Nv12,
            .roiBlockSize = 16};
    }

    std::unique_ptr<VideoEncoderBackend> create(const EncoderConfig& config) override
    {
        configurations.push_back(config);
        if (failOn == 0) return {};
        auto encoder = std::make_unique<ObservedEncoder>(vendor_, qp_);
        encoder->failOn = failOn;
        encoder->delayed = delayed;
        encoder->rgb = config.native444;
        return encoder;
    }

    std::optional<EncodeFrameResult> encode(const EncodeFrameInput& input, const EncodeFrameParams& params,
        std::span<std::byte> buffer) override
    {
        require(rgb ? input.gpuD3d11RgbTexture && !input.gpuD3d11Nv12Texture
                    : input.gpuD3d11Nv12Texture && !input.gpuD3d11RgbTexture,
            "Submit the selected GPU surface type to the encoder");
        if (std::exchange(delayed, false)) return EncodeFrameResult{.needsInput = true};
        if (++attempt == failOn) throw std::runtime_error("Simulated hardware failure");
        std::fill_n(buffer.begin(), 800, std::byte{1});
        return EncodeFrameResult{.payloadBytes = 800, .isKeyFrame = params.refMode == ReferenceMode::ForceKeyFrame,
            .avgQp = std::max(qp_.load(), params.minQp), .appliedMinQp = params.minQp,
            .roiAttached = !params.roiBlocks.empty(), .qpReported = true};
    }

    VideoCodec format = VideoCodec::h264;
    int failOn = -1, attempt = 0;
    bool delayed = false, rgb = false;
    std::vector<EncoderConfig> configurations;

private:
    std::uint32_t vendor_;
    std::atomic<std::uint8_t>& qp_;
};

void checkSoftwareFallback()
{
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 desc{};
    require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->EnumAdapters1(0, &adapter))
        && SUCCEEDED(adapter->GetDesc1(&desc)), "Identify the fallback test device");
    constexpr DisplayResolution size{320, 180};
    for (const auto codec : {VideoCodec::hevc, VideoCodec::av1}) {
        std::atomic<std::uint8_t> qp{32};
        auto registry = std::make_shared<EncoderRegistry>();
        auto provider = std::make_unique<ObservedEncoder>(desc.VendorId, qp);
        provider->format = codec;
        registry->registerProvider(std::move(provider));
        CapturePipeline pipeline({.encoder = {.codec = codec, .preference = EncoderPreference::hardware,
            .native444 = true}, .allowDynamicResolution = true, .registry = registry});
        auto pixels = std::vector<std::uint32_t>(size.width * size.height, 0xff112233);
        pipeline.submitBgra(size, pixels);
        const auto first = pipeline.waitFrame(3s);
        require(first && first->streamStart && first->result.isKeyFrame, "Start the full-chroma RGB GPU pipeline");
        pixels.back() = 0xff112234;
        pipeline.submitBgra(size, pixels);
        const auto delta = pipeline.waitFrame(3s);
        require(delta && !delta->streamStart && delta->dirtyBlocks == 1,
            "Detect a one-channel change in the last full-chroma pixel");
        pipeline.setEncodedSize({240, 136});
        const auto scaled = pipeline.waitFrame(3s);
        require(scaled && scaled->result.isKeyFrame && scaled->streamStart && scaled->sourceSize == size
            && scaled->encodedSize == DisplayResolution{240, 136}, "Scale RGB on the GPU before native encoding");
        pipeline.requestRecovery({});
        const auto refresh = pipeline.waitFrame(3s);
        require(refresh && refresh->result.isKeyFrame && !refresh->streamStart && refresh->timing.reused,
            "Refresh native encoding on an idle full-chroma surface");
        std::cout << "Full-chroma GPU input, dirty tracking, scaling and idle refresh passed.\n";
    }
    for (auto codec : videoCodecs) {
        for (int failOn : {0, 1, 2}) {
            std::atomic<std::uint8_t> qp{42};
            auto registry = std::make_shared<EncoderRegistry>();
            auto provider = std::make_unique<ObservedEncoder>(desc.VendorId, qp);
            provider->format = codec;
            provider->failOn = failOn;
            provider->delayed = failOn == 2;
            auto& opened = provider->configurations;
            registry->registerProvider(std::move(provider));
            auto fallback = std::make_shared<std::atomic<bool>>(false);
            CapturePipeline pipeline({.encoder = {.codec = codec}, .registry = registry, .softwareFallback = fallback});
            const auto submit = [&](unsigned color) {
                pipeline.submitBgra(size, std::vector<std::uint32_t>(size.width * size.height, color));
            };
            if (failOn == 2) {
                submit(0xff404040);
                require(!pipeline.waitFrame(150ms) && !fallback->load(), "A buffered input is not a hardware failure");
                submit(0xff606060);
                const auto first = pipeline.waitFrame(3s);
                require(first && first->streamStart && first->result.isKeyFrame && !fallback->load(),
                    "Keep the initial IDR pending until the encoder produces output");
            }
            submit(0xff808080);
            const auto frame = pipeline.waitFrame(3s);
            require(frame && frame->streamStart && frame->result.isKeyFrame && !frame->result.isHardware
                && !frame->ltrToken && fallback->load() && opened.size() == 1 && opened.front().codec == codec,
                "Hardware failure starts a clean software stream on the same surface");
            const auto bytes = frame->payload();
            const auto image = VideoDecoder{}.decode({size.width, size.height, {bytes.begin(), bytes.end()},
                true, VideoEncoder::software, true, codec});
            require(image && image->pixels && (image->pixels[0] & 255) >= 122,
                "Decode the software fallback frame independently in the requested format");
            pipeline.setFrameRate(30);
            const auto changed = pipeline.waitFrame(3s);
            require(changed && changed->streamStart && changed->result.isKeyFrame && opened.size() == 1,
                "Frame-rate changes must not retry failed hardware");
        }
    }
    std::cout << "v2 H.264, HEVC and AV1 creation, first-frame and runtime fallback passed.\n";
}

void checkRateAndResolution(VideoCodec codec)
{
    constexpr DisplayResolution source{640, 360}, smaller{320, 180};
    CapturePipeline pipeline({.encoder = {.bitrateBps = 4'000'000, .codec = codec,
        .preference = EncoderPreference::software}, .allowDynamicResolution = true});
    VideoDecoder decoder;
    const auto receive = [&](DisplayResolution size, bool start, unsigned rate) {
        auto frame = pipeline.waitFrame(3s);
        require(frame && frame->sourceSize == source && frame->encodedSize == size && frame->streamStart == start
            && frame->result.appliedBitrateBps == rate && (!start || frame->result.isKeyFrame), "Software rate and dimensions");
        const auto bytes = frame->payload();
        EncodedVideoFrame packet{size.width, size.height, {bytes.begin(), bytes.end()}, frame->result.isKeyFrame,
            VideoEncoder::software, start, codec};
        packet.sourceWidth = source.width;
        packet.sourceHeight = source.height;
        const auto image = decoder.decode(packet);
        require(image && image->pixels && image->width == size.width && image->height == size.height
            && image->sourceWidth == source.width && image->sourceHeight == source.height,
            "Software DRS keeps native source dimensions");
    };
    const auto paint = [&](unsigned color) {
        pipeline.submitBgra(source, std::vector<std::uint32_t>(source.width * source.height, color));
    };
    paint(0xff404040);
    receive(source, true, 4'000'000);
    pipeline.setEncoderRate(3'980'000, 48);
    paint(0xff606060);
    receive(source, false, 4'000'000);
    std::this_thread::sleep_for(510ms);
    pipeline.setEncoderRate(2'000'000, 0);
    paint(0xff808080);
    receive(source, true, 2'000'000);
    pipeline.setEncodedSize(smaller);
    receive(smaller, true, 2'000'000);
    receive(source, true, 2'000'000);
    std::cout << (codec == VideoCodec::av1 ? "v2 libaom" : "v2 x265") << " rate coalescing, new key frame, DRS and idle restoration passed.\n";
}

void checkFrameRateAndDirtyBudget()
{
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 desc{};
    require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->EnumAdapters1(0, &adapter))
        && SUCCEEDED(adapter->GetDesc1(&desc)), "Identify the offscreen pipeline adapter");
    std::atomic<std::uint8_t> reportedQp{42};
    auto registry = std::make_shared<EncoderRegistry>();
    auto provider = std::make_unique<ObservedEncoder>(desc.VendorId, reportedQp);
    const auto& instances = provider->configurations;
    registry->registerProvider(std::move(provider));

    constexpr DisplayResolution hd{1280, 720}, qhd{2560, 1440};
    CapturePipeline pipeline({.encoder = {.frameRate = 30, .bitrateBps = 12'000'000,
        .preference = EncoderPreference::hardware}, .registry = registry, .enableRoi = true});
    const auto take = [&] {
        auto frame = pipeline.waitFrame(1s);
        require(frame.has_value(), "Receive an observed encoder output");
        return std::move(*frame);
    };
    for (int invalid : {minDesktopFrameRate - 1, maxDesktopFrameRate + 1}) {
        bool rejected = false;
        try { pipeline.setFrameRate(invalid); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "Reject unsupported pipeline frame rates");
    }
    std::vector<std::uint32_t> pixels(hd.width * hd.height, 0xff303030u);
    pipeline.submitBgra(hd, pixels);
    require(take().encodedFrameRate == 30, "Start at 30 FPS");
    for (const int fps : {60, 30}) {
        const auto count = pipeline.stats().preprocessed;
        pipeline.setFrameRate(fps);
        const auto idr = take();
        require(idr.streamStart && idr.result.isKeyFrame && idr.encodedFrameRate == fps
            && pipeline.stats().preprocessed == count, "Switch FPS using only the retained surface");
        pipeline.setFrameRate(fps);
        pixels.front() ^= 0xffffff;
        pipeline.submitBgra(hd, pixels);
        const auto local = take();
        require(!local.streamStart && !local.result.isKeyFrame && local.encodedFrameRate == fps
            && local.result.roiAttached && local.timing.roiBuilt && local.timing.compared && !local.result.appliedMinQp && pipeline.stats().preprocessed == count + 1,
            "Same FPS keeps the encoder and attaches ROI to a small high-BPP update");
    }
    require(instances.size() == 3 && instances[0].frameRate == 30 && instances[1].frameRate == 60
        && instances[2].frameRate == 30 && instances[0].nativeD3d11Device == instances[1].nativeD3d11Device
        && instances[1].nativeD3d11Device == instances[2].nativeD3d11Device,
        "Create exactly three encoders on the original capture device");

    const auto paintRows = [&](int rows, std::uint32_t color) {
        std::fill_n(pixels.begin(), hd.width * 16 * rows, color);
        pipeline.submitBgra(hd, pixels);
        return take();
    };
    require(!paintRows(16, 0xff888888u).result.roiAttached, "Skip ROI above 25% at ample BPP");
    require(paintRows(6, 0xffaaaaaau).result.roiAttached, "Attach ROI to a 13% change before idle");
    for (int i = 0; i < 3; ++i) {
        pixels.back() ^= 0xffffff;
        pipeline.submitBgra(hd, pixels);
        require(take().dirtyBlocks == 1, "Establish three small dirty regions");
    }
    require(!paintRows(6, 0xff999999u).result.roiAttached, "Skip ROI on a 13% change after three still frames");

    pipeline.setEncoderRate(718'000, 0);
    pixels.assign(qhd.width * qhd.height, 0xff303030u);
    pipeline.submitBgra(qhd, pixels);
    require(take().result.isKeyFrame, "Start 1440p at the tight budget");
    const auto motionStart = std::chrono::steady_clock::now();
    for (int i = 0; i < 10; ++i) {
        std::this_thread::sleep_until(motionStart + i * 33'333us);
        for (int y = 0; y < 51 * 16; ++y)
            std::fill_n(pixels.begin() + y * qhd.width, 96 * 16, i % 2 ? 0xff303030u : 0xffaaaaaau);
        pipeline.submitBgra(qhd, pixels);
        const auto motion = take();
        if (i < 5) require(motion.timing.compared && motion.dirtyBlocks == 4'896, "Measure the first five 34% changes");
        else require(motion.timing.bypassed && (motion.timing.probe || (!motion.timing.compared && !motion.dirtyBlocks)),
            "Sustained 34% motion skips comparison between probes");
        require(!motion.timing.roiBuilt && motion.totalBlocks == 14'400 && motion.payload().size() == 800
            && motion.result.avgQp == 42 && motion.result.appliedMinQp == 0 && !motion.result.roiAttached,
            "Small high-QP outputs during 34% motion must not trigger an idle MinQP floor");
    }
    std::cout << "v2 offscreen 1440p30 at 718000 bps: 10 x 34% motion, 4896/14400 blocks, 800 B, QP 42, MinQP 0.\n";

    std::this_thread::sleep_for(210ms);
    pipeline.setEncoderRate(1'810'000, 0);
    for (int i = 0; i < 3; ++i) {
        pixels.front() ^= 0xffffff;
        pipeline.submitBgra(qhd, pixels);
        const auto quiet = take();
        require(quiet.dirtyBlocks == 1 && !quiet.timing.roiBuilt && !quiet.result.roiAttached, "Low BPP skips ROI even on small changes");
    }
    std::fill_n(pixels.begin(), pixels.size() / 2, 0xffe0e0e0u);
    pipeline.submitBgra(qhd, pixels);
    const auto cut = take();
    require(!cut.result.isKeyFrame && cut.totalBlocks == 14'400 && cut.dirtyBlocks == 7'200
        && !cut.result.roiAttached && cut.result.appliedMinQp == 48, "Budget the first half-screen change after idle");
    const auto halfScreen = [&](std::uint32_t color) {
        std::fill_n(pixels.begin(), pixels.size() / 2, color);
        pipeline.submitBgra(qhd, pixels);
        const auto frame = take();
        require(frame.timing.compared ? frame.dirtyBlocks == 7'200 : frame.timing.bypassed && !frame.dirtyBlocks,
            "Measure half-screen motion or keep its sample between probes");
        return frame.result.appliedMinQp;
    };
    require(halfScreen(0xff909090u) == 0, "Release MinQP on the next half-screen motion frame");
    require(!pipeline.waitFrame(250ms) && halfScreen(0xffeeeeeeu) == 48 && halfScreen(0xff909090u) == 0,
        "A 250 ms stationary interval protects only the first half-screen change");
    reportedQp = 25;
    for (auto color : {0xffeeeeeeu, 0xff909090u, 0xffeeeeeeu})
        require(halfScreen(color) == 0, "Collect three unguarded low-QP motion frames");
    require(halfScreen(0xff909090u) == 48 && halfScreen(0xffeeeeeeu) == 0,
        "Three low-QP reports protect only the next half-screen change");
    std::cout << "v2 offscreen: 30/60/30 FPS, 3 encoders on one device; 7200/14400 dirty blocks, MinQP 48 -> 0.\n";
}

void checkScheduledOutput()
{
    constexpr DisplayResolution size{640, 360};
    std::counting_semaphore<8> output{0};
    CapturePipeline pipeline({.encoder = {.frameRate = 30, .bitrateBps = 4'000'000,
        .preference = EncoderPreference::software}, .externallyScheduled = true,
        .outputReady = [&] { output.release(); }});
    const VideoCaptureRate rate{.bitrate = 4'000'000, .frameRate = 30};
    pipeline.requestFrame(rate);
    require(!output.try_acquire_for(50ms), "A pending ticket stays idle without a source");
    const std::vector<std::uint32_t> original(size.width * size.height, 0xff203040u);
    const auto firstAt = std::chrono::steady_clock::now();
    pipeline.submitBgra(size, original);
    require(output.try_acquire_for(1s), "A newly prepared source wakes the existing ticket");
    auto first = pipeline.waitFrame(0ms);
    require(first && first->result.isKeyFrame, "The output notification follows publication");
    const auto& t = first->timing;
    require(t.sourceUs > 0 && t.requested <= firstAt && t.requested != std::chrono::steady_clock::time_point{}
            && firstAt <= t.acquired && t.acquired <= t.prepared && t.prepared <= t.picked
            && t.picked <= t.encodeStart && t.encodeStart <= t.encodeFinish && !t.reused,
        "Carry source, ticket, GPU preparation and encoding timestamps with the scheduled output");
    pipeline.requestFrame(rate);
    std::this_thread::sleep_until(firstAt + 170ms);
    pipeline.submitBgra(size, original);
    require(!output.try_acquire_for(30ms), "Duplicate source pixels retain the outstanding ticket");
    const std::vector<std::uint32_t> updated(size.width * size.height, 0xff807060u);
    const auto changedAt = std::chrono::steady_clock::now();
    pipeline.submitBgra(size, updated);
    require(output.try_acquire_for(1s), "A changed source wakes the outstanding ticket without polling");
    auto changed = pipeline.waitFrame(0ms);
    const auto submittedGapMs = std::chrono::round<std::chrono::milliseconds>(changedAt - firstAt).count();
    require(changed && submittedGapMs >= 195 && std::abs(changed->sourceGapMs - submittedGapMs) <= 5,
        "Report the 200 ms gap within 5 ms despite the intervening duplicate");
    pipeline.requestFrame(rate);
    pipeline.submitBgra(size, std::vector<std::uint32_t>(size.width * size.height, 0xff212121u));
    require(output.try_acquire_for(1s), "A new ticket wakes the encoder after consuming the previous access unit");
    auto continuous = pipeline.waitFrame(0ms);
    require(continuous && continuous->sourceGapMs < 90, "Continuous motion does not report a source wait");
    require(!output.try_acquire_for(50ms), "The encoder sleeps after the ticket and output are consumed");
    std::cout << "v2 scheduled capture: immediate notification and source gap " << changed->sourceGapMs << " ms.\n";
}

void checkStaticRefinement()
{
    constexpr DisplayResolution size{640, 360};
    const VideoCaptureRate rate{.bitrate = 8'000'000, .frameRate = 60};
    CapturePipeline pipeline({.encoder = {.frameRate = 60, .bitrateBps = rate.bitrate,
        .preference = EncoderPreference::software}, .externallyScheduled = true,
        .refinement = RefinementMode::twoPass});
    auto pixels = std::vector<std::uint32_t>(size.width * size.height, 0xff333333u);
    pipeline.submitBgra(size, pixels);
    pipeline.requestFrame(rate);
    auto first = pipeline.waitFrame(3s);
    require(first && first->result.isKeyFrame && pipeline.stats().refinementPending, "Schedule retained native input");
    first.reset();
    pipeline.requestFrame(rate);
    require(!pipeline.waitFrame(145ms), "No standalone output against a ticket older than the deadline");
    auto busy = rate;
    busy.pendingMs = 21;
    pipeline.requestFrame(busy);
    pipeline.submitBgra(size, pixels);
    require(!pipeline.waitFrame(35ms), "An unchanged WGC-style input must not override backpressure");
    busy.pendingMs = 0;
    busy.budget.state = congestion::State::Drain;
    pipeline.requestFrame(busy);
    require(!pipeline.waitFrame(45ms), "No extra frame while congestion control drains");
    const auto refine = [&] {
        // Drain can defer selection past the first healthy budget. Keep the 60 Hz ticks running.
        const auto until = std::chrono::steady_clock::now() + 500ms;
        std::optional<PipelineEncodedFrame> pass;
        do {
            pipeline.requestFrame(rate);
            pass = pipeline.waitFrame(16ms);
        } while (!pass && std::chrono::steady_clock::now() < until);
        require(pass && pass->timing.reused && pass->sourceGapMs == 0 && !pass->result.isKeyFrame
            && !pass->dirtyBlocks && pass->result.refinedBlocks == pass->totalBlocks
            && !pass->result.roiAttached && !pass->result.appliedMinQp,
            "Refine retained pixels without old motion parameters or source statistics");
    };
    refine();
    std::this_thread::sleep_for(135ms);
    refine();
    require(!pipeline.stats().refinementPending, "Stop after two passes");
    const auto quietUntil = std::chrono::steady_clock::now() + 2s;
    do {
        pipeline.requestFrame(rate);
        require(!pipeline.waitFrame(16ms), "No idle refresh loop with live budgets");
    } while (std::chrono::steady_clock::now() < quietUntil);
    const auto edit = [&](unsigned at) {
        pixels[at] = 0xffffffffu;
        pipeline.submitBgra(size, pixels);
        pipeline.requestFrame(rate);
        const auto fresh = pipeline.waitFrame(1s);
        require(fresh && !fresh->timing.reused && fresh->dirtyBlocks, "Take the next real edit immediately");
    };
    edit(0);
    std::this_thread::sleep_for(130ms);
    pipeline.submitBgra(size, pixels);
    refine();
    std::this_thread::sleep_for(50ms);
    edit(16);
    std::this_thread::sleep_for(85ms);
    pipeline.requestFrame(rate);
    require(!pipeline.waitFrame(25ms), "An edit at 180 ms cancels the previous second pass");
    pipeline.requestRecovery({});
    pipeline.requestFrame(rate);
    auto restored = pipeline.waitFrame(1s);
    require(restored && restored->result.isKeyFrame && !pipeline.stats().refinementPending,
        "Reference recovery clears remaining work");
    pipeline.requestFrame(rate);
    require(!pipeline.waitFrame(200ms), "No refinement after a recovery request");
    std::cout << "Static refinement: stale tickets, pressure, repeated pixels, two quiet seconds, preemption and recovery passed.\n";
}

void checkOverlappingTickets()
{
    constexpr DisplayResolution size{640, 360};
    std::counting_semaphore<8> output{0};
    CapturePipeline pipeline({.encoder = {.frameRate = 90, .bitrateBps = 4'000'000,
        .preference = EncoderPreference::software}, .externallyScheduled = true,
        .outputReady = [&] { output.release(); }});
    pipeline.requestFrame({.bitrate = 4'000'000, .frameRate = 90});
    pipeline.submitBgra(size, std::vector<std::uint32_t>(size.width * size.height, 0xff203040u));
    require(output.try_acquire_for(1s), "Publish the first externally scheduled frame");
    pipeline.requestFrame({.bitrate = 4'000'000, .frameRate = 90, .budget = {.currentBps = 4'000'000}});
    pipeline.requestFrame({.bitrate = 5'000'000, .frameRate = 90, .budget = {.currentBps = 5'000'000}});
    pipeline.submitBgra(size, std::vector<std::uint32_t>(size.width * size.height, 0xff807060u));
    require(!output.try_acquire_for(50ms) && pipeline.stats().queuedFrames == 1,
        "A replacement ticket waits while the first frame is queued");
    const auto first = pipeline.waitFrame(0ms);
    require(first && first->result.isKeyFrame, "Take the first frame and release the encoder");
    require(output.try_acquire_for(1s), "Taking the first frame wakes the overlapping ticket without another request");
    const auto second = pipeline.waitFrame(0ms);
    require(second && second->appliedBudget && second->appliedBudget->currentBps == 5'000'000,
        "The next output uses the newest overlapping ticket");
    std::cout << "v2 scheduled capture: overlapping tickets retained the latest budget at 90 FPS.\n";
}

void checkAutoDrs()
{
    constexpr DisplayResolution source{640, 360}, scaled{480, 270};
    constexpr auto encoderBps = 250'000;
    CapturePipeline pipeline({.encoder = {.bitrateBps = encoderBps, .preference = EncoderPreference::software},
        .allowDynamicResolution = true, .enableRoi = true, .externallyScheduled = true, .enableAutoDrs = true});
    std::vector<std::uint32_t> pixels(source.width * source.height);
    const auto start = std::chrono::steady_clock::now();
    unsigned frameIndex = 0;
    while (pipeline.stats().drsTier == 0 && std::chrono::steady_clock::now() - start < 5s) {
        const auto nextSourceAt = std::chrono::steady_clock::now() + 33ms;
        std::ranges::fill(pixels, ++frameIndex % 2 ? 0xff101010u : 0xffeeeeeeu);
        pipeline.submitBgra(source, pixels);
        pipeline.requestFrame({.bitrate = encoderBps});
        require(pipeline.waitFrame(1s).has_value(), "Encode active desktop while testing automatic DRS");
        if (pipeline.stats().drsTier == 0) std::this_thread::sleep_until(nextSourceAt);
    }
    const auto downDelay = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    require(pipeline.stats().drsTier == 1 && downDelay >= 1s && downDelay < 2s,
        "Continuous low-BPP motion takes one second to automatically drop one DRS tier");
    pipeline.requestFrame({.bitrate = encoderBps});
    const auto down = pipeline.waitFrame(3s);
    require(down && down->sourceSize == source && down->encodedSize == scaled && down->result.isKeyFrame,
        "DRS produces a scaled IDR with native source metadata");
    const auto stoppedAt = std::chrono::steady_clock::now();
    const auto before = pipeline.stats().preprocessed;
    const auto deadline = stoppedAt + 1s;
    while (pipeline.stats().drsTier && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(5ms);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - stoppedAt);
    require(pipeline.stats().drsTier == 0 && elapsed >= 350ms && elapsed < 500ms,
        "Static capture returns to Tier 0 around 400 ms even without a pending encode ticket");
    // The DRS decision can become visible before the capture thread publishes the new surface.
    const auto preparedDeadline = std::chrono::steady_clock::now() + 1s;
    while (pipeline.stats().preprocessed == before && std::chrono::steady_clock::now() < preparedDeadline)
        std::this_thread::sleep_for(2ms);
    pipeline.requestFrame({.bitrate = encoderBps});
    const auto up = pipeline.waitFrame(3s);
    require(up && up->sourceSize == source && up->encodedSize == source && up->result.isKeyFrame
        && up->fullFrameDirty && pipeline.stats().preprocessed > before,
        "Static DRS wake reruns GPU preprocessing from the retained BGRA and produces a native IDR");
    std::cout << "v2 GPU auto DRS: 640x360 -> 480x270 -> 640x360; down " << downDelay.count() << " ms, still wake " << elapsed.count() << " ms.\n";
}
}

void checkV2CapturePipeline()
{
    constexpr DisplayResolution size{640, 360};
    constexpr DisplayResolution scaled{320, 180};
    constexpr std::uint32_t gray = 0xff808080;
    CapturePipeline pipeline({.encoder = {.bitrateBps = 4'000'000, .preference = EncoderPreference::software},
        .allowDynamicResolution = true});
    auto decoder = makeSoftwareDecoder(VideoCodec::h264);
    require(static_cast<bool>(decoder), "Open the independent software decoder");
    std::vector<std::uint32_t> pixels(size.width * size.height, gray);
    std::uint32_t frameId = 0;

    const auto waitStats = [&](auto predicate, const char* message) {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline) {
            if (predicate(pipeline.stats())) return;
            std::this_thread::sleep_for(1ms);
        }
        require(false, message);
    };
    const auto submit = [&] {
        const auto count = pipeline.stats().preprocessed;
        pipeline.submitBgra(size, pixels);
        waitStats([&](auto stats) { return stats.preprocessed > count; }, "Offscreen source reaches GPU preprocessing");
    };
    const auto decode = [&](const PipelineEncodedFrame& frame, DisplayResolution output, bool key) {
        const auto payload = frame.payload();
        require(frame.sourceSize == size && frame.encodedSize == output && frame.result.isKeyFrame == key,
            "Encoded dimensions, source metadata and IDR cadence");
        require(frame.header().size() == 24 && payload.data() == frame.slab.get() + 24
            && std::ranges::all_of(frame.header(), [](auto b) { return b == std::byte{}; }) && payload.size() > 8
            && payload[0] == std::byte{} && payload[1] == std::byte{}
            && (payload[2] == std::byte{1} || (payload[2] == std::byte{} && payload[3] == std::byte{1})),
            "Frame slab retains +24 B header and contains Annex B at the payload offset");
        require(decoder->decodePacket(payload, {++frameId, size.width, size.height, output.width, output.height, key}),
            "Decode every queued H.264 access unit");
        const auto presented = decoder->presentLatest(size.width, size.height);
        require(presented.width == output.width && presented.height == output.height && presented.pixels,
            "Present the decoded offline picture at its encoded dimensions");
    };
    const auto take = [&] {
        auto frame = pipeline.waitFrame(3s);
        require(frame.has_value(), "Wait for frameReadyEvent and take queued frame");
        return std::move(*frame);
    };
    const auto paint = [&](int x, int y, std::uint32_t pixel) {
        for (int row = y; row < y + 8; ++row)
            std::fill_n(pixels.begin() + row * size.width + x, 8, pixel);
    };

    submit();
    waitStats([](auto stats) { return stats.queuedFrames == 1; }, "First IDR is queued");
    paint(2, 2, 0xffffffffu);
    submit();
    waitStats([](auto stats) { return stats.queuedFrames == 2; }, "Queue contains two encoded frames");

    paint(18, 2, 0xffff0000u);
    submit();
    paint(34, 2, 0xff0000ffu);
    submit();
    require(pipeline.stats().queuedFrames == 2 && pipeline.stats().overwritten >= 1,
        "Full SPSC queue blocks encode and LatestSlot overwrites");
    pipeline.setPendingMs(25);
    const auto first = take();
    decode(first, size, true);
    decode(take(), size, false);
    require(!pipeline.waitFrame(50ms) && pipeline.stats().pendingMs == 25,
        "Pending send time keeps encode asleep after the queue drains");
    pipeline.setPendingMs(0);
    const auto unionFrame = take();
    require(!unionFrame.fullFrameDirty && unionFrame.dirtyBlocks == 2,
        "Latest frame carries the exact dirty union across a skipped capture");
    decode(unionFrame, size, false);

    pipeline.setAllowEncodeSkipping(false);
    pipeline.setPendingMs(100);
    const auto replaced = pipeline.stats().overwritten;
    paint(50, 2, 0xff00ff00u);
    submit();
    paint(66, 2, 0xffffffffu);
    pipeline.submitBgra(size, pixels);
    require(!pipeline.waitFrame(50ms) && pipeline.stats().overwritten == replaced,
        "Keep a pending frame while the sender is busy");
    pipeline.setPendingMs(0);
    for (int i = 0; i < 2; ++i) {
        const auto frame = take();
        require(!frame.timing.replaced && frame.dirtyBlocks == 1, "Encode each change in a separate picture");
        decode(frame, size, false);
    }
    pipeline.setPendingMs(100);
    paint(82, 2, 0xff880000u);
    submit();
    paint(98, 2, 0xff008800u);
    pipeline.submitBgra(size, pixels);
    require(!pipeline.waitFrame(50ms), "Backpressure holds the next change until skipping is restored");
    pipeline.setAllowEncodeSkipping(true);
    waitStats([&](auto stats) { return stats.overwritten > replaced; }, "Re-enable replacement without a new ticket");
    pipeline.setPendingMs(0);
    const auto source = take();
    decode(source, size, false);

    pipeline.setEncodedSize(scaled);
    const auto down = take();
    require(down.fullFrameDirty, "DRS switch marks the first smaller frame fully dirty");
    decode(down, scaled, true);
    waitStats([](auto stats) { return stats.staticTicks >= 1; }, "25 ms idle tick while DRS is active");
    const auto up = take();
    require(up.fullFrameDirty, "The retained offscreen source drives an idle native-size refresh");
    require(down.timing.acquired == source.timing.acquired && up.timing.acquired == source.timing.acquired,
            "Scaling or restoring the same texture preserves its original acquisition time");
    decode(up, size, true);

    const auto nativeTicks = pipeline.stats().staticTicks;
    require(!pipeline.waitFrame(150ms) && pipeline.stats().staticTicks == nativeTicks,
        "Disabled refinement leaves the native capture timer asleep");

    CapturePipeline roiPipeline({.encoder = {.bitrateBps = 12'000'000, .preference = EncoderPreference::software},
        .enableRoi = true});
    const auto takeRoi = [&] {
        auto frame = roiPipeline.waitFrame(3s);
        require(frame.has_value(), "Wait for ROI pipeline picture");
        return std::move(*frame);
    };
    const auto submitRoi = [&] {
        roiPipeline.submitBgra(size, pixels);
        return takeRoi();
    };
    require(submitRoi().result.isKeyFrame, "ROI stream starts with IDR");
    require(!roiPipeline.stats().refinementPending, "Initial IDR schedules no refinement");

    paint(50, 50, 0xff10f010);
    const auto changedAt = std::chrono::steady_clock::now();
    const auto changed = submitRoi();
    require(changed.timing.gpu.copyUs == 0 && changed.timing.gpu.shaderUs >= 0
        && changed.timing.gpu.stageUs >= 0 && changed.timing.gpu.totalUs >= changed.timing.gpu.shaderUs,
        "Read GPU timestamps for comparison and staging without a desktop copy");
    require(changed.dirtyBlocks == 1 && changed.result.roiAttached, "Local dirty block gets a mixed ROI map");
    const auto preprocessCount = roiPipeline.stats().preprocessed;
    const auto idleTicks = roiPipeline.stats().staticTicks;
    require(!roiPipeline.waitFrame(150ms) && !roiPipeline.stats().refinementPending
        && roiPipeline.stats().staticTicks == idleTicks && roiPipeline.stats().preprocessed == preprocessCount,
        "Local motion followed by 150 ms idle schedules no capture or encoded frame");
    const auto idleMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - changedAt);

    bool light = false;
    const auto fullMotion = [&] {
        light = !light;
        std::ranges::fill(pixels, light ? 0xffffffffu : 0xff101010u);
        return submitRoi();
    };
    for (int i = 0; i < 5; ++i) fullMotion();
    const auto bypassAt = std::chrono::steady_clock::now();
    require(roiPipeline.stats().roiBypassed, "Five full-motion captures enter ROI bypass");
    const auto bypassed = fullMotion();
    require(!bypassed.result.roiAttached && !bypassed.dirtyBlocks && !bypassed.timing.compared
        && bypassed.timing.bypassed && !bypassed.timing.roiBuilt && !bypassed.timing.dirtyRead.count()
        && !bypassed.timing.readLock.count() && !bypassed.timing.roiBuild.count(), "Bypassed capture skips bitmap readback and ROI attachment");
    while (std::chrono::steady_clock::now() - bypassAt < 130ms) {
        std::this_thread::sleep_for(6ms);
        fullMotion();
    }
    require(roiPipeline.stats().roiBypassed && roiPipeline.stats().roiProbes == 0,
        "Continuous motion keeps regular captures in bypass before 200 ms");
    while (roiPipeline.stats().roiBypassed && std::chrono::steady_clock::now() - bypassAt < 1s) {
        std::this_thread::sleep_for(6ms);
        paint(50, 50, (pixels[50 * size.width + 50] == 0xff00ff00u) ? 0xffff0000u : 0xff00ff00u);
        submitRoi();
    }
    require(!roiPipeline.stats().roiBypassed && roiPipeline.stats().roiProbes == 1,
        "The 200 ms probe compares against the preceding capture and exits after local motion");
    require(!roiPipeline.stats().refinementPending, "No pending refinement after bypass exit");
    const auto recoveryPreprocessCount = roiPipeline.stats().preprocessed;
    roiPipeline.requestRecovery({});
    const auto recovery = takeRoi();
    require(recovery.timing.gpu.totalUs == -1 && recovery.timing.gpu.shaderUs == -1
        && recovery.timing.gpu.input == DxgiInput::none && !recovery.timing.gpu.splitFence,
        "Reused NV12 has no new GPU timestamps or DXGI release");
    require(recovery.timing.reused && !recovery.timing.compared && !recovery.timing.submit.count()
        && !recovery.timing.fenceWait.count() && !recovery.timing.dirtyRead.count(),
        "A reused surface carries no new GPU or readback work");
    require(recovery.result.isKeyFrame && recovery.sourceGapMs == 0
        && roiPipeline.stats().preprocessed == recoveryPreprocessCount, "Static hard recovery requests an IDR without a source gap");
    std::cout << "v2 ROI: 0 idle frames in " << idleMs.count() << " ms, 200 ms bypass probe, static IDR sourceGap="
        << recovery.sourceGapMs << " ms.\n";
    std::cout << "Offline capture/encode/decode, two-frame backpressure, slab offset and static wake checks passed.\n";
    checkSoftwareFallback();
    checkRateAndResolution(VideoCodec::hevc);
    checkRateAndResolution(VideoCodec::av1);
    checkFrameRateAndDirtyBudget();
    checkScheduledOutput();
    checkStaticRefinement();
    checkOverlappingTickets();
    checkAutoDrs();
}
}
