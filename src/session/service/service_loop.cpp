module;
#include <windows.h>
#include <QObject>
#include <QTimer>
#include <QWinEventNotifier>

module kivovik.session:service_loop;

import kivovik.session;
import kivovik.session_display;
import :stream_log;
import :capture_worker;
import :screen_settings;
import std;

namespace kivovik {

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr bool virtualOutputChanged(const VideoSettings& current, const VideoSettings& next)
{
    return current.layout() != next.layout();
}

constexpr Clock::time_point captureDeadline(Clock::time_point scheduled, Clock::time_point pickedAt, Clock::duration period)
{
    // Keep the nominal cadence across a short queue wait, but never replay missed frames.
    if (pickedAt <= scheduled + period) return std::max(scheduled + period, pickedAt + period / 2);
    const auto correction = std::min(period / 4, Clock::duration{2ms});
    return pickedAt + period - correction;
}

constexpr Clock::time_point afterPipelinePickup(Clock::time_point next, Clock::time_point picked, Clock::duration period)
{
    // A ticket can wait for a changing image almost until the next tick.
    // Apply the same half-period spacing as captureDeadline without delaying the completed frame.
    return std::max(next, picked + period / 2);
}

static_assert(afterPipelinePickup(Clock::time_point{110ms}, Clock::time_point{109ms}, 10ms) == Clock::time_point{114ms});
static_assert(afterPipelinePickup(Clock::time_point{110ms}, Clock::time_point{102ms}, 10ms) == Clock::time_point{110ms});
static_assert(captureDeadline(Clock::time_point{100ms}, Clock::time_point{101ms}, 10ms) == Clock::time_point{110ms});
static_assert(captureDeadline(Clock::time_point{100ms}, Clock::time_point{104ms}, 10ms) == Clock::time_point{110ms});
static_assert(captureDeadline(Clock::time_point{100ms}, Clock::time_point{107ms}, 10ms) == Clock::time_point{112ms});
static_assert(captureDeadline(Clock::time_point{100ms}, Clock::time_point{135ms}, 10ms) == Clock::time_point{143ms});
}

class SessionLoop : public QObject {
public:
    explicit SessionLoop(CaptureWorker& worker) : captureWorker(worker)
    {
        tick.setTimerType(Qt::PreciseTimer);
        connect(&tick, &QTimer::timeout, this, [this] { update(); });
    }

    void start(std::wstring profile, Playback::Submit submit, AuthorizationPolicy policy)
    {
        auto channel = policy == AuthorizationPolicy::desktop ? profile : std::wstring{};
        session.emplace(std::move(profile), std::move(submit), policy);
        if (policy == AuthorizationPolicy::desktop) {
            desktopOnly = true;
            session->attachDesktop();
            auto* worker = &captureWorker;
            QMetaObject::invokeMethod(worker, [worker, channel = std::move(channel)] {
                worker->attachTray(channel);
            }, Qt::QueuedConnection);
            tick.start(5);
            return;
        }
        if (captureWorker.capturesWindowsDesktop()) {
            auto* client = &captureWorker.desktopSource.client;
            session->setSignInInput(
                [client](InputEvent event, MouseInjection& injection) { return client->input(event, injection); },
                [client] { return client->required(); });
        }
        if (policy == AuthorizationPolicy::stream) session->attachStream(captureWorker.desktopSource.client);
        else session->setDecoderCapabilities(availableVideoDecoders());
        if (auto handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE)) {
            highRateTick.emplace(handle);
            highRateTick->setEnabled(false);
            connect(&*highRateTick, &QWinEventNotifier::activated, this, [this] { update(); });
        }
        tick.start(2);
    }

    void stop()
    {
        tick.stop();
        if (highRateTick) {
            auto handle = highRateTick->handle();
            highRateTick.reset();
            CloseHandle(handle);
        }
        ++captureEpoch;
        pipelineStats.reset();
        if (session && !session->usesHostService() && !desktopOnly) session->disconnect();
        session.reset();
    }

    void observe(std::function<void()> notify)
    {
        notifyUpdate = std::move(notify);
        session->onDesktopFrame([this] { publish(); });
        publish(true);
    }

    bool requestFrame(bool receive)
    {
        std::lock_guard lock(updateMutex);
        frameRequested = receive && latest.status.state == SessionState::controlling && !latest.frame;
        return frameRequested;
    }

    SessionSnapshot takeUpdate()
    {
        std::lock_guard lock(updateMutex);
        notificationQueued = false;
        return {latest.status, std::exchange(latest.frame, {}), latest.captureError, latest.videoEncoder,
                std::exchange(latest.clipboard, {})};
    }

    void publish(bool initial = false)
    {
        if (!notifyUpdate) return;
        const auto& status = session->status();
        std::optional<EncodedVideoFrame> frame;
        if (status.state == SessionState::controlling) {
            bool receive;
            {
                std::lock_guard lock(updateMutex);
                receive = frameRequested;
            }
            if (receive) frame = session->takeDesktopFrame();
        }
        {
            std::lock_guard lock(updateMutex);
            if (!initial && !frame && status == latest.status && captureError == latest.captureError
                && videoEncoder == latest.videoEncoder) return;
            if (status.clipboardSession != latest.status.clipboardSession
                || status.clipboardRevision != latest.status.clipboardRevision
                || status.signInDesktop || status.recovery != RecoveryStage::none)
                latest.clipboard = session->takeClipboard();
            if (status.signInDesktop != latest.status.signInDesktop || !status.signInError.empty())
                latest.frame.reset();
            latest.status = status;
            latest.captureError = captureError;
            latest.videoEncoder = videoEncoder;
            if (status.state != SessionState::controlling) {
                latest.frame.reset();
                frameRequested = false;
            } else if (frame && status.signInError.empty()) {
                frameRequested = false;
                latest.frame = std::move(frame);
            }
            if (std::exchange(notificationQueued, true)) return;
        }
        notifyUpdate();
    }

    bool desktopOnly = false;
    std::uint32_t desktopGeneration{};
    std::optional<Session> session;
    std::string captureError;
    std::optional<VideoEncoder> videoEncoder;

private:
    std::function<void()> notifyUpdate;
    std::mutex updateMutex;
    SessionSnapshot latest;
    bool notificationQueued = false;
    bool frameRequested = false;
    CaptureWorker& captureWorker;
    QTimer tick{this};
    std::optional<QWinEventNotifier> highRateTick;
    struct PendingFrame {
        EncodedVideoFrame frame;
        std::optional<VideoSettings> requested;
        std::string error;
        bool signIn;
    };

    struct PreparedCapabilities {
        VideoCapabilities caps;
        int elapsedMs;
        std::string error;
    };

    std::optional<PreparedCapabilities> prepared;
    std::optional<PendingFrame> pendingFrame;
    std::optional<CapturePipelineStats> pipelineStats;
    Clock::time_point nextCapture{};
    Clock::time_point settingsDeadline{};
    std::uint64_t captureEpoch = 0;
    bool hosting = false;
    bool tracingController = false;
    bool capturing = false;
    bool pipelineOutputReady = false;
    bool refreshAfterRejectedSettings = false;
    bool undeliveredStreamStart = false;
    std::chrono::milliseconds captureTime{1};
    Clock::time_point captureStarted{};
    Clock::time_point sendBlockedSince{};
    Clock::duration sendQueueWait{};
    Clock::time_point lastTraceSample{};
    Clock::time_point previousTick{};
    int longestTickMs = 0;
    int emptyCaptures = 0;
    int imagesWithoutOutput = 0;

    void rejectSettings(const VideoSettings& requested, std::string error, bool refreshCapabilities = false)
    {
        const auto& current = session->status().videoSettings;
        if (current.hasVirtualOutputs() && !requested.hasVirtualOutputs()) {
            session->disconnect();
            return;
        }
        if (screenChanged(current, requested)) {
            // The display can change before the first usable frame, even when the controller has paused.
            capturing = true;
            pipelineOutputReady = false;
            captureStarted = Clock::now();
            QMetaObject::invokeMethod(&captureWorker, [this, epoch = captureEpoch, current, refreshCapabilities, error = std::move(error)]() mutable {
                const bool restored = captureWorker.restoreScreenSettings(current);
                QMetaObject::invokeMethod(this, [this, epoch, restored, refreshCapabilities, error = std::move(error)]() mutable {
                    if (epoch != captureEpoch) return;
                    capturing = false;
                    if (!restored) {
                        session->disconnect();
                        return;
                    }
                    session->resolveVideoSettings(false, std::move(error));
                    if (refreshCapabilities) prepareCapabilities(Clock::now());
                }, Qt::QueuedConnection);
            }, Qt::QueuedConnection);
            return;
        }
        session->resolveVideoSettings(false, std::move(error));
    }

    bool rejectUnsupportedDisplayChange(VideoCapabilities& caps)
    {
        const auto requested = session->requestedVideoSettings();
        if (!requested || !screenChanged(session->status().videoSettings, *requested)) return false;
        session_detail::retainPhysicalScreens(caps, session->status(), requested);
        if (supportedVideoSettings(caps, *requested)) return false;
        // Publishing the new desktop would otherwise reject the request before the old layout is confirmed.
        prepared.reset();
        settingsDeadline = {};
        refreshAfterRejectedSettings = undeliveredStreamStart = true;
        rejectSettings(*requested, "Windows 桌面已切换。", true);
        return true;
    }

    void sendPendingFrame(Clock::time_point now)
    {
        if (!pendingFrame || !session->needsDesktopFrame()) return;
        auto [frame, requested, error, signIn] = std::move(*pendingFrame);
        pendingFrame.reset();
        const auto pending = session->requestedVideoSettings();
        const auto& current = session->status().videoSettings;
        if (signIn != session->status().signInDesktop || (pending != requested
            && screenChanged(pending ? *pending : current, requested ? *requested : current))) {
            refreshAfterRejectedSettings = undeliveredStreamStart = true;
            nextCapture = now;
            return;
        }
        if (requested) {
            if (frame.bytes.empty() && error.empty()) {
                nextCapture = now + 100ms;
                return;
            }
            const bool modeMatches = requested->preference == EncoderPreference::automatic
                || ((requested->preference == EncoderPreference::hardware) == (frame.encoder == VideoEncoder::hardware));
            const DisplayResolution source{frame.sourceWidth ? frame.sourceWidth : frame.width,
                                           frame.sourceHeight ? frame.sourceHeight : frame.height};
            const auto& caps = session->status().videoCapabilities;
            const bool loginPrimary = signIn && requested->virtualDisplay && caps && !selectedVirtualPrimary(*caps, *requested);
            const bool resolutionMatches = loginPrimary || (requested->virtualDisplay ? evenVideoSize(requested->display) == source
                : requested->display == current.display || requested->display == DisplayResolution{} || requested->display == source);
            if (screenChanged(current, *requested) && !frame.bytes.empty()) {
                if (!frame.keyFrame) {
                    refreshAfterRejectedSettings = true;
                    return;
                }
                frame.streamStart = true;
            }
            const bool applied = !frame.bytes.empty()
                && frame.frameRate == requested->frameRate && frame.codec == requested->codec
                && frame.chroma444 == requested->chroma444 && frame.native444 == requested->native444
                && modeMatches && resolutionMatches;
            settingsDeadline = {};
            if (!applied) {
                refreshAfterRejectedSettings = !frame.bytes.empty() || screenChanged(current, *requested);
                undeliveredStreamStart |= frame.streamStart;
                rejectSettings(*requested, std::move(error));
                return;
            }
            session->resolveVideoSettings(true, error);
        }

        captureError = std::move(error);
        if (frame.bytes.empty()) {
            nextCapture = now + (captureError.empty() ? 250ms : 500ms);
            if (!captureError.empty() && !frame.rejectedBytes) return;
            videoEncoder.reset();
        } else {
            videoEncoder = frame.encoder;
        }
        if (frame.keyFrame) frame.streamStart |= std::exchange(undeliveredStreamStart, false);
        auto& timing = *frame.timing.host;
        timing.sendQueueWaitMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(sendQueueWait).count());
        timing.emptyCaptures = std::exchange(emptyCaptures, 0);
        timing.imagesWithoutOutput = std::exchange(imagesWithoutOutput, 0);
        sendQueueWait = {};
        session->sendDesktopFrame(frame);
    }

    void prepareCapabilities(Clock::time_point now)
    {
        // Authorization is complete. The controller can initialize its display in parallel.
        capturing = true;
        captureStarted = now;
        QMetaObject::invokeMethod(&captureWorker, [this, epoch = captureEpoch, display = session->sessionDisplay()] {
            const auto start = Clock::now();
            captureWorker.setSessionDisplay(display);
            std::string error;
            captureWorker.displayLost = [this, epoch] {
                QMetaObject::invokeMethod(this, [this, epoch] {
                    if (epoch == captureEpoch && hosting) session->disconnect();
                }, Qt::QueuedConnection);
            };
            auto caps = captureWorker.capabilities(error);
            const int elapsed = streamElapsedMs(start, Clock::now());
            QMetaObject::invokeMethod(this, [this, epoch, caps = std::move(caps), elapsed, error = std::move(error)]() mutable {
                if (epoch != captureEpoch) return;
                capturing = false;
                prepared.emplace(std::move(caps), elapsed, std::move(error));
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    }

    void update()
    {
        const auto entered = Clock::now();
        session->update();
        const auto updated = Clock::now();
        publish();
        if (desktopOnly) return;
        const bool isHosting = !session->usesHostService() && session->status().state == SessionState::hosting;
        const auto generation = session->desktopGeneration();
        if (isHosting && hosting && generation != desktopGeneration) {
            ++captureEpoch;
            capturing = pipelineOutputReady = false;
            pendingFrame.reset();
            prepared.reset();
            nextCapture = {};
            const auto requested = session->requestedVideoSettings();
            if (!requested || !virtualOutputChanged(session->status().videoSettings, *requested)) settingsDeadline = {};
            refreshAfterRejectedSettings = undeliveredStreamStart = true;
            prepareCapabilities(Clock::now());
        }
        desktopGeneration = generation;
        const auto now = Clock::now();
        const bool controlling = session->status().state == SessionState::controlling;
        if (tracingController != controlling) {
            tracingController = controlling;
            auto* worker = &captureWorker;
            auto id = controlling ? session->status().traceId : std::string{};
            QMetaObject::invokeMethod(worker, [worker, id = std::move(id)] { worker->watchController(id); }, Qt::QueuedConnection);
        }
        if (controlling) captureWorker.sessionTick.store(now, std::memory_order_relaxed);
        if (isHosting != hosting) {
            hosting = isHosting;
            LARGE_INTEGER first{};
            first.QuadPart = -10'000; // One millisecond, relative to now.
            if (hosting && highRateTick && SetWaitableTimer(highRateTick->handle(), &first, 1, nullptr, nullptr, FALSE)) {
                tick.stop();
                highRateTick->setEnabled(true);
            } else {
                if (highRateTick) {
                    highRateTick->setEnabled(false);
                    CancelWaitableTimer(highRateTick->handle());
                }
                tick.start(hosting ? 1 : 2);
            }
            ++captureEpoch;
            capturing = false;
            captureError.clear();
            videoEncoder.reset();
            nextCapture = now;
            pipelineOutputReady = false;
            captureTime = 1ms;
            settingsDeadline = {};
            refreshAfterRejectedSettings = undeliveredStreamStart = false;
            pendingFrame.reset();
            pipelineStats.reset();
            sendBlockedSince = {};
            sendQueueWait = {};
            emptyCaptures = imagesWithoutOutput = 0;
            lastTraceSample = {};
            auto* worker = &captureWorker;
            QMetaObject::invokeMethod(worker, [worker] { worker->reset(); }, Qt::QueuedConnection);
            prepared.reset();
            if (hosting) prepareCapabilities(now);
        }
        if (!session->status().traceId.empty()) {
            const int gap = streamElapsedMs(previousTick, now);
            if (controlling && gap >= streamStallMs / 2) {
                recordStreamEvent(false, session->status().traceId, {{"event", "session_gap"},
                    {"gapMs", gap}, {"beforeUpdateMs", streamElapsedMs(previousTick, entered)},
                    {"updateMs", streamElapsedMs(entered, updated)}, {"publishMs", streamElapsedMs(updated, now)},
                    {"submittedFrame", captureWorker.controller.submittedFrame.load()}});
            }
            longestTickMs = std::max(longestTickMs, gap);
            previousTick = now;
        } else {
            previousTick = {};
            longestTickMs = 0;
        }
        // A minimized controller may never drain a pending frame. Do not leave its unconfirmed screen active.
        if (hosting && !capturing && settingsDeadline != Clock::time_point{} && now >= settingsDeadline) {
            settingsDeadline = {};
            if (const auto requested = session->requestedVideoSettings()) {
                pendingFrame.reset();
                refreshAfterRejectedSettings = true;
                rejectSettings(*requested, "等待新画面超时。");
                return;
            }
        }
        sendPendingFrame(now);
        const bool captureReady = hosting && session->readyForDesktopCapture(captureTime);
        const bool waitingForSend = hosting && !session->status().traceId.empty() && !captureReady;
        if (waitingForSend && sendBlockedSince == Clock::time_point{}) sendBlockedSince = now;
        if (!waitingForSend && sendBlockedSince != Clock::time_point{})
            sendQueueWait += now - std::exchange(sendBlockedSince, {});
        if (!session->status().traceId.empty() && now - lastTraceSample >= 1s) {
            const auto state = (waitingForSend || pendingFrame) ? "packet_pacing" : capturing ? "capturing"
                : imagesWithoutOutput ? "encoder_pending" : emptyCaptures ? "no_encoded_frame" : "scheduled";
            session->sampleStream(state, capturing ? streamElapsedMs(captureStarted, now) : 0, emptyCaptures,
                std::exchange(longestTickMs, 0), captureWorker.controller.mouseMessageAgeMs.exchange(-1), pipelineStats);
            lastTraceSample = now;
        }
        if (!hosting || capturing || pendingFrame || (now < nextCapture && !pipelineOutputReady)) return;

        if (prepared) {
            // Only desktopStart supplies the current display's decoder mask and trace ID.
            if (!session->status().videoCapabilities && !session->needsInitialCapabilities()) return;
            if (rejectUnsupportedDisplayChange(prepared->caps)) return;
            if (prepared->caps.signInOnly && !prepared->caps.softwareCodecs && !prepared->caps.hardwareCodecs) {
                session->reportSignInError(prepared->error);
                prepared.reset();
                capturing = true;
                QTimer::singleShot(500ms, this, [this, epoch = captureEpoch] {
                    if (epoch == captureEpoch && hosting) prepareCapabilities(Clock::now());
                });
                return;
            }
            session->reportSignInError({});
            const auto& caps = prepared->caps;
            recordStreamEvent(true, session->status().traceId, {{"event", "startup_capabilities"},
                {"elapsedMs", prepared->elapsedMs}, {"error", QString::fromStdString(prepared->error)},
                {"signIn", caps.signInOnly}, {"dxgi", caps.canUseDxgi}, {"wgc", caps.canUseWgc},
                {"hardware", int(caps.hardwareCodecs)}, {"paired444", int(caps.paired444Codecs)},
                {"native444", int(caps.native444Codecs)}, {"amfRoi", caps.canUseH264Roi}, {"amfHevcRoi", caps.canUseHevcRoi}});
            session->publishVideoCapabilities(std::move(prepared->caps));
            prepared.reset();
            return;
        }
        if (!captureReady && !(pipelineOutputReady && session->needsDesktopFrame())) return;
        auto requested = session->requestedVideoSettings();
        const bool retryHardware = requested && *requested == session->status().videoSettings
            && settingsDeadline == Clock::time_point{};
        if (!requested) settingsDeadline = {};
        const auto settings = requested.value_or(session->status().videoSettings);
        const bool outputOnly = pipelineOutputReady && !requested && !refreshAfterRejectedSettings
            && (!captureReady || now < nextCapture);
        if (!outputOnly && (!captureReady || now < nextCapture)) return;
        auto rate = outputOnly ? VideoCaptureRate{.outputOnly = true} : session->prepareCaptureRate(settings);
        if (requested && settingsDeadline == Clock::time_point{})
            settingsDeadline = now + (virtualOutputChanged(session->status().videoSettings, *requested) ? 30s : 5s);
        rate.retryHardware = retryHardware;
        const auto period = std::chrono::duration_cast<std::chrono::nanoseconds>(rate.budget.captureInterval);
        const auto scheduledCapture = nextCapture;
        if (!outputOnly) {
            nextCapture = captureDeadline(scheduledCapture, now, period);
            if (std::exchange(refreshAfterRejectedSettings, false)) rate.recovery = VideoRecovery{};
            rate.outputReady = [this, epoch = captureEpoch] {
                QMetaObject::invokeMethod(this, [this, epoch] {
                    if (epoch != captureEpoch) return;
                    pipelineOutputReady = true;
                    update();
                }, Qt::QueuedConnection);
            };
        }
        pipelineOutputReady = false;
        capturing = true;
        captureStarted = now;
        const bool encrypted = session->status().videoEncrypted;
        QMetaObject::invokeMethod(&captureWorker, [this, epoch = captureEpoch, requested, settings, rate, period, scheduledCapture, encrypted] {
            std::optional<EncodedVideoFrame> frame;
            std::string error;
            std::optional<CapturePickup> pickup;
            const auto workStart = Clock::now();
            try {
                frame = captureWorker.capture(settings, rate, encrypted, pickup, error);
            } catch (const std::exception& failure) {
                error = failure.what();
                frame.emplace();
            }
            if (frame) {
                if (!frame->timing.host) frame->timing.host.emplace();
                auto& timing = *frame->timing.host;
                timing.captureWorkMs = streamElapsedMs(workStart, Clock::now());
                if (pickup && !frame->streamStart && captureWorker.capturedNewImage()) timing.sourceGapMs = pickup->sourceGapMs;
            }
            auto setup = captureWorker.takeSetupTiming();
            const bool hasImage = captureWorker.capturedNewImage();
            const auto stats = captureWorker.pipelineStats();
            const bool signIn = captureWorker.desktopSource.active();
            auto resumed = std::exchange(captureWorker.resumedCapabilities, {});
            QMetaObject::invokeMethod(this, [this, epoch, requested, hasImage, stats, pickup, period,
                                            scheduledCapture, settings, rate, setup = std::move(setup), signIn, resumed = std::move(resumed),
                                            frame = std::move(frame), error = std::move(error)]() mutable {
                if (epoch != captureEpoch) return;
                capturing = false;
                pipelineStats = stats;
                if (resumed) {
                    if (rejectUnsupportedDisplayChange(*resumed)) return;
                    session->publishVideoCapabilities(std::move(*resumed));
                }
                if (signIn && !requested && frame) session->reportSignInError(error);
                if (signIn && !session->status().videoEncrypted) {
                    nextCapture = Clock::now() + 500ms;
                    return;
                }
                if (!setup.pipelineError.empty())
                    recordStreamEvent(true, session->status().traceId, {{"event", "pipeline_error"},
                        {"error", QString::fromStdString(setup.pipelineError)}, {"retryMs", setup.pipelineRetryMs}});
                if (setup.wgcMs >= 0 || setup.dxgiMs >= 0 || setup.hardwareEncoderMs >= 0 || setup.softwareEncoderMs >= 0)
                    recordStreamEvent(true, session->status().traceId, {{"event", "capture_setup"}, {"wgcMs", setup.wgcMs}, {"dxgiMs", setup.dxgiMs},
                        {"hardwareEncoderMs", setup.hardwareEncoderMs}, {"softwareEncoderMs", setup.softwareEncoderMs},
                        {"hardwareError", QString::fromStdString(setup.hardwareError)}, {"bitrate", qint64(rate.bitrate)},
                        {"fps", settings.frameRate}, {"localCursor", settings.localCursor}});
                if (rate.outputOnly && frame && frame->pipelineTiming && frame->appliedBudget
                    && !frame->pipelineTiming->reused && !frame->streamStart) {
                    nextCapture = afterPipelinePickup(nextCapture, frame->pipelineTiming->picked,
                        frame->appliedBudget->captureInterval);
                }
                if (pickup) {
                    session->recordCapturePickup(*pickup, settings.capture);
                    if (frame && !frame->bytes.empty()) {
                        nextCapture = captureDeadline(scheduledCapture, pickup->pickedAt, period);
                        captureTime = std::clamp(std::chrono::ceil<std::chrono::milliseconds>(Clock::now() - pickup->pickedAt),
                            1ms, std::chrono::ceil<std::chrono::milliseconds>(period));
                    }
                }
                if (!error.empty()) recordStreamEvent(true, session->status().traceId,
                    {{"event", "capture_error"}, {"message", QString::fromStdString(error)}});
                if (!frame) {
                    // A static desktop can apply the queue policy without producing a picture.
                    if (requested && error.empty() && setup.pipelineError.empty()) {
                        auto toggled = session->status().videoSettings;
                        toggled.allowEncodeSkipping = !toggled.allowEncodeSkipping;
                        if (*requested == toggled) {
                            session->resolveVideoSettings(true);
                            settingsDeadline = {};
                        }
                    }
                    if (!error.empty()) nextCapture = Clock::now() + 250ms;
                    if (!rate.outputOnly) ++emptyCaptures;
                    if (hasImage) ++imagesWithoutOutput;
                } else {
                    pendingFrame.emplace(PendingFrame{std::move(*frame), requested, std::move(error), signIn});
                    sendPendingFrame(Clock::now());
                }

                if (!pendingFrame && (pipelineOutputReady ||
                    ((frame || rate.outputOnly) && Clock::now() >= nextCapture && session->readyForDesktopCapture(captureTime))))
                    update();
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    }
};
}
