module;
#include <d3d11_4.h>
#include <wrl/client.h>
#include <QDateTime>
#include <QPointer>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QScreen>
#include <QThread>
#include <QTimer>

module kivovik.desktop_presentation;

import :worker;
import :compositor_clock;
import kivovik.session;
import kivovik.desktop_item;
import kivovik.video_preferences;
import kivovik.presentation_queue;
import std;

namespace kivovik {

using Microsoft::WRL::ComPtr;

struct DesktopPresentation::Impl : QObject {
    Impl(DesktopItem& item, SessionService& session, const SessionStatus& status,
                        std::function<void(DesktopEvent)> notify);
    ~Impl() override;

    void observeWindow(QQuickWindow* window, bool allowRefreshBoost);
    void updateWindowObservation();
    void stopObservingWindow();
    bool setMinimized(bool minimized);
    bool minimized() const { return remoteMinimized; }
    bool ready() const { return displayReady; }
    QQuickWindow* window() const { return remoteDisplay; }
    bool hasFrame() const { return !desktopItem.frameSize().isEmpty(); }
    bool hasUserFrame() const { return userFrame && hasFrame(); }
    QString displayedVideoFormat() const
    {
        if (!hasFrame()) return {};
        const auto codec = displayedCodec == VideoCodec::hevc ? QStringLiteral("HEVC") : codecName(displayedCodec);
        return codec + (displayedChroma444 ? QStringLiteral(" · 4:4:4") : QStringLiteral(" · 4:2:0"));
    }
    bool usesLocalCursor() const { return displayedLocalCursor; }
    QSize sourceSize() const { return displayedSourceSize; }
    QString loadingStage() const;
    const QString& message() const { return frameMessage; }
    const QString& diagnostics() const { return diagnosticText; }
    const QString& stats() const { return videoStats; }
    const CodecLoad& codecLoad() const { return displayedLoad; }

    void setFrameSkipping(bool allowDecode, bool allowRender);
    void resetVideo();
    void decodeDesktop(EncodedVideoFrame frame);
    void sampleDesktopStats(std::string_view surfaceCursor);
    void refreshDesktopStats();

private:
    using VideoClock = std::chrono::steady_clock;

    DesktopItem& desktopItem;
    SessionService& session;
    const SessionStatus& view;
    std::function<void(DesktopEvent)> notify;
    Microsoft::WRL::ComPtr<ID3D11Device> displayDevice;
    bool displayReady = false;
    QString frameMessage;
    QString videoStats;
    VideoCodec displayedCodec = VideoCodec::h264;
    bool displayedChroma444 = false;
    bool displayedNative444 = false;
    VideoEncoder displayedEncoder = VideoEncoder::software;
    QThread videoThread;
    VideoWorker* videoWorker;
    quint64 videoEpoch = 0;
    bool videoBusy = false;
    bool remoteMinimized = false;
    bool signInStream = false;
    bool userFrame = false;
    bool waitingForKeyFrame = true;
    VideoClock::time_point lastFpsSample{};
    VideoClock::time_point lastDesktopFrame{};
    VideoClock::time_point lastDiagnosticSample{};
    VideoClock::time_point watchingSince{};
    VideoClock::time_point lastWaitingReport{};
    VideoClock::time_point lastIdrRequest{};
    std::int64_t lastReceivedNumber = 0;
    QPointer<QQuickWindow> remoteDisplay;
    bool refreshBoostEnabled = false;
    CompositorClockBoost refreshBoost;
    std::string currentSurfaceCursor;
    ControllerCursorMonitor cursorMonitor;
    struct WindowObservation {
        std::mutex mutex;
        bool active = true;
    };
    std::shared_ptr<WindowObservation> observation;
    QString recentStall;
    QString diagnosticText;
    struct WindowSubmission {
        PresentationTiming timing;
        VideoClock::time_point submitted;
        quint64 epoch;
        std::optional<std::tuple<VideoCodec, bool, bool>> confirmChroma;
        std::shared_ptr<AudioSync> audioSync;
        std::string signInTrace;
        bool resumePresentation = false;
    };
    struct QueuedPresent {
        DecodedVideoFrame image;
        PresentationTiming timing;
        VideoCodec codec;
        VideoEncoder encoder;
        bool streamStart;
        bool localCursor;
        bool chroma444;
        bool native444;
        std::uint32_t encodeTimeUs;
        int fps;
        VideoClock::time_point readyAt;
    };
    std::mutex swapMutex;
    std::optional<WindowSubmission> pendingSwap;
    std::optional<WindowSubmission> syncingSwap;
    PresentationQueue presentationQueue;
    bool allowRenderSkipping = true;
    QTimer presentationTimer;
    std::optional<QueuedPresent> queuedPresent;
    VideoClock::duration longestGap{};
    VideoClock::duration displayedGap{};
    int decodedThisSecond = 0;
    CodecLoad intervalLoad, displayedLoad;
    std::optional<int> displayedFps;
    QSize displayedSourceSize;
    std::uint32_t displayedEncodeTimeUs = 0;
    std::uint32_t displayedDecodeTimeUs = 0;
    bool displayedHardwareDecode = false;
    bool displayedGpuTexture = false;
    bool displayedLocalCursor = false;

    bool controlling() const { return view.state == SessionState::controlling; }
    void requestNextFrame();
    void requestDecoderRefresh(std::string_view reason);
    void setDisplayDevice(Microsoft::WRL::ComPtr<ID3D11Device> device, bool ready);
    void updateDiagnosticText(const QString& value);
    void reportFrame(const PresentationTiming& timing, std::string_view event);
    void discardPresentations();
    bool deferUntilSwap();
    void pumpPresentation();
    void startDecode();
    void commitPresentation(QueuedPresent next, VideoClock::time_point now);
    void presentDesktop(DecodedVideoFrame image, VideoCodec codec, VideoEncoder encoder,
                        bool streamStart, bool localCursor, bool chroma444, bool native444, std::uint32_t encodeTimeUs);
    void publishCodecLoad(bool reset = false)
    {
        const auto sample = std::exchange(intervalLoad, {});
        const auto next = reset ? CodecLoad{} : sample;
        if (next == displayedLoad) return;
        displayedLoad = next;
        notify(DesktopEvent::codecLoad);
    }
    void setFrameMessage(const QString& message)
    {
        if (frameMessage == message) return;
        frameMessage = message;
        notify(DesktopEvent::message);
    }
    void clearDesktop(const QString& message = {});
};

namespace {
QString stageName(std::string_view stage)
{
    if (stage == "window_swap") return QStringLiteral("Qt 窗口换帧");
    if (stage == "ui_dispatch") return QStringLiteral("解码完成后等待界面");
    if (stage == "decode") return QStringLiteral("控制端解码");
    if (stage == "decoder_queue") return QStringLiteral("等待解码线程执行");
    if (stage == "presentation_queue") return QStringLiteral("等待按顺序显示");
    if (stage == "receiver_queue") return QStringLiteral("已收帧在会话队列中等待");
    if (stage == "gui_pickup") return QStringLiteral("等待界面取走已收帧");
    if (stage == "receive_payload") return QStringLiteral("等待视频帧数据收齐");
    if (stage == "source_update_gap") return QStringLiteral("等待 Windows 提供新桌面画面");
    if (stage == "encoder_pending") return QStringLiteral("采到新画面后等待编码输出");
    if (stage == "encode") return QStringLiteral("被控端编码");
    if (stage == "capture" || stage == "capturing") return QStringLiteral("被控端采集与编码");
    if (stage == "packet_pacing") return QStringLiteral("被控端等待分包发送");
    if (stage == "delivery_gap") return QStringLiteral("发送到收齐期间的间隔增大");
    if (stage == "host_output_gap" || stage == "no_encoded_frame") return QStringLiteral("被控端等待新帧");
    if (stage == "scheduled") return QStringLiteral("等待下次采集");
    if (stage == "receive_gap") return QStringLiteral("收帧间隔增大（缺少发送端数据）");
    return QStringLiteral("阶段待定");
}
}

DesktopPresentation::Impl::Impl(DesktopItem& item, SessionService& session, const SessionStatus& status,
                                         std::function<void(DesktopEvent)> notify)
    : desktopItem(item), session(session), view(status), notify(std::move(notify)), videoWorker(new VideoWorker)
{
    desktopItem.textureError = [this] {
        clearDesktop(QStringLiteral("无法显示远端画面。"));
        this->notify(DesktopEvent::textureError);
    };
    presentationTimer.setSingleShot(true);
    presentationTimer.setTimerType(Qt::PreciseTimer);
    connect(&presentationTimer, &QTimer::timeout, this, [this] { pumpPresentation(); });
    videoWorker->moveToThread(&videoThread);
    QObject::connect(&videoThread, &QThread::finished, videoWorker, &QObject::deleteLater);
    videoThread.start();
}

DesktopPresentation::Impl::~Impl()
{
    desktopItem.textureError = {};
    stopObservingWindow();
    videoThread.quit();
    videoThread.wait();
}

void DesktopPresentation::Impl::stopObservingWindow()
{
    refreshBoost.setTarget({});
    cursorMonitor.observe({});
    if (!observation) return;
    if (remoteDisplay) disconnect(remoteDisplay, nullptr, this, nullptr);
    // A direct render-thread callback may already have passed Qt's disconnect check.
    std::lock_guard lock(observation->mutex);
    observation->active = false;
}

void DesktopPresentation::Impl::observeWindow(QQuickWindow* window, bool allowRefreshBoost)
{
    if (!window || remoteDisplay == window) return;
    stopObservingWindow();
    if (observation) setDisplayDevice({}, false);
    remoteDisplay = window;
    refreshBoostEnabled = allowRefreshBoost;
    observation = std::make_shared<WindowObservation>();
    connect(window, &QWindow::activeChanged, this, &Impl::updateWindowObservation);
    connect(window, &QWindow::visibilityChanged, this, &Impl::updateWindowObservation);
    connect(window, &QObject::destroyed, this, &Impl::updateWindowObservation);
    updateWindowObservation();
    const auto observe = [this, window](auto signal, auto callback) {
        connect(window, signal, this, [token = observation, callback = std::move(callback)] {
            std::lock_guard lock(token->mutex);
            if (token->active) callback();
        }, Qt::DirectConnection);
    };
    session.post([](Session& current) { current.awaitDisplayDevice(); });
    observe(&QQuickWindow::beforeSynchronizing, [this] {
        std::lock_guard lock(swapMutex);
        if (!pendingSwap) return;
        if (syncingSwap && pendingSwap->epoch == syncingSwap->epoch && !pendingSwap->confirmChroma)
            pendingSwap->confirmChroma = syncingSwap->confirmChroma;
        syncingSwap = std::exchange(pendingSwap, {});
    });
    observe(&QQuickWindow::frameSwapped, [this] {
        std::optional<WindowSubmission> swapped;
        {
            std::lock_guard lock(swapMutex);
            swapped = std::exchange(syncingSwap, {});
        }
        if (!swapped) return;
        if (!swapped->signInTrace.empty()) {
            const auto at = VideoClock::now();
            QMetaObject::invokeMethod(this, [this, id = std::move(swapped->signInTrace),
                                            frame = std::uint32_t(swapped->timing.frame.number), at] {
                session.post([id, frame, at](Session& current) { current.recordSignInSwap(id, frame, at); });
            }, Qt::QueuedConnection);
        }
        if (swapped->confirmChroma) {
            QMetaObject::invokeMethod(this, [this, epoch = swapped->epoch, format = *swapped->confirmChroma] {
                if (controlling() && epoch == videoEpoch)
                    session.post([format](Session& current) {
                    const auto [codec, chroma444, native] = format;
                    current.confirmVideoChroma(codec, chroma444, native);
                });
            }, Qt::QueuedConnection);
        }
        session.controllerProgress().swappedFrame.store(swapped->timing.frame.number, std::memory_order_relaxed);
        if (swapped->audioSync)
            swapped->audioSync->swapped(std::uint32_t(swapped->timing.frame.number), VideoClock::now());
        if (swapped->resumePresentation) {
            QMetaObject::invokeMethod(this, [this, epoch = swapped->epoch] {
                if (epoch == videoEpoch) pumpPresentation();
            }, Qt::QueuedConnection);
        }
        const auto swapWaitMs = streamElapsedMs(swapped->submitted, VideoClock::now());
        if (swapWaitMs >= streamStallMs || (swapWaitMs >= streamStallMs / 2
            && swapped->timing.outputGapMs >= streamStallMs && swapped->timing.gapEvent() == "source_wait")) {
            swapped->timing.swapWaitMs = swapWaitMs;
            QMetaObject::invokeMethod(this, [this, value = *swapped] {
                if (controlling() && !remoteMinimized && value.epoch == videoEpoch && value.submitted >= watchingSince)
                    reportFrame(value.timing, "stall");
            }, Qt::QueuedConnection);
        }
    });
    if (window->rendererInterface()->graphicsApi() != QSGRendererInterface::Direct3D11) {
        setDisplayDevice({}, true);
        return;
    }
    observe(&QQuickWindow::sceneGraphInitialized, [this, window, token = observation] {
        ComPtr<ID3D11Device> device = sceneDevice(window);
        if (device) {
            ComPtr<ID3D11Multithread> threads;
            if ((device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) || FAILED(device.As(&threads)))
                device.Reset();
            else
                threads->SetMultithreadProtected(TRUE);
        }
        QMetaObject::invokeMethod(this, [this, token, device] {
            if (token == observation) setDisplayDevice(device, true);
        }, Qt::QueuedConnection);
    });
    observe(&QQuickWindow::sceneGraphInvalidated, [this, token = observation] {
        QMetaObject::invokeMethod(this, [this, token] {
            if (token == observation) setDisplayDevice({}, false);
        }, Qt::QueuedConnection);
    });
}

bool DesktopPresentation::Impl::setMinimized(bool minimized)
{
    if (remoteMinimized == minimized) return false;
    remoteMinimized = minimized;
    if (minimized) userFrame = false;
    updateWindowObservation();
    publishCodecLoad(true);
    if (controlling()) {
        session.post([minimized](Session& current) { current.setVideoPaused(minimized); });
        reportFrame({}, minimized ? "minimized" : "restored");
    }
    ++videoEpoch;
    videoBusy = false;
    waitingForKeyFrame = true;
    discardPresentations();
    watchingSince = VideoClock::now();
    requestNextFrame();
    if (!minimized) {
        lastDesktopFrame = {};
        longestGap = displayedGap = {};
        lastFpsSample = VideoClock::now();
        decodedThisSecond = 0;
    }
    if (controlling() && displayedSourceSize.isEmpty()) notify(DesktopEvent::status);
    return true;
}

QString DesktopPresentation::Impl::loadingStage() const
{
    if (!controlling() || view.recovery != RecoveryStage::none || !displayedSourceSize.isEmpty()) return {};
    if (!displayReady) return QStringLiteral("display");
    if (queuedPresent) return QStringLiteral("present");
    if (videoBusy) return QStringLiteral("decode");
    if (view.videoReceiveState == VideoReceiveState::inactive) return QStringLiteral("decoders");
    if (view.videoReceiveState == VideoReceiveState::connecting) return QStringLiteral("channel");
    if (!view.videoCapabilities) return QStringLiteral("negotiate");
    if (view.expectedFrameBytes > 0) return QStringLiteral("receive");
    if (view.videoSettingsPending) return QStringLiteral("settings");
    return QStringLiteral("wait");
}

void DesktopPresentation::Impl::requestNextFrame()
{
    session.requestDesktopFrame(controlling() && displayReady && !remoteMinimized
        && !(videoBusy && waitingForKeyFrame) && !presentationQueue.full());
}

void DesktopPresentation::Impl::requestDecoderRefresh(std::string_view reason)
{
    if (!controlling() || !displayReady || remoteMinimized) return;
    lastIdrRequest = VideoClock::now();
    session.post([id = view.traceId, reason = std::string(reason)](Session& current) {
        if (current.status().traceId == id) current.invalidateVideoDecoder(reason);
    });
}

void DesktopPresentation::Impl::resetVideo()
{
    currentSurfaceCursor.clear();
    signInStream = view.signInDesktop;
    updateWindowObservation();
    ++videoEpoch;
    lastIdrRequest = {};
    requestDecoderRefresh("display_ready");
    lastDesktopFrame = {};
    lastDiagnosticSample = {};
    watchingSince = VideoClock::now();
    lastWaitingReport = {};
    lastReceivedNumber = 0;
    auto& progress = session.controllerProgress();
    progress.guiTick = watchingSince;
    progress.dispatchedFrame = progress.decodingFrame = progress.decodedFrame = 0;
    progress.submittedFrame = progress.swappedFrame = 0;
    recentStall.clear();
    updateDiagnosticText({});
    videoBusy = false;
    waitingForKeyFrame = true;
    lastFpsSample = VideoClock::now();
    decodedThisSecond = 0;
    QMetaObject::invokeMethod(videoWorker, [worker = videoWorker] { worker->reset(); }, Qt::QueuedConnection);
    clearDesktop();
    requestNextFrame();
}

void DesktopPresentation::Impl::setDisplayDevice(ComPtr<ID3D11Device> device, bool ready)
{
    if (displayReady == ready && displayDevice.Get() == device.Get()) return;
    const bool replaced = displayReady && ready;
    displayDevice = std::move(device);
    displayReady = ready;
    if (!ready) {
        session.post([](Session& current) { current.awaitDisplayDevice(); });
    } else {
        // Probe the very device used by Qt. Retain it while decoding and discard obsolete results.
        QMetaObject::invokeMethod(videoWorker, [this, target = displayDevice] {
            const auto caps = availableHardwareVideoDecoders(target.Get());
            QMetaObject::invokeMethod(this, [this, target, caps] {
                if (!displayReady || displayDevice.Get() != target.Get()) return;
                session.post([caps](Session& current) { current.setDecoderCapabilities(availableVideoDecoders(), caps); });
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    }
    if (controlling()) {
        PresentationTiming change;
        change.frame.number = lastReceivedNumber;
        reportFrame(change, !ready ? "display_unavailable" : replaced ? "display_replaced" : "display_ready");
        resetVideo();
        notify(DesktopEvent::status);
    }
}

void DesktopPresentation::Impl::updateDiagnosticText(const QString& value)
{
    if (diagnosticText == value) return;
    diagnosticText = value;
    notify(DesktopEvent::diagnostics);
}

void DesktopPresentation::Impl::reportFrame(const PresentationTiming& timing, std::string_view event)
{
    const auto id = view.traceId;
    if (id.empty()) return;
    if (event == "stall") {
        recentStall = QStringLiteral("最近卡顿 %1（第 %2 帧） · %3 ms\n耗时阶段 %4")
            .arg(QTime::currentTime().toString("HH:mm:ss")).arg(timing.frame.number)
            .arg(std::max({timing.outputGapMs, timing.swapWaitMs, timing.decodeWorkMs, timing.uiWaitMs})).arg(stageName(timing.longestStage()));
        if (const int sourceGap = timing.confirmedSourceGapMs())
            recentStall += QStringLiteral("\n出图间隔 %1 ms · 源画面间隔 %2 ms").arg(timing.outputGapMs).arg(sourceGap);
        updateDiagnosticText(recentStall);
    }
    session.post([id, timing, event](Session& current) {
        if (current.status().traceId == id) current.reportPresentation(timing, event);
    });
}

void DesktopPresentation::Impl::decodeDesktop(EncodedVideoFrame frame)
{
    if (remoteMinimized) return;
    // After unlock the sign-in image can remain visible until the new stream starts.
    if (frame.streamStart || view.signInDesktop) signInStream = view.signInDesktop;
    if (frame.streamStart || frame.bytes.empty()) {
        ++videoEpoch;
        videoBusy = false;
        discardPresentations();
    }
    lastReceivedNumber = frame.timing.number;
    frame.timing.queuedForPresentationAt = VideoClock::now();
    presentationQueue.push(std::move(frame));
    pumpPresentation();
}

void DesktopPresentation::Impl::discardPresentations()
{
    presentationTimer.stop();
    presentationQueue.clear();
    {
        std::lock_guard lock(swapMutex);
        pendingSwap.reset();
        syncingSwap.reset();
    }
    queuedPresent.reset();
}

void DesktopPresentation::Impl::setFrameSkipping(bool allowDecode, bool allowRender)
{
    presentationQueue.allowDecodeSkipping = allowDecode;
    allowRenderSkipping = allowRender;
    if (queuedPresent) pumpPresentation();
}

bool DesktopPresentation::Impl::deferUntilSwap()
{
    if (allowRenderSkipping) return false;
    // Arm the wake-up under the same lock that moves the submission to the render thread.
    std::lock_guard lock(swapMutex);
    auto& previous = pendingSwap ? pendingSwap : syncingSwap;
    if (!previous) return false;
    previous->resumePresentation = true;
    return true;
}

void DesktopPresentation::Impl::pumpPresentation()
{
    if (!controlling() || remoteMinimized || !displayReady) return;
    if (queuedPresent && !deferUntilSwap()) {
        const auto now = VideoClock::now();
        const auto& timing = queuedPresent->timing.frame;
        const auto due = presentationQueue.deadline(now, queuedPresent->fps,
            timing.host ? timing.host->sourceGapMs : 0, timing.receivedAt);
        if (remoteDisplay && remoteDisplay->isExposed() && due > now) {
            const auto wait = std::chrono::ceil<std::chrono::milliseconds>(due - now);
            if (!presentationTimer.isActive() || presentationTimer.remainingTime() > wait.count())
                presentationTimer.start(wait);
        } else {
            presentationTimer.stop();
            auto next = std::move(*queuedPresent);
            queuedPresent.reset();
            commitPresentation(std::move(next), now);
        }
    }
    if (!videoBusy && !queuedPresent && !presentationQueue.empty()) startDecode();
    requestNextFrame();
    if (displayedSourceSize.isEmpty()) notify(DesktopEvent::status);
}

void DesktopPresentation::Impl::startDecode()
{
    while (waitingForKeyFrame && !presentationQueue.empty() && !presentationQueue.front().keyFrame
           && !presentationQueue.front().bytes.empty()) {
        const auto now = VideoClock::now();
        if (now - lastIdrRequest >= std::chrono::milliseconds(500)) requestDecoderRefresh("await_keyframe");
        const auto frame = presentationQueue.pop();
        if (now - lastDiagnosticSample >= std::chrono::seconds(1)) {
            reportFrame({.frame = frame.timing, .bytes = static_cast<int>(frame.bytes.size()),
                .width = frame.width, .height = frame.height}, "await_keyframe");
            lastDiagnosticSample = now;
        }
    }
    if (presentationQueue.empty()) return;
    const auto backlog = presentationQueue.backlog(VideoClock::now());
    const int queued = presentationQueue.size();
    auto reference = presentationQueue.takeReference(backlog);
    auto frame = presentationQueue.pop();
    const bool unavailable = frame.bytes.empty();
    PresentationTiming timing{.frame = frame.timing, .bytes = static_cast<int>(frame.bytes.size()),
        .width = frame.width, .height = frame.height, .keyFrame = frame.keyFrame,
        .hardwareEncode = frame.encoder == VideoEncoder::hardware, .encodeMs = static_cast<int>(frame.encodeTimeUs / 1000)};
    timing.queuedFrames = queued;
    timing.encodeUs = frame.encodeTimeUs;
    timing.pacingSkipped = reference ? 1 : 0;
    timing.pacingBacklogMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(backlog).count());
    waitingForKeyFrame = unavailable;
    videoBusy = true;
    session.controllerProgress().dispatchedFrame.store(timing.frame.number, std::memory_order_relaxed);
    const auto dispatched = VideoClock::now();
    timing.receiverQueueMs = streamElapsedMs(frame.timing.receivedAt, frame.timing.dequeuedAt);
    timing.guiPickupMs = streamElapsedMs(frame.timing.dequeuedAt, frame.timing.queuedForPresentationAt);
    timing.compressedWaitMs = streamElapsedMs(frame.timing.queuedForPresentationAt, dispatched);
    timing.presentationWaitMs = timing.compressedWaitMs;
    QMetaObject::invokeMethod(videoWorker, [this, epoch = videoEpoch, frame = std::move(frame), timing, dispatched,
                                            device = displayDevice, reference = std::move(reference)]() mutable {
        session.controllerProgress().decodingFrame.store(timing.frame.number, std::memory_order_relaxed);
        const auto decodeStart = VideoClock::now();
        timing.decoderQueueMs = streamElapsedMs(dispatched, decodeStart);
        std::expected<std::optional<DecodedVideoFrame>, std::string> result;
        const bool streamStart = frame.streamStart;
        try {
            result = videoWorker->decode(frame, device.Get(), reference);
        } catch (const std::exception& error) {
            result = std::unexpected(error.what());
        }
        const bool unavailable = frame.bytes.empty();
        const auto deviceRemoved = device ? device->GetDeviceRemovedReason() : S_OK;
        if (FAILED(deviceRemoved))
            qWarning("D3D11 device removed (0x%08X)", static_cast<unsigned>(deviceRemoved));
        if (FAILED(deviceRemoved) || (!result && (!usesVideoPipeline(frame.codec) || frame.chroma444)))
            videoWorker->reset();
        session.controllerProgress().decodedFrame.store(timing.frame.number, std::memory_order_relaxed);
        const auto decoded = VideoClock::now();
        timing.decodeWorkMs = streamElapsedMs(decodeStart, decoded);
        QMetaObject::invokeMethod(this, [this, epoch, result = std::move(result), unavailable, timing, decoded,
                                         codec = frame.codec, encoder = frame.encoder, chroma444 = frame.chroma444,
                                         native = frame.native444, streamStart, localCursor = frame.localCursor,
                                         encodeTimeUs = frame.encodeTimeUs, fps = frame.frameRate, deviceRemoved]() mutable {
            if (epoch != videoEpoch || !controlling()) return;
            videoBusy = false;
            waitingForKeyFrame = unavailable;
            const auto now = VideoClock::now();
            timing.uiWaitMs = streamElapsedMs(decoded, now);
            if (FAILED(deviceRemoved)) {
                const auto message = QStringLiteral("Direct3D 11 设备失效（0x%1），正在等待显示设备恢复。")
                    .arg(static_cast<quint32>(deviceRemoved), 8, 16, QLatin1Char('0'));
                timing.error = result ? message.toStdString() : result.error();
                reportFrame(timing, "decode_error");
                setDisplayDevice({}, false);
                clearDesktop(message);
                if (remoteDisplay) remoteDisplay->update();
                return;
            }
            if (!result) {
                requestDecoderRefresh("decode_error");
                timing.error = result.error();
                reportFrame(timing, "decode_error");
                waitingForKeyFrame = true;
                const auto reason = QString::fromStdString(timing.error);
                session.post([codec, chroma444, native, reason](Session& current) {
                    current.confirmVideoChroma(codec, chroma444, native, reason.toStdWString());
                });
                setFrameMessage(QStringLiteral("等待完整关键帧。") + reason);
            } else if (*result && !remoteMinimized) {
                queuedPresent.emplace(QueuedPresent{std::move(**result), timing, codec, encoder, streamStart,
                    localCursor, chroma444, native, encodeTimeUs, fps, now});
            } else if (unavailable || now - lastDiagnosticSample >= std::chrono::seconds(1)) {
                reportFrame(timing, unavailable ? "capture_unavailable" : (remoteMinimized ? "minimized" : "no_decoder_output"));
                lastDiagnosticSample = now;
            }
            if (unavailable) {
                clearDesktop(QStringLiteral("远端画面暂不可用。可打开画质设置选择其他分辨率或编码。"));
                notify(DesktopEvent::releaseInput);
            }
            pumpPresentation();
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void DesktopPresentation::Impl::commitPresentation(QueuedPresent next, VideoClock::time_point now)
{
    auto& timing = next.timing;
    timing.readyWaitMs = streamElapsedMs(next.readyAt, now);
    timing.presentationWaitMs += timing.readyWaitMs;
    timing.decodeUs = next.image.decodeTimeUs;
    presentationQueue.committed(now, next.fps, timing.frame.host ? timing.frame.host->sourceGapMs : 0);
    timing.hardwareDecode = next.image.hardwareDecoded;
    timing.outputGapMs = streamElapsedMs(lastDesktopFrame, now);
    const auto previousFrame = session.controllerProgress().submittedFrame.load(std::memory_order_relaxed);
    if (lastDesktopFrame != VideoClock::time_point{} && previousFrame > 0 && timing.frame.number > previousFrame)
        timing.skippedOutputFrames = timing.frame.number - previousFrame - 1;
    if (remoteDisplay && (remoteDisplay->isExposed() || !allowRenderSkipping)) {
        std::lock_guard lock(swapMutex);
        const auto confirmChroma = next.streamStart || view.videoSettingsPending
            ? std::optional{std::tuple{next.codec, next.chroma444, next.native444}}
            : (pendingSwap ? pendingSwap->confirmChroma : std::nullopt);
        pendingSwap.emplace(WindowSubmission{timing, now, videoEpoch, confirmChroma, view.audioSync,
            view.signInDesktop ? view.traceId : std::string{}});
    }
    if (timing.outputGapMs >= streamStallMs || timing.decodeWorkMs >= streamStallMs
        || timing.uiWaitMs >= streamStallMs) {
        reportFrame(timing, timing.gapEvent());
        lastDiagnosticSample = now;
    } else if (timing.pacingSkipped) {
        reportFrame(timing, "pacing_skip");
    } else if (std::max({timing.receiverQueueMs, timing.guiPickupMs, timing.decoderQueueMs,
                         timing.decodeWorkMs, timing.uiWaitMs, timing.presentationWaitMs}) >= streamStallMs / 2) {
        reportFrame(timing, "frame_delay");
    } else if (next.streamStart || now - lastDiagnosticSample >= std::chrono::seconds(1)) {
        reportFrame(timing, next.streamStart ? "stream_start" : "output_sample");
        lastDiagnosticSample = now;
    }
    session.controllerProgress().submittedFrame.store(timing.frame.number, std::memory_order_relaxed);
    if (next.streamStart || view.recovery != RecoveryStage::none || view.videoSettingsPending)
        publishCodecLoad(true);
    else
        intervalLoad.observe(next.fps, next.encodeTimeUs, next.image.decodeTimeUs);
    presentDesktop(std::move(next.image), next.codec, next.encoder, next.streamStart,
        next.localCursor, next.chroma444, next.native444, next.encodeTimeUs);
    if (view.recovery == RecoveryStage::restoring) {
        session.post([id = view.traceId, received = timing.frame.receivedAt](Session& current) {
            current.confirmRecoveryFrame(id, received);
        });
    }
}

void DesktopPresentation::Impl::presentDesktop(DecodedVideoFrame image, VideoCodec codec, VideoEncoder encoder,
                    bool streamStart, bool localCursor, bool chroma444, bool native444, std::uint32_t encodeTimeUs)
{
    const QSize encodedSize(image.width, image.height);
    const QSize sourceSize(image.sourceWidth ? image.sourceWidth : image.width,
        image.sourceHeight ? image.sourceHeight : image.height);
    const bool sizeChanged = desktopItem.frameSize() != encodedSize;
    const bool sourceChanged = displayedSourceSize != sourceSize;
    const bool drsSwitch = usesVideoPipeline(codec) && displayedCodec == codec && sizeChanged && !sourceChanged;
    const bool streamChanged = (streamStart && !drsSwitch) || displayedCodec != codec
        || displayedEncoder != encoder || displayedChroma444 != chroma444 || displayedNative444 != native444;
    const bool gpuTexture = image.d3d11RgbaTexture != nullptr;
    const bool decoderChanged = displayedHardwareDecode != image.hardwareDecoded || displayedGpuTexture != gpuTexture;
    displayedHardwareDecode = image.hardwareDecoded;
    displayedGpuTexture = gpuTexture;
    const bool nextUserFrame = !view.signInDesktop && !signInStream;
    const bool statusChanged = !hasFrame() || displayedLocalCursor != localCursor || userFrame != nextUserFrame;
    userFrame = nextUserFrame;
    displayedLocalCursor = localCursor;
    displayedCodec = codec;
    displayedChroma444 = chroma444;
    displayedNative444 = native444;
    displayedEncoder = encoder;
    displayedSourceSize = sourceSize;
    displayedDecodeTimeUs = image.decodeTimeUs;
    desktopItem.setFrame(std::make_shared<DecodedVideoFrame>(std::move(image)));
    if (!frameMessage.isEmpty()) setFrameMessage({});
    displayedEncodeTimeUs = encodeTimeUs;
    const auto now = VideoClock::now();
    if (streamChanged || sourceChanged) {
        displayedFps.reset();
        decodedThisSecond = 0;
        lastFpsSample = now;
        longestGap = displayedGap = {};
    } else if (lastDesktopFrame != VideoClock::time_point{}) {
        longestGap = std::max(longestGap, now - lastDesktopFrame);
    }
    lastDesktopFrame = now;
    if (streamChanged || sourceChanged || sizeChanged || decoderChanged) refreshDesktopStats();
    ++decodedThisSecond;
    notify(DesktopEvent::frame);
    if (statusChanged) notify(DesktopEvent::status);
}

void DesktopPresentation::Impl::updateWindowObservation()
{
    const bool visible = controlling() && !remoteMinimized && remoteDisplay && remoteDisplay->isVisible()
        && remoteDisplay->visibility() != QWindow::Minimized && remoteDisplay->isExposed() && remoteDisplay->screen();
    const auto window = visible ? reinterpret_cast<HWND>(remoteDisplay->winId()) : nullptr;
    const bool foreground = window && GetForegroundWindow() == window;
    const bool boost = refreshBoostEnabled && foreground && remoteDisplay->isActive() && view.recovery == RecoveryStage::none;
    refreshBoost.setTarget(boost ? std::string_view(view.traceId) : std::string_view{});
    if (window && !currentSurfaceCursor.empty()) {
        const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
        cursorMonitor.observe({view.traceId, reinterpret_cast<std::uintptr_t>(monitor),
            remoteDisplay->screen()->refreshRate(), view.capture == CaptureState::captured,
            displayedLocalCursor, remoteDisplay->visibility() == QWindow::FullScreen, currentSurfaceCursor,
            foreground, refreshBoost.held()});
    } else {
        cursorMonitor.observe({});
    }
}

void DesktopPresentation::Impl::sampleDesktopStats(std::string_view surfaceCursor)
{
    const auto now = VideoClock::now();
    if (controlling()) session.controllerProgress().guiTick.store(now, std::memory_order_relaxed);
    currentSurfaceCursor = surfaceCursor;
    updateWindowObservation();
    if (controlling() && !remoteMinimized) {
        const auto age = streamElapsedMs(lastDesktopFrame == VideoClock::time_point{} ? watchingSince : lastDesktopFrame, now);
        QString waiting;
        PresentationTiming watch;
        watch.frame.number = lastReceivedNumber;
        std::string_view waitingEvent;
        if (age >= 250) {
            const bool hostBlocked = !view.hostPhase.empty() && view.hostSampleReceived > lastDesktopFrame
                && now - view.hostSampleReceived < std::chrono::seconds(2)
                && (view.hostPhase == "capturing" || view.hostPhase == "encoder_pending"
                    || view.hostPhase == "packet_pacing");
            if (!hasFrame() || videoBusy || view.expectedFrameBytes || hostBlocked) {
                waiting = QStringLiteral("已等画面 %1 ms").arg(age);
                watch.outputGapMs = age;
                waitingEvent = videoBusy ? "waiting_decode" : "waiting_frame";
                if (videoBusy) waiting += QStringLiteral("\n已交给解码线程");
                else if (view.expectedFrameBytes)
                    waiting += QStringLiteral("\n已收 %1 / %2 字节").arg(view.partialFrameBytes).arg(view.expectedFrameBytes);
                if (!view.hostPhase.empty() && now - view.hostSampleReceived < std::chrono::seconds(2))
                    waiting += QStringLiteral("\n对端最近报告 %1").arg(stageName(view.hostPhase));
            }
        }
        if (remoteDisplay && remoteDisplay->isExposed()) {
            std::lock_guard lock(swapMutex);
            const auto& pending = syncingSwap ? syncingSwap : pendingSwap;
            if (pending && streamElapsedMs(pending->submitted, now) >= 250) {
                watch = pending->timing;
                watch.swapWaitMs = streamElapsedMs(pending->submitted, now);
                waitingEvent = "waiting_swap";
                waiting = QStringLiteral("Qt 窗口已等换帧 %1 ms").arg(watch.swapWaitMs);
            }
        }
        if (!waitingEvent.empty() && now - lastWaitingReport >= std::chrono::seconds(1)) {
            reportFrame(watch, waitingEvent);
            lastWaitingReport = now;
        }
        if (!waiting.isEmpty() && !recentStall.isEmpty()) waiting += QLatin1Char('\n');
        updateDiagnosticText(waiting + recentStall);
    }
    if (remoteMinimized || !hasFrame()) return;
    const auto elapsed = std::chrono::duration<double>(now - lastFpsSample).count();
    if (elapsed < 1.0) return;
    publishCodecLoad();
    displayedFps = qRound(decodedThisSecond / elapsed);
    displayedGap = std::exchange(longestGap, {});
    if (lastDesktopFrame != VideoClock::time_point{})
        displayedGap = std::max(displayedGap, now - lastDesktopFrame);
    if (decodedThisSecond == 0) {
        displayedEncodeTimeUs = 0;
        displayedDecodeTimeUs = 0;
    }
    decodedThisSecond = 0;
    lastFpsSample = now;
    refreshDesktopStats();
}

void DesktopPresentation::Impl::refreshDesktopStats()
{
    const auto missing = QStringLiteral("—");
    const auto milliseconds = [](double microseconds) {
        return QStringLiteral("%1 ms").arg(microseconds / 1000.0, 0, 'f', 1);
    };
    const auto encodeMode = displayedEncoder == VideoEncoder::hardware ? QStringLiteral("硬编") : QStringLiteral("软编");
    const auto chroma = !displayedChroma444 ? QStringLiteral(" 4:2:0")
        : displayedNative444 ? QStringLiteral(" 4:4:4 原生") : QStringLiteral(" 4:4:4 双子帧");
    const auto decodeMode = displayedHardwareDecode ? QStringLiteral("硬解") : QStringLiteral("软解");
    const auto fps = displayedFps ? QString::number(*displayedFps) : missing;
    const auto bitrate = view.receivedVideoBitsPerSecond
        ? QString::number(*view.receivedVideoBitsPerSecond / 1'000'000.0, 'f', 2) : missing;
    const auto budget = view.hostTargetBps
        ? QString::number(view.hostTargetBps / 1'000'000.0, 'f', 2) : missing;
    const auto packetLoss = view.videoPacketLossPercent
        ? QStringLiteral("%1%").arg(*view.videoPacketLossPercent, 0, 'f', 2) : missing;
    const auto roundTrip = view.videoRoundTrip ? milliseconds(view.videoRoundTrip->count()) : missing;
    const auto encode = displayedEncodeTimeUs ? milliseconds(displayedEncodeTimeUs) : missing;
    const auto decode = displayedDecodeTimeUs ? milliseconds(displayedDecodeTimeUs) : missing;
    const auto size = desktopItem.frameSize();
    auto resolution = QStringLiteral("%1×%2").arg(displayedSourceSize.width()).arg(displayedSourceSize.height());
    if (size != displayedSourceSize)
        resolution += QStringLiteral("（DRS %1×%2）").arg(size.width()).arg(size.height());
    const auto decodeLabel = displayedGpuTexture ? QStringLiteral("解码提交") : QStringLiteral("解码");
    const auto transport = view.videoEncrypted ? QStringLiteral("加密 UDP") : QStringLiteral("明文 UDP");
    const auto gap = displayedGap.count() ? milliseconds(std::chrono::duration<double, std::micro>(displayedGap).count()) : missing;
    auto stats = QStringLiteral("格式 %1 · %2 / %3\n分辨率 %4\n帧率 / 上限 %5 / %6 fps\n视频 %7\n"
                                "实收 / 码率上限 %8 / %9 Mbps\n实时预算 %10 Mbps\nUDP 丢包率 %11\n控制 RTT %12\n最长出图间隔 %13\n编码 %14 · %15 %16")
        .arg(codecName(displayedCodec) + chroma, encodeMode, decodeMode)
        .arg(resolution).arg(fps, 3)
        .arg(view.videoSettings.frameRate).arg(transport).arg(bitrate, 6).arg(view.videoSettings.bitrate / 1'000'000)
        .arg(budget, 6).arg(packetLoss, roundTrip, gap).arg(encode, 8).arg(decodeLabel, decode);
    if (view.audioActive) {
        const auto skew = view.audioOffsetMs ? QStringLiteral("%1 ms").arg(*view.audioOffsetMs) : missing;
        stats += QStringLiteral("\n声音 Opus %1 kbps · %2+%3 · 实收 %4 kbps"
                                "\n缺包 %5 · 恢复 %6 · PLC %7 ms"
                                "\n迟到 %8 · 欠载 %9 · 缓冲 %10 ms"
                                "\n音画偏差估算 %11 · 校正 %12 ppm")
            .arg(audio::profile(view.audioQuality).bitrate / 1000)
            .arg(audio::profile(view.audioQuality).data).arg(view.audioParity).arg(view.audioWireKbps)
            .arg(view.audioMissing).arg(view.audioRecovered).arg(view.audioPlcMs)
            .arg(view.audioLate).arg(view.audioUnderruns).arg(view.audioBufferMs)
            .arg(skew).arg(view.audioCorrectionPpm);
    }
    if (stats != videoStats) {
        videoStats = std::move(stats);
        notify(DesktopEvent::stats);
    }
}

void DesktopPresentation::Impl::clearDesktop(const QString& message)
{
    discardPresentations();
    publishCodecLoad(true);
    displayedLocalCursor = false;
    displayedSourceSize = {};
    userFrame = false;
    if (hasFrame()) desktopItem.setFrame({});
    setFrameMessage(message);
    if (!videoStats.isEmpty()) {
        videoStats.clear();
        notify(DesktopEvent::stats);
    }
}

DesktopPresentation::DesktopPresentation(DesktopItem& item, SessionService& session, const SessionStatus& status,
                                         std::function<void(DesktopEvent)> notify)
    : impl(std::make_unique<Impl>(item, session, status, std::move(notify))) {}

DesktopPresentation::~DesktopPresentation() = default;

void DesktopPresentation::observeWindow(QQuickWindow* window, bool allowRefreshBoost)
{
    impl->observeWindow(window, allowRefreshBoost);
}
bool DesktopPresentation::setMinimized(bool minimized) { return impl->setMinimized(minimized); }
bool DesktopPresentation::minimized() const { return impl->minimized(); }
bool DesktopPresentation::ready() const { return impl->ready(); }
QQuickWindow* DesktopPresentation::window() const { return impl->window(); }
bool DesktopPresentation::hasFrame() const { return impl->hasFrame(); }
bool DesktopPresentation::hasUserFrame() const { return impl->hasUserFrame(); }
QString DesktopPresentation::displayedVideoFormat() const { return impl->displayedVideoFormat(); }
bool DesktopPresentation::usesLocalCursor() const { return impl->usesLocalCursor(); }
QSize DesktopPresentation::sourceSize() const { return impl->sourceSize(); }
QString DesktopPresentation::loadingStage() const { return impl->loadingStage(); }
const QString& DesktopPresentation::message() const { return impl->message(); }
const QString& DesktopPresentation::diagnostics() const { return impl->diagnostics(); }
const QString& DesktopPresentation::stats() const { return impl->stats(); }
const CodecLoad& DesktopPresentation::codecLoad() const { return impl->codecLoad(); }
void DesktopPresentation::setFrameSkipping(bool allowDecode, bool allowRender)
{
    impl->setFrameSkipping(allowDecode, allowRender);
}
void DesktopPresentation::resetVideo() { impl->resetVideo(); }
void DesktopPresentation::decodeDesktop(EncodedVideoFrame frame) { impl->decodeDesktop(std::move(frame)); }
void DesktopPresentation::sampleDesktopStats(std::string_view surfaceCursor) { impl->sampleDesktopStats(surfaceCursor); }
void DesktopPresentation::refreshDesktopStats() { impl->refreshDesktopStats(); }
}
