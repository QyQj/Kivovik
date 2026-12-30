module;
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <winrt/base.h>

module kivovik.video:encode_stage;
import std;
import kivovik.video;
import :capture_gpu;
import :chroma_updates;
import :region_quality;
import :refinement_policy;
import :surface_pool;
import :preprocess_readback;
import :frame_slab_pool;
import :encoded_frame_queue;
import :ltr_tracker;
import :encoding_session;
import :roi_refiner;
import :drs_controller;

namespace kivovik {
class EncodeStage {
    enum class Work { source, reuse, refine };
public:
    using Clock = RoiRefiner::Clock;

    struct PreparedFrame {
        std::shared_ptr<PreprocessedSurface> surface;
        std::shared_ptr<PreprocessReadback> readback;
        DisplayResolution sourceSize;
        DisplayResolution size;
        std::uint64_t fence = 0;
        unsigned dirtyIndex = 0;
        bool fullFrameDirty = false;
        bool dirtyMeasured = false;
        bool roiProbe = false;
        Clock::time_point capturedAt;
        bool roiBypassed = false;
        bool fromSource = false;
        bool drsAtLowestTier = false;
        std::optional<std::chrono::microseconds> sourceTime;
        PipelineFrameTiming timing;
    };

    EncodeStage(CaptureGpu& gpu, const CapturePipelineOptions& options, HANDLE captureWake)
        : gpu_(gpu), config_(options.encoder), encoder_(options),
          wake_(std::make_shared<winrt::handle>(CreateEventW(nullptr, FALSE, FALSE, nullptr))), slabs_(wake_),
          allowEncodeSkipping_(options.allowEncodeSkipping), captureWake_(captureWake), enableRoi_(options.enableRoi), enableAutoDrs_(options.enableAutoDrs),
          externallyScheduled_(options.externallyScheduled), outputReady_(options.outputReady)
    {
        winrt::check_bool(static_cast<bool>(*wake_));
        winrt::com_ptr<IDXGIDevice> dxgi;
        winrt::check_hresult(gpu.device().QueryInterface(__uuidof(IDXGIDevice), dxgi.put_void()));
        winrt::com_ptr<IDXGIAdapter> adapter;
        winrt::check_hresult(dxgi->GetAdapter(adapter.put()));
        DXGI_ADAPTER_DESC description{};
        winrt::check_hresult(adapter->GetDesc(&description));
        if (options.offscreenAdapterLuid && *options.offscreenAdapterLuid != std::bit_cast<std::uint64_t>(description.AdapterLuid))
            throw std::runtime_error("D3D11 encoder device does not match the selected adapter");
        config_.adapterVendorId = description.VendorId;
        if (options.enableDirtyTracking && (!config_.pairedChroma || config_.regionalChroma)) {
            qualityMode_ = options.refinement;
            config_.regionalWeights = requestRegionalWeights(config_, qualityMode_);
        }
        config_.nativeD3d11Device = &gpu.device();
    }

    void setAllowEncodeSkipping(bool allow)
    {
        {
            std::scoped_lock lock(mailbox_);
            allowEncodeSkipping_ = allow;
        }
        if (allow) slotAvailable_.notify_one();
    }

    // A retained surface is already obsolete while its replacement is being
    // uploaded. Offscreen producers can have one pending and one in preparation.
    void sourceQueued() { ++preparingSources_; }

    // Epoch selection, submission, and publication are one transaction.
    template<class Prepare>
    void publish(Prepare prepare)
    {
        {
            std::unique_lock lock(mailbox_);
            slotAvailable_.wait(lock, [this] { return !latest_ || allowEncodeSkipping_ || stopped_.load(); });
            if (stopped_.load()) return;
            auto frame = prepare(pickEpoch_);
            if (latest_) {
                if (frame.size == latest_->size && !frame.roiProbe)
                    frame.fullFrameDirty |= latest_->fullFrameDirty || (!roiBypassed() && !latest_->dirtyMeasured);
                if (latest_->fromSource) frame.sourceTime.reset();
                frame.timing.replaced = latest_->timing.replaced + 1;
                ++overwritten_;
            }
            if (frame.fromSource) --preparingSources_;
            latest_ = std::move(frame);
            ++preprocessed_;
        }
        notify();
    }

    void idleTick() { ++staticTicks_; }
    void invalidateSource()
    {
        {
            std::scoped_lock lock(mailbox_);
            lostSource_ = true;
            latest_.reset();
        }
        notify();
    }

    std::pair<DisplayResolution, bool> drsTarget(DisplayResolution source, Clock::time_point at)
    {
        std::scoped_lock lock(drsMutex_);
        if (source != drs_.sourceSize()) drs_.reset(source, at);
        return {drs_.currentSize(), drs_.atLowestTier()};
    }

    void observeDrsIdle(Clock::time_point at, std::optional<Clock::time_point> idleSince = {})
    {
        std::scoped_lock lock(drsMutex_);
        if (idleSince) drs_.observeIdle(*idleSince);
        drs_.observeIdle(at);
    }

    bool roiBypassed() const { return roiBypassed_.load(); }
    bool probeDue(Clock::time_point now) const { return roiBypassed() && now >= nextProbe_.load(); }

    void setRate(std::uint32_t bitrate, std::uint8_t minQp)
    {
        if ((bitrate && (bitrate < minEncoderBitrate || bitrate > maxVideoBitrate)) || minQp > 51)
            throw std::invalid_argument("Capture pipeline encoding rate is outside the supported range");
        std::scoped_lock lock(parameters_);
        params_.targetBitrateBps = bitrate;
        params_.minQp = minQp;
    }

    void setFrameRate(int frameRate)
    {
        {
            std::scoped_lock lock(parameters_);
            requestedFrameRate_ = frameRate;
            activeFrameRate_.store(frameRate);
        }
        notify();
    }

    void requestReference(ReferenceMode mode, std::uint8_t slot)
    {
        {
            std::scoped_lock lock(parameters_);
            if (params_.refMode != ReferenceMode::ForceKeyFrame) {
                params_.refMode = mode;
                params_.ltrSlot = slot;
            }
        }
        notify();
    }

    void requestRecovery(VideoRecovery recovery)
    {
        {
            std::scoped_lock lock(parameters_);
            if (recovery_ && (recovery_ == recovery || (recovery_->requiresIdr() && !recovery.requiresIdr()))) return;
            // An access unit already committed to this ticket advances the upcoming transport ID.
            if (recovery.ltrDistance + int(ticketInFlight_) > maxH264LtrRecoveryDistance) recovery.confirmedLtr = {};
            recovery_ = recovery;
        }
        notify();
    }

    void requestFrame(const VideoCaptureRate& rate)
    {
        bool wake = false;
        {
            std::scoped_lock lock(parameters_);
            const auto oldPendingMs = pendingMs_.exchange(rate.pendingMs);
            const auto threshold = 1'200.0 / activeFrameRate_.load();
            wake = !ticketInFlight_ && (!ticket_ || (oldPendingMs > threshold && rate.pendingMs <= threshold));
            ticketUpdated_ = Clock::now();
            wake |= !ticketInFlight_ && ticketUpdated_ >= quality_.idleDeadline();
            if (!ticket_) requestedAt_ = ticketUpdated_;
            ticket_ = rate;
            ticket_->outputReady = {};
        }
        if (wake) notify();
    }

    void setPendingMs(double value)
    {
        pendingMs_.store(value);
        notify();
    }

    CapturePipelineStats stats() const
    {
        std::scoped_lock lock(drsMutex_);
        return {preprocessed_.load(), overwritten_.load(), staticTicks_.load(), frames_.size(), pendingMs_.load(),
            roiBypassed(), quality_.pending(), roiProbes_.load(), drs_.tier(),
            enableAutoDrs_ && drs_.sourceSize() != DisplayResolution{} && drs_.atLowestTier()};
    }

    void notify() { SetEvent(wake_->get()); }

    void stop()
    {
        {
            std::scoped_lock lock(mailbox_);
            stopped_.store(true);
        }
        slotAvailable_.notify_one();
        notify();
        frames_.wakeReader();
    }

    void fail(std::exception_ptr error)
    {
        {
            std::scoped_lock lock(errorMutex_);
            if (!error_) error_ = std::move(error);
        }
        stop();
    }

    std::optional<PipelineEncodedFrame> waitFrame(std::chrono::milliseconds timeout)
    {
        using Clock = std::chrono::steady_clock;
        const auto deadline = Clock::now() + timeout;
        for (;;) {
            if (auto frame = frames_.pop()) {
                if (externallyScheduled_) {
                    std::scoped_lock lock(parameters_);
                    ticketInFlight_ = false;
                }
                notify();
                return frame;
            }
            if (stopped_.load()) {
                std::scoped_lock lock(errorMutex_);
                if (error_) std::rethrow_exception(error_);
                return {};
            }
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
            if (remaining.count() <= 0) return {};
            frames_.wait(static_cast<DWORD>(std::min<std::int64_t>(remaining.count(), INFINITE - 1)));
        }
    }

    void run()
    {
        winrt::check_bool(SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST));
        while (!stopped_.load()) {
            DWORD timeout = INFINITE;
            if (lostSource_.exchange(false)) {
                lastEncoded_.reset();
                lastChangedSourceTime_.reset();
                quality_.reset();
                chroma_.reset();
            }
            if (frames_.size() < EncodedFrameQueue::capacity && slabs_.available()
                && (!externallyScheduled_ || (frames_.size() == 0 && canTakeTicket()))
                && pendingMs_.load() <= 1'200.0 / activeFrameRate_.load()) {
                if (auto latest = pick()) {
                    encode(*latest, Work::source);
                    continue;
                }
                const auto now = Clock::now();
                auto delay = chroma_.delay(now);
                if (lastEncoded_ && (referencePending() || frameRateChangePending() || delay.count() <= 0)) {
                    encode(*lastEncoded_, Work::reuse);
                    continue;
                }
                if (lastEncoded_ && quality_.pending() && !preparingSources_) {
                    if (now >= quality_.idleDeadline() && hasCurrentBudget()) {
                        encode(*lastEncoded_, Work::refine);
                        continue;
                    }
                    if (!externallyScheduled_)
                        delay = std::min(delay, std::chrono::ceil<std::chrono::milliseconds>(quality_.idleDeadline() - now));
                }
                if (delay != std::chrono::milliseconds::max()) timeout = static_cast<DWORD>(delay.count());
            }
            winrt::check_bool(WaitForSingleObject(wake_->get(), timeout) != WAIT_FAILED);
        }
    }

private:
    std::optional<PreparedFrame> pick()
    {
        std::scoped_lock lock(mailbox_);
        if (lostSource_ || !latest_) return {};
        ++pickEpoch_;
        if (latest_->roiProbe) nextProbe_.store(Clock::time_point::max());
        if (!allowEncodeSkipping_) slotAvailable_.notify_one();
        return std::exchange(latest_, std::nullopt);
    }

    bool hasCurrentBudget()
    {
        if (preparingSources_) return false;
        if (!externallyScheduled_) return true;
        std::scoped_lock lock(parameters_);
        return ticket_ && ticketUpdated_ >= quality_.idleDeadline();
    }

    bool canTakeTicket()
    {
        std::scoped_lock lock(parameters_);
        return !ticketInFlight_ && ticket_.has_value();
    }

    bool frameRateChangePending() const { return activeFrameRate_.load() != encoderFrameRate_; }

    bool referencePending()
    {
        std::scoped_lock lock(parameters_);
        return params_.refMode != ReferenceMode::NormalP || recovery_.has_value();
    }

    void publishRoiStatus()
    {
        nextProbe_.store(roi_.nextProbe());
        roiBypassed_.store(roi_.bypassed());
    }

    void observeDrsFrame(const PreparedFrame& frame, std::size_t dirtyCount, std::size_t blockCount,
        std::uint32_t bitrate, const EncodeFrameResult& result)
    {
        if (!enableAutoDrs_ || !frame.fromSource) return;
        std::scoped_lock lock(drsMutex_);
        // Skipped comparisons are neither still frames nor evidence of full-screen motion.
        const bool sampled = frame.roiBypassed && !frame.dirtyMeasured && roi_.bypassed();
        if (frame.sourceSize == drs_.sourceSize() && frame.size == drs_.currentSize()
            && drs_.observeFrame(frame.capturedAt, sampled ? roi_.lastDirtyCount() : dirtyCount,
                blockCount, frame.dirtyMeasured || sampled,
                frame.roiBypassed, bitrate, config_.frameRate, result)) SetEvent(captureWake_);
    }

    static std::uint8_t minQpForDirtyBlocks(bool postIdle, double dirtyRatio, double bytesPerDirtyBlock)
    {
        if (!postIdle || dirtyRatio < 0.20 || bytesPerDirtyBlock >= 10.0) return 0;
        if (bytesPerDirtyBlock < 2.0) return 50;
        if (bytesPerDirtyBlock < 4.0) return 48;
        if (bytesPerDirtyBlock < 6.5) return 44;
        return 38;
    }

    void encode(const PreparedFrame& frame, Work work)
    {
        if (lostSource_) return;
        const bool reuseSurface = work != Work::source;
        const bool isolated = work == Work::refine;
        auto timing = frame.timing;
        timing.picked = Clock::now();
        timing.reused = reuseSurface;
        if (reuseSurface) {
            timing.submitLock = timing.submit = {};
            timing.gpu = {};
            timing.compared = timing.bypassed = timing.probe = false;
        }
        {
            std::scoped_lock lock(parameters_);
            config_.frameRate = requestedFrameRate_;
        }
        bool newEncoder = !encoder_ || frame.size != encoderSize_ || config_.frameRate != encoderFrameRate_;
        const auto blockCount = static_cast<std::size_t>((frame.size.width + 15) / 16) * ((frame.size.height + 15) / 16);
        std::size_t dirtyCount = 0;
        int sourceGapMs = 0;
        if (!reuseSurface) {
            const auto fenceStart = Clock::now();
            gpu_.wait(frame.fence);
            timing.fenceWait = Clock::now() - fenceStart;
            bool allDirty = frame.fullFrameDirty || (!frame.dirtyMeasured && !frame.roiBypassed);
            dirtyWords_.clear();
            if (allDirty) dirtyCount = blockCount;
            else if (frame.dirtyMeasured) {
                const auto readStart = Clock::now();
                const auto measured = frame.readback->readDirty(gpu_, frame.dirtyIndex, dirtyWords_, timing.readLock,
                    timing.dirtyMapBusy, config_.regionalChroma);
                // The texture is valid even if the optional change mask is still busy.
                // Never interpret a missing mask as a static screen or reuse stale ROI.
                timing.dirtyMapSkipped = !measured;
                allDirty = timing.dirtyMapSkipped;
                dirtyCount = measured.value_or(blockCount);
                timing.dirtyRead = Clock::now() - readStart - timing.readLock;
            }
            if (enableRoi_) {
                if (newEncoder || allDirty) roi_.reset(blockCount, frame.capturedAt);
                if (frame.roiProbe) ++roiProbes_;
                if (frame.dirtyMeasured && !allDirty) roi_.observe(dirtyCount, frame.capturedAt);
                publishRoiStatus();
            }
            if (frame.fromSource) {
                if (!frame.sourceTime || (!frame.dirtyMeasured && !frame.roiBypassed)) {
                    lastChangedSourceTime_.reset();
                } else if (dirtyCount || frame.roiBypassed) {
                    if (lastChangedSourceTime_ && *frame.sourceTime > *lastChangedSourceTime_ && !newEncoder)
                        sourceGapMs = static_cast<int>(std::min<std::int64_t>(std::numeric_limits<int>::max(),
                            std::chrono::round<std::chrono::milliseconds>(*frame.sourceTime - *lastChangedSourceTime_).count()));
                    // Motion without a dirty map supplies cadence, never evidence of an idle desktop.
                    if (!frame.dirtyMeasured && sourceGapMs >= 90) sourceGapMs = 0;
                    lastChangedSourceTime_ = frame.sourceTime;
                }
            }
            if (!dirtyCount && frame.dirtyMeasured && !newEncoder && !awaitingInput_ && !referencePending()
                && !chroma_.due(Clock::now())) {
                observeDrsFrame(frame, dirtyCount, blockCount, 0, {});
                const auto now = Clock::now();
                if (lastEncoded_ && now >= quality_.idleDeadline() && hasCurrentBudget())
                    encode(*lastEncoded_, Work::refine);
                return;
            }
        }

        EncodeFrameParams params;
        std::optional<VideoCaptureRate> ticket;
        std::optional<VideoRecovery> recovery;
        bool selected = false;
        if (isolated) {
            std::optional<VideoCaptureRate> rate;
            {
                std::scoped_lock lock(parameters_);
                rate = ticket_;
            }
            if (!quality_.select(Clock::now(), {}, chroma_.pending(), rate ? &*rate : nullptr,
                    rate && rate->bitrate ? rate->bitrate : config_.bitrateBps)) return;
            // The newest desktop has priority even if it arrived while choosing tiles.
            std::scoped_lock lock(mailbox_);
            if (latest_ || preparingSources_ || lostSource_) {
                quality_.defer(Clock::now());
                return;
            }
            selected = true;
        }
        {
            std::scoped_lock lock(parameters_);
            if (isolated && (recovery_ || params_.refMode != ReferenceMode::NormalP || frameRateChangePending()
                || pendingMs_.load() > 1'200.0 / activeFrameRate_.load()
                || (ticket_ && ticket_->bitrate && lastTarget_ > ticket_->bitrate + 1'000u)
                || (ticket_ && (ticket_->budget.state == congestion::State::Drain
                    || ticket_->budget.signal != congestion::CongestionSignal::None)))) {
                quality_.defer(Clock::now());
                return;
            }
            params = params_;
            params_.refMode = ReferenceMode::NormalP;
            recovery = std::exchange(recovery_, {});
            ticket = std::exchange(ticket_, {});
            if (ticket) {
                timing.requested = requestedAt_;
                ticketInFlight_ = true;
                params.targetBitrateBps = ticket->bitrate;
            }
        }
        if (recovery || params.refMode != ReferenceMode::NormalP) {
            sourceGapMs = 0;
        }
        if (isolated) {
            // Keep the current encoder configuration. A new target can make
            // oneVPL reset the reference chain or reopen a software encoder.
            params.targetBitrateBps = 0;
            params.minQp = 0;
        }
        newEncoder |= encoder_.needsRateRestart(params.targetBitrateBps);
        if (newEncoder || recovery || awaitingInput_ || frame.size != frame.sourceSize
            || (!reuseSurface && (frame.fullFrameDirty || !frame.dirtyMeasured || timing.dirtyMapSkipped)))
            quality_.reset();
        if (newEncoder) {
            if (params.targetBitrateBps) config_.bitrateBps = params.targetBitrateBps;
            params.refMode = ReferenceMode::ForceKeyFrame;
            config_.width = frame.size.width;
            config_.height = frame.size.height;
            encoder_.open(config_);
            if (config_.regionalChroma)
                quality_.configure((frame.size.width + 15) / 16, encoder_.caps());
            encoderSize_ = frame.size;
            encoderFrameRate_ = config_.frameRate;
            stillFrames_ = 0;
            lowQpFrames_ = 0;
            lastActiveDirtyAt_.reset();
            ltr_.reset();
        }
        if (awaitingInput_) params.refMode = ReferenceMode::ForceKeyFrame;
        const bool rollingLtr = encoder_.caps().maxLtrFrames >= 2;
        if (recovery && params.refMode != ReferenceMode::ForceKeyFrame) ltr_.recover(params, *recovery, rollingLtr);
        else if (rollingLtr) ltr_.mark(params);
        const auto prepareInput = [&](EncoderInputMemory memory) {
            EncodeFrameInput input;
            if (memory == EncoderInputMemory::CpuNv12) {
                frame.readback->allocateNv12(gpu_, cpuStagingIndex_, *frame.surface);
                std::uint64_t copyFence = 0;
                {
                    std::scoped_lock lock(gpu_);
                    frame.readback->stageNv12(gpu_, cpuStagingIndex_, *frame.surface);
                    copyFence = gpu_.signal();
                }
                gpu_.wait(copyFence);
                frame.readback->readNv12(gpu_, cpuStagingIndex_, cpuNv12_);
                cpuStagingIndex_ ^= 1;
                input.cpuNv12 = CpuNv12View::fromContiguous(cpuNv12_, frame.size.width, frame.size.height).value();
            } else if (memory == EncoderInputMemory::GpuD3d11Rgb) {
                input.gpuD3d11RgbTexture = frame.surface->rgb.get();
            } else {
                input.gpuD3d11Nv12Texture = frame.surface->nv12.get();
            }
            return input;
        };

        auto slab = slabs_.acquire();
        std::fill_n(slab.get(), PipelineEncodedFrame::headerBytes, std::byte{});
        const auto effectiveBitrate = params.targetBitrateBps ? params.targetBitrateBps : config_.bitrateBps;
        const auto auBudgetBytes = std::max<std::size_t>(1, std::min<std::uint64_t>(effectiveBitrate / 8,
            5ull * effectiveBitrate / (2ull * config_.frameRate)) / 8);
        // High-motion ROI bypass has no bitmap; zero measured blocks there do not indicate stillness.
        const bool unmeasuredMotion = !reuseSurface && frame.roiBypassed && !frame.dirtyMeasured;
        const auto budgetBlocks = unmeasuredMotion ? (roi_.bypassed() ? roi_.lastDirtyCount() : blockCount) : dirtyCount;
        const double dirtyRatio = blockCount ? double(budgetBlocks) / blockCount : 1.0;
        bool guardApplied = false;
        if (!reuseSurface && (config_.codec == VideoCodec::h264 || config_.codec == VideoCodec::hevc)) {
            const bool postIdle = !newEncoder && (stillFrames_ >= 3 || lowQpFrames_ >= 3 || (lastActiveDirtyAt_
                && frame.capturedAt - *lastActiveDirtyAt_ >= std::chrono::milliseconds(250)));
            const double bpp = double(effectiveBitrate) / (double(frame.size.width) * frame.size.height * config_.frameRate);
            // ROI_DATA can override AMF's normal rate allocation on large or tightly budgeted changes.
            const bool hevc = config_.codec == VideoCodec::hevc;
            if (enableRoi_ && !config_.pairedChroma && !dirtyWords_.empty() && encoder_.caps().roiBlockSize == (hevc ? 64 : 16)
                && dirtyRatio <= 0.25 && bpp >= 0.04 && !(postIdle && dirtyRatio > 0.10)) {
                const auto buildStart = Clock::now();
                params.roiBlocks = hevc ? roi_.selectHevc(dirtyWords_, (frame.size.width + 15) / 16)
                                        : roi_.select(dirtyWords_);
                timing.roiBuild = Clock::now() - buildStart;
                timing.roiBuilt = !params.roiBlocks.empty();
            }
            if (!hevc && !newEncoder && params.refMode != ReferenceMode::ForceKeyFrame) {
                const double bytesPerDirtyBlock = budgetBlocks ? double(auBudgetBytes) / budgetBlocks : double(auBudgetBytes);
                const auto guardMinQp = minQpForDirtyBlocks(postIdle, dirtyRatio, bytesPerDirtyBlock);
                guardApplied = guardMinQp != 0;
                params.minQp = std::max(params.minQp, guardMinQp);
            }
        }
        if (config_.codec != VideoCodec::h264) params.minQp = 0;
        bool includedMain = false, includedColor = false;
        if (config_.regionalChroma) {
            if (!reuseSurface && dirtyWords_.empty()) params.refMode = ReferenceMode::ForceKeyFrame;
            const auto now = Clock::now();
            chroma_.plan(params, reuseSurface ? std::span<const std::uint32_t>{} : std::span(dirtyWords_), now);
            if (params.refMode == ReferenceMode::NormalP) {
                if (!isolated && quality_.pending())
                    selected = quality_.select(now, params.mainTiles, chroma_.pending(),
                        ticket ? &*ticket : nullptr, effectiveBitrate);
                if (selected) {
                    includedMain = std::ranges::any_of(params.mainTiles, [](auto w) { return w != 0; });
                    includedColor = params.sendAux;
                    quality_.combine(params, chroma_.pending());
                }
            }
        }
        const bool opening = newEncoder;
        timing.encodeStart = Clock::now();
        auto result = encoder_.encode(prepareInput, params,
            {slab.get() + PipelineEncodedFrame::headerBytes, maxDesktopFrameBytes}, newEncoder);
        timing.encodeFinish = Clock::now();
        timing.vplReset = result.vplReset;
        if (result.needsInput) {
            quality_.reset();
            awaitingInput_ = true;
            pendingStart_ |= newEncoder;
            std::scoped_lock lock(parameters_);
            ticketInFlight_ = false;
            if (!ticket_) ticket_ = ticket;
            return;
        }
        if (!isolated) lastTarget_ = std::max(effectiveBitrate, result.appliedBitrateBps);
        const auto mode = chooseRefinement(config_, qualityMode_, encoder_.caps(), result);
        if (mode != RefinementMode::off) {
            if (result.isKeyFrame || lostSource_) quality_.reset();
            else if (selected) {
                quality_.delivered(timing.encodeFinish, result, quality_.cost(result, includedMain, includedColor),
                    isolated ? timing.encodeStart : Clock::time_point{});
                if (!config_.regionalChroma) result.refinedBlocks = static_cast<std::uint32_t>(blockCount);
                timing.refinedBlocks = result.refinedBlocks;
                timing.refinementWeights = (result.roiAttached ? 1 : 0) | (result.auxRoiAttached ? 2 : 0);
            }
            if (!selected) quality_.observe(result);
            if (!lostSource_ && !reuseSurface && !recovery && !timing.dirtyMapSkipped && frame.size == frame.sourceSize
                && (newEncoder || (!result.isKeyFrame && dirtyCount && !dirtyWords_.empty()))) {
                // Single-view codecs only refine a still desktop. One logical
                // unit invalidates the entire pending pass on the next edit.
                if (config_.regionalChroma)
                    quality_.changed(blockCount, newEncoder ? std::span<const std::uint32_t>{} : std::span(dirtyWords_),
                        timing.encodeFinish, timing.acquired);
                else quality_.changed(1, {}, timing.encodeFinish, timing.acquired, mode == RefinementMode::twoPass);
            }
        } else if (quality_.pending()) quality_.reset();
        if (config_.regionalChroma && (params.sendAux || result.isKeyFrame)) chroma_.reset();
        awaitingInput_ = false;
        newEncoder |= std::exchange(pendingStart_, false);
        if (!opening && newEncoder) {
            ltr_.reset();
            stillFrames_ = lowQpFrames_ = 0;
            lastActiveDirtyAt_.reset();
            sourceGapMs = 0;
        }
        if (!reuseSurface) {
            std::scoped_lock lock(gpu_);
            frame.surface->timing.read(gpu_.context(), timing.gpu);
        }
        if (!reuseSurface) {
            if (dirtyRatio >= 0.05) {
                stillFrames_ = 0;
                lastActiveDirtyAt_ = frame.capturedAt;
            } else if (!newEncoder) ++stillFrames_;
            if (!guardApplied && result.qpReported && result.avgQp <= 28) ++lowQpFrames_;
            else if (guardApplied || (result.qpReported && result.avgQp > 28)) lowQpFrames_ = 0;
        }
        if (!reuseSurface && !timing.dirtyMapSkipped) {
            // A hardware minimum above the network target is not extra bandwidth.
            // DRS must still be able to lower that minimum by reducing the image.
            auto available = result.appliedBitrateBps ? result.appliedBitrateBps : effectiveBitrate;
            if (result.isHardware) available = std::min(available, effectiveBitrate);
            observeDrsFrame(frame, dirtyCount, blockCount, available, result);
        }
        lastEncoded_ = frame;
        const bool recovered = !result.isKeyFrame && params.refMode == ReferenceMode::RecoverFromLtr;
        const auto token = encoder_.caps().maxLtrFrames >= 2 ? ltr_.record(result, recovered, params.ltrSlot) : 0;
        frames_.push({std::move(slab), frame.sourceSize, frame.size, result, (frame.fullFrameDirty || timing.dirtyMapSkipped) && !reuseSurface,
            dirtyCount, newEncoder, recovered, token, ticket ? std::optional(ticket->budget) : std::nullopt,
            frame.drsAtLowestTier, sourceGapMs, encoderFrameRate_, blockCount, timing});
        if (outputReady_) outputReady_();
    }

    CaptureGpu& gpu_;
    EncoderConfig config_;
    int requestedFrameRate_ = config_.frameRate;
    std::atomic<int> activeFrameRate_{config_.frameRate};
    EncodingSession encoder_;
    std::shared_ptr<winrt::handle> wake_;
    FrameSlabPool slabs_;
    EncodedFrameQueue frames_;
    std::atomic<bool> stopped_ = false;
    std::atomic<bool> roiBypassed_ = false;
    std::atomic<Clock::time_point> nextProbe_{};
    std::atomic<std::uint64_t> roiProbes_ = 0;
    std::atomic<double> pendingMs_ = 0;
    std::atomic<std::uint64_t> preprocessed_ = 0, overwritten_ = 0, staticTicks_ = 0;
    std::mutex errorMutex_;
    std::exception_ptr error_;
    std::mutex mailbox_;
    std::condition_variable slotAvailable_;
    bool allowEncodeSkipping_;
    std::uint64_t pickEpoch_ = 0;
    std::optional<PreparedFrame> latest_;
    std::optional<PreparedFrame> lastEncoded_;
    std::optional<std::chrono::microseconds> lastChangedSourceTime_;
    DisplayResolution encoderSize_;
    int encoderFrameRate_ = 0;
    bool awaitingInput_ = false, pendingStart_ = false;
    std::uint64_t stillFrames_ = 0, lowQpFrames_ = 0;
    std::optional<Clock::time_point> lastActiveDirtyAt_;
    unsigned cpuStagingIndex_ = 0;
    std::vector<std::byte> cpuNv12_;
    std::vector<std::uint32_t> dirtyWords_;
    const HANDLE captureWake_;
    const bool enableRoi_;
    RoiRefiner roi_;
    const bool enableAutoDrs_;
    mutable std::mutex drsMutex_;
    DrsController drs_;
    std::mutex parameters_;
    EncodeFrameParams params_;
    std::optional<VideoRecovery> recovery_;
    Clock::time_point requestedAt_{}, ticketUpdated_{};
    std::optional<VideoCaptureRate> ticket_;
    bool ticketInFlight_ = false;
    ChromaUpdates chroma_;
    RefinementMode qualityMode_ = RefinementMode::off;
    RegionQuality quality_;
    unsigned lastTarget_ = 0;
    std::atomic<unsigned> preparingSources_{};
    std::atomic<bool> lostSource_{false};
    LtrTracker ltr_;
    const bool externallyScheduled_;
    const std::function<void()> outputReady_;
};
}
