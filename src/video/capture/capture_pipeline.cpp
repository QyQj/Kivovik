module;
#include <windows.h>
#include <avrt.h>
#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <winrt/base.h>

module kivovik.video;
import std;
import :capture_gpu;
import :capture_apartment;
import :capture_source;
import :dxgi_pipeline_source;
import :wgc_pipeline_source;
import :encode_stage;
import :graphics_capture;
import :gpu_nv12_fused;
import :surface_pool;
import :preprocess_readback;

namespace kivovik {
using namespace std::chrono_literals;

static DuplicationTarget captureTargetFor(const CapturePipelineOptions& options, HMONITOR monitor)
{
    if (!options.offscreenAdapterLuid)
        return options.desktopSource == CaptureBackend::dxgi ? duplicationTarget(monitor) : DuplicationTarget{};
    if (options.desktopSource)
        throw std::invalid_argument("Cannot override the adapter for a desktop source");
    winrt::com_ptr<IDXGIFactory4> factory;
    winrt::check_hresult(CreateDXGIFactory1(__uuidof(IDXGIFactory4), factory.put_void()));
    DuplicationTarget target;
    winrt::check_hresult(factory->EnumAdapterByLuid(std::bit_cast<LUID>(*options.offscreenAdapterLuid),
        __uuidof(IDXGIAdapter1), target.adapter.put_void()));
    return target;
}

struct CapturePipeline::Impl {
    explicit Impl(CapturePipelineOptions options)
        : options_(std::move(options)),
          monitor_(options_.desktopSource ? MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY) : nullptr),
          target_(captureTargetFor(options_, monitor_)),
          gpu_(target_.adapter.get()), shader_(gpu_, fullChroma(), options_.encoder.regionalChroma),
          wake_(std::make_shared<winrt::handle>(CreateEventW(nullptr, FALSE, FALSE, nullptr))),
          encode_(gpu_, options_, wake_->get())
    {
        if (options_.encoder.regionalChroma && !options_.encoder.pairedChroma)
            throw std::invalid_argument("Regional chroma requires a paired encoder");
        if (fullChroma() && (options_.encoder.preference != EncoderPreference::hardware
            || (options_.encoder.native444 && (options_.encoder.pairedChroma || options_.encoder.codec == VideoCodec::h264))))
            throw std::invalid_argument("Invalid 4:4:4 hardware pipeline settings");
        winrt::check_bool(static_cast<bool>(*wake_));
        if (options_.desktopSource == CaptureBackend::dxgi && !target_.output)
            throw std::runtime_error("DXGI duplication is unavailable for the primary display");
        encodeThread_ = std::jthread([this](std::stop_token stop) {
            const std::stop_callback notify(stop, [this] { encode_.stop(); });
            runStage("encode", [&] { encode_.run(); });
        });
        captureThread_ = std::jthread([this](std::stop_token stop) {
            const std::stop_callback notify(stop, [this] { encode_.stop(); SetEvent(wake_->get()); });
            runStage("capture/preprocess", [&] { capture(stop); });
        });
    }

    void submit(DisplayResolution size, std::vector<std::uint32_t> pixels,
        std::optional<std::uint64_t> gpuSequence = {})
    {
        if (options_.desktopSource || !validVideoSize(size.width, size.height)
            || gpuSequence.has_value() != static_cast<bool>(options_.drawOffscreen)
            || (!gpuSequence && pixels.size() != static_cast<std::size_t>(size.width) * size.height))
            throw std::invalid_argument("Invalid frame for the configured offscreen capture source");
        {
            std::scoped_lock lock(sourceMutex_);
            const auto sourceTime = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch());
            if (!pendingSource_) encode_.sourceQueued();
            pendingSource_ = OffscreenFrame{size, std::move(pixels), gpuSequence,
                pendingSource_ ? std::nullopt : std::optional(sourceTime)};
        }
        SetEvent(wake_->get());
    }

    void setSize(DisplayResolution size)
    {
        if (options_.enableAutoDrs)
            throw std::logic_error("Manual encoding dimensions require automatic DRS to be disabled");
        if (size != DisplayResolution{} && (!options_.allowDynamicResolution || !validVideoSize(size.width, size.height)))
            throw std::invalid_argument("Expected valid DRS dimensions with dynamic resolution enabled");
        {
            std::scoped_lock lock(sourceMutex_);
            requestedSize_ = size;
            ++sizeRevision_;
        }
        SetEvent(wake_->get());
    }

    void setFrameRate(int frameRate)
    {
        if (frameRate < minDesktopFrameRate || frameRate > maxDesktopFrameRate)
            throw std::invalid_argument("Capture pipeline frame rate is outside the supported range");
        {
            std::scoped_lock lock(sourceMutex_);
            frameRate_.store(frameRate);
            encode_.setFrameRate(frameRate);
        }
        SetEvent(wake_->get());
    }

    bool restoreLocalCursor()
    {
        if (!target_.output || !options_.authorizeDxgi) return false;
        localCursor_ = true;
        SetEvent(wake_->get());
        return true;
    }

    EncodeStage& output() { return encode_; }
    const EncodeStage& output() const { return encode_; }

private:
    using Clock = std::chrono::steady_clock;
    struct OffscreenFrame {
        DisplayResolution size;
        std::vector<std::uint32_t> pixels;
        std::optional<std::uint64_t> gpuSequence;
        std::optional<std::chrono::microseconds> sourceTime;
    };

    template<class Run>
    void runStage(std::string_view stage, Run run)
    {
        try {
            run();
        } catch (const winrt::hresult_error& error) {
            encode_.fail(std::make_exception_ptr(std::runtime_error(
                std::format("D3D11 {} HRESULT 0x{:08x}", stage, static_cast<std::uint32_t>(error.code().value)))));
            requestCaptureStop();
        } catch (...) {
            encode_.fail(std::current_exception());
            requestCaptureStop();
        }
    }

    void requestCaptureStop()
    {
        failed_.store(true);
        SetEvent(wake_->get());
    }

    void capture(std::stop_token stop)
    {
        winrt::check_bool(SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST));
        DWORD taskIndex = 0;
        const auto mmcss = AvSetMmThreadCharacteristicsW(L"Games", &taskIndex);
        const std::unique_ptr<void, decltype(&AvRevertMmThreadCharacteristics)> scheduling(
            mmcss, AvRevertMmThreadCharacteristics);

        const bool isWgc = options_.desktopSource == CaptureBackend::wgc;
        std::optional<CaptureApartment> apartment;
        if (isWgc) apartment.emplace();
        std::optional<WgcPipelineSource> wgc;
        std::optional<DxgiPipelineSource> dxgi;
        if (isWgc) wgc.emplace(gpu_, monitor_, options_.localCursor, wake_);

        try {
            captureLoop(stop, wgc, dxgi);
        } catch (...) {
            // Keep the last native frame alive until queued reads have finished.
            gpu_.wait(sourceFence_);
            throw;
        }
        gpu_.wait(sourceFence_);
    }

    void captureLoop(std::stop_token stop, std::optional<WgcPipelineSource>& wgc,
        std::optional<DxgiPipelineSource>& dxgi)
    {
        std::optional<CaptureSourceFrame> retained;
        auto lastSourceAt = Clock::now();
        auto nextTick = Clock::time_point::max();
        bool checkedIdleMotion = false;
        std::optional<Clock::time_point> lostAt;
        bool localCursor = options_.localCursor;
        std::uint64_t appliedRevision = 0;
        DisplayResolution desiredSize;
        bool lowestTier = false;
        while (!stop.stop_requested() && !failed_.load()) {
            // A timeout between normal source frames at 15–30 FPS is not a stop in motion.
            const auto idleDelay = std::max(50ms, std::chrono::ceil<std::chrono::milliseconds>(
                std::chrono::duration<double>(1.5 / frameRate_.load())));
            std::optional<CaptureSourceFrame> next;
            std::optional<OffscreenFrame> pending;
            std::optional<std::chrono::microseconds> sourceTime;
            {
                std::scoped_lock lock(sourceMutex_);
                if (appliedRevision != sizeRevision_) {
                    desiredSize = requestedSize_;
                    appliedRevision = sizeRevision_;
                    lastSourceAt = Clock::now();
                }
                pending = std::exchange(pendingSource_, {});
            }
            if (pending) {
                sourceTime = pending->sourceTime;
                if (pending->gpuSequence) {
                    gpu_.wait(sourceFence_);
                    auto texture = retained && retained->size == pending->size ? retained->texture
                        : createBgraTexture(gpu_, pending->size, {}, D3D11_BIND_RENDER_TARGET);
                    options_.drawOffscreen(texture.get(), *pending->gpuSequence);
                    next = CaptureSourceFrame{std::move(texture), pending->size};
                } else {
                    next = CaptureSourceFrame{createBgraTexture(gpu_, pending->size, pending->pixels), pending->size};
                }
            }

            if (wgc) {
                next = wgc->acquire(sourceFence_);
                if (next) sourceTime = wgc->sourceTime();
                if (!wgc->ownsFrame()) retained.reset();
            }
            if (target_.output) {
                try {
                    if (!localCursor && localCursor_.load()) {
                        // The unlocked desktop can restore controller-side cursor
                        // rendering without reopening the encoder or GPU device.
                        localCursor = true;
                        if (dxgi) dxgi->excludeCursor();
                        if (retained) retained->cursor = {};
                    }
                    if (!dxgi) {
                        if (options_.authorizeDxgi && !options_.authorizeDxgi()) {
                            const auto now = Clock::now();
                            encode_.invalidateSource();
                            if (!lostAt) lostAt = now;
                            if (now - *lostAt > 350ms) throw std::runtime_error("DXGI capture desktop unavailable");
                            winrt::check_bool(WaitForSingleObject(wake_->get(), 3) != WAIT_FAILED);
                            continue;
                        }
                        dxgi.emplace(gpu_, *target_.output.get(), localCursor,
                            options_.allowDynamicResolution && !options_.enableAutoDrs);
                        if (options_.observeDxgi) options_.observeDxgi({Clock::now()});
                    }
                    if (!dxgi->hasRetainedFrame()) retained.reset();
                    next = dxgi->acquire();
                    if (next) {
                        if (options_.authorizeDxgi && !options_.authorizeDxgi()) {
                            // No unverified image may become an encoder reference.
                            encode_.invalidateSource();
                            gpu_.wait(sourceFence_);
                            prevPreprocessedSlot_.reset();
                            retained.reset();
                            next.reset();
                            dxgi.reset();
                            continue;
                        }
                        sourceTime = dxgi->sourceTime();
                        if (sourceTime && dxgi->accumulatedFrames() && options_.observeDxgi)
                            options_.observeDxgi({next->acquiredAt, sourceTime->count(), dxgi->accumulatedFrames()});
                    }
                    lostAt.reset();
                } catch (const winrt::hresult_error& error) {
                    const auto hr = error.code().value;
                    const auto now = Clock::now();
                    if (!lostAt && options_.observeDxgi) options_.observeDxgi({now, 0, 0, hr});
                    // A desktop switch can invalidate just the duplication. Drain GPU reads
                    // before releasing its texture. Leave the encoder and its references alive.
                    const bool changingDesktop = options_.authorizeDxgi && hr == E_ACCESSDENIED;
                    const bool reopening = !dxgi && lostAt && (hr == E_ACCESSDENIED
                        || hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE || hr == DXGI_ERROR_UNSUPPORTED);
                    if (hr != DXGI_ERROR_ACCESS_LOST && !changingDesktop && !reopening) throw;
                    if (!lostAt) lostAt = now;
                    if (now - *lostAt > 350ms || FAILED(gpu_.device().GetDeviceRemovedReason())) throw;
                    encode_.invalidateSource();
                    gpu_.wait(sourceFence_);
                    // Pending color may have been invalidated before duplication was lost.
                    // Compare only after publishing a complete replacement desktop.
                    prevPreprocessedSlot_.reset();
                    retained.reset();
                    dxgi.reset();
                    winrt::check_bool(WaitForSingleObject(wake_->get(), 4) != WAIT_FAILED);
                    continue;
                }
            }
            const auto now = Clock::now();
            if (next) {
                if (!pending) encode_.sourceQueued();
                if (options_.enableAutoDrs && now - lastSourceAt >= idleDelay)
                    encode_.observeDrsIdle(now);
                retained = std::move(next);
                lastSourceAt = now;
                checkedIdleMotion = false;
            }
            // A native DXGI frame may already be released when DRS asks to scale down.
            // Track idle recovery without touching it. The next live update supplies the scaled input.
            const auto nativeSize = retained ? retained->size : (dxgi ? sourceSize_ : DisplayResolution{});
            if (nativeSize != DisplayResolution{} && options_.enableAutoDrs)
                std::tie(desiredSize, lowestTier) = encode_.drsTarget(nativeSize, now);
            const bool scaled = nativeSize != DisplayResolution{} && desiredSize != DisplayResolution{}
                && desiredSize != nativeSize;
            if (scaled) {
                if (next || nextTick == Clock::time_point::max()) nextTick = now + 25ms;
                if (now >= nextTick) {
                    if (retained && encode_.roiBypassed() && !checkedIdleMotion && prevPreprocessedSlot_
                        && (!options_.enableAutoDrs || desiredSize == size_)) {
                        prepare(*retained, size_, now, false, lowestTier, {}, 0, true);
                        checkedIdleMotion = true;
                    }
                    encode_.idleTick();
                    nextTick = now + 25ms;
                    if (options_.enableAutoDrs && now - lastSourceAt >= idleDelay) {
                        // Once the source is confirmed idle, count from its last update.
                        encode_.observeDrsIdle(now, lastSourceAt + Clock::duration{1});
                        std::tie(desiredSize, lowestTier) = encode_.drsTarget(nativeSize, now);
                        if (desiredSize == nativeSize)
                            nextTick = Clock::time_point::max();
                    } else if (!options_.enableAutoDrs && now - lastSourceAt >= 400ms) {
                        desiredSize = {};
                    }
                }
            } else {
                nextTick = Clock::time_point::max();
            }
            if (retained) {
                const auto native = retained->size;
                const auto size = desiredSize != DisplayResolution{} && desiredSize.width <= native.width
                    && desiredSize.height <= native.height ? desiredSize : native;
                if (next || size != size_) prepare(*retained, size, now, next.has_value(), lowestTier, sourceTime,
                    next && dxgi ? dxgi->accumulatedFrames() : 0, false, next && dxgi ? &*dxgi : nullptr);
            }

            const DWORD wait = nextTick == Clock::time_point::max() ? INFINITE : static_cast<DWORD>(
                std::max(0ll, std::chrono::ceil<std::chrono::milliseconds>(nextTick - Clock::now()).count()));
            if (dxgi) dxgi->waitForPoll(wake_->get(), std::min<DWORD>(wait, 1));
            else winrt::check_bool(WaitForSingleObject(wake_->get(), wait) != WAIT_FAILED);
        }
    }

    bool fullChroma() const { return options_.encoder.pairedChroma || options_.encoder.native444; }

    void prepare(CaptureSourceFrame& source, DisplayResolution size, Clock::time_point capturedAt,
        bool fromSource, bool lowestTier, std::optional<std::chrono::microseconds> sourceTime,
        unsigned accumulatedFrames, bool idleProbe = false, DxgiPipelineSource* dxgi = nullptr)
    {
        if (!surfaces_ || size != size_ || source.size != sourceSize_) {
            prevPreprocessedSlot_.reset();
            surfaces_.emplace(gpu_.device(), size, fullChroma());
            readback_ = std::make_shared<PreprocessReadback>(gpu_, size, options_.encoder.regionalChroma);
            size_ = size;
            sourceSize_ = source.size;
        }

        auto output = surfaces_->acquire();
        GpuFrameTiming gpuTiming;
        winrt::com_ptr<ID3D11Texture2D> copyFrom;
        auto sourceView = dxgi ? dxgi->prepareInput(source, size != source.size, copyFrom, gpuTiming)
                               : createBgraView(gpu_, *source.texture.get());
        encode_.publish([&](std::uint64_t pickEpoch) {
            const auto dirtyIndex = static_cast<unsigned>(pickEpoch & 1);
            const bool fullFrameDirty = !prevPreprocessedSlot_ || !options_.enableDirtyTracking;
            const bool bypassed = encode_.roiBypassed();
            const bool probe = bypassed && (idleProbe || encode_.probeDue(capturedAt));
            const bool compare = !fullFrameDirty && (!bypassed || probe);
            const bool clear = compare && (probe || !previousCompared_ || pickEpoch != previousEpoch_);
            PipelineFrameTiming timing{.acquired = source.acquiredAt,
                .sourceUs = sourceTime ? sourceTime->count() : -1, .accumulatedFrames = accumulatedFrames,
                .compared = compare, .bypassed = bypassed, .probe = probe, .gpu = gpuTiming};
            const auto lockStart = Clock::now();
            {
                std::scoped_lock lock(gpu_);
                const auto submitStart = Clock::now();
                timing.submitLock = submitStart - lockStart;
                auto& context = gpu_.context();
                auto& timer = output->timing;
                timer.begin(context, static_cast<bool>(copyFrom));
                if (copyFrom) {
                    context.CopyResource(source.texture.get(), copyFrom.get());
                    timer.copied(context);
                    dxgi->releaseAfter(gpu_.markCompletion());
                    timing.gpu.splitFence = true;
                }
                timer.dispatching(context);
                shader_.dispatch(gpu_, *sourceView.get(), source.size, size, source.cursor, *output,
                    compare ? prevPreprocessedSlot_.get() : nullptr,
                    readback_->dirtyUav(dirtyIndex), clear);
                timer.dispatched(context);
                // Direct reads and staging share the final completion. Only desktop copies signal early.
                if (compare) readback_->stageDirty(gpu_, dirtyIndex);
                timer.finish(context, compare);
                sourceFence_ = gpu_.signal();
                if (gpuTiming.input == DxgiInput::direct) dxgi->releaseAfter(sourceFence_);
                timing.submit = Clock::now() - submitStart;
            }
            timing.prepared = Clock::now();
            previousCompared_ = compare;
            prevPreprocessedSlot_ = output;
            previousEpoch_ = pickEpoch;
            return EncodeStage::PreparedFrame{std::move(output), readback_, source.size, size, sourceFence_,
                dirtyIndex, fullFrameDirty, fullFrameDirty || compare, probe, capturedAt, bypassed, fromSource, lowestTier,
                accumulatedFrames > 1 ? std::nullopt : sourceTime,
                timing};
        });
    }

    // Device and GPU objects outlive both threads. Member declarations set destruction order.
    CapturePipelineOptions options_;
    std::atomic<int> frameRate_{options_.encoder.frameRate};
    std::atomic_bool localCursor_{options_.localCursor};
    HMONITOR monitor_;
    DuplicationTarget target_;
    CaptureGpu gpu_;
    GpuNv12Fused shader_;
    std::shared_ptr<winrt::handle> wake_;
    EncodeStage encode_;
    std::atomic<bool> failed_ = false;
    std::mutex sourceMutex_;
    std::optional<OffscreenFrame> pendingSource_;
    DisplayResolution requestedSize_;
    std::uint64_t sizeRevision_ = 0;

    std::optional<SurfacePool> surfaces_;
    std::shared_ptr<PreprocessedSurface> prevPreprocessedSlot_;
    std::shared_ptr<PreprocessReadback> readback_;
    DisplayResolution size_;
    DisplayResolution sourceSize_;
    std::uint64_t sourceFence_ = 0;
    std::uint64_t previousEpoch_ = 0;
    bool previousCompared_ = false;

    std::jthread encodeThread_;
    std::jthread captureThread_;
};

CapturePipeline::CapturePipeline(CapturePipelineOptions options)
{
    if (options.encoder.frameRate < minDesktopFrameRate || options.encoder.frameRate > maxDesktopFrameRate)
        throw std::invalid_argument("Capture pipeline frame rate is outside the supported range");
    try {
        impl_ = std::make_unique<Impl>(std::move(options));
    } catch (const winrt::hresult_error& error) {
        throw std::runtime_error(std::format("Cannot initialize D3D11 capture pipeline (HRESULT 0x{:08x})",
            static_cast<std::uint32_t>(error.code().value)));
    }
}

CapturePipeline::~CapturePipeline() = default;

void CapturePipeline::submitBgra(DisplayResolution size, std::vector<std::uint32_t> pixels)
{
    impl_->submit(size, std::move(pixels));
}

void CapturePipeline::submitGpuFrame(DisplayResolution size, std::uint64_t sequence)
{
    impl_->submit(size, {}, sequence);
}

bool CapturePipeline::restoreLocalCursor() { return impl_->restoreLocalCursor(); }
void CapturePipeline::setEncodedSize(DisplayResolution size) { impl_->setSize(size); }
void CapturePipeline::setFrameRate(int frameRate) { impl_->setFrameRate(frameRate); }
void CapturePipeline::setAllowEncodeSkipping(bool allow) { impl_->output().setAllowEncodeSkipping(allow); }

void CapturePipeline::setPendingMs(double pendingMs)
{
    if (!std::isfinite(pendingMs) || pendingMs < 0)
        throw std::invalid_argument("Pending send time must be finite and non-negative");
    impl_->output().setPendingMs(pendingMs);
}

void CapturePipeline::setEncoderRate(std::uint32_t targetBitrateBps, std::uint8_t minQp)
{
    impl_->output().setRate(targetBitrateBps, minQp);
}

void CapturePipeline::requestReference(ReferenceMode mode, std::uint8_t ltrSlot) { impl_->output().requestReference(mode, ltrSlot); }

void CapturePipeline::requestRecovery(VideoRecovery recovery) { impl_->output().requestRecovery(recovery); }
void CapturePipeline::requestFrame(const VideoCaptureRate& rate) { impl_->output().requestFrame(rate); }

CapturePipelineStats CapturePipeline::stats() const { return impl_->output().stats(); }

std::optional<PipelineEncodedFrame> CapturePipeline::waitFrame(std::chrono::milliseconds timeout)
{
    return impl_->output().waitFrame(timeout);
}
}
