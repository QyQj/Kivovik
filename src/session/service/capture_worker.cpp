module;
#include <windows.h>
#include <psapi.h>
#include <QJsonObject>
#include <QObject>
#include <QTimer>

module kivovik.session:capture_worker;

import kivovik.session;
import :stream_log;
import :desktop_source;
import :tray_video;
import kivovik.sign_in;
import kivovik.session_display;
import std;

namespace kivovik {

using CaptureClock = std::chrono::steady_clock;

class CaptureWorker : public QObject {
public:
    CaptureWorker(SessionService::FrameSource frameSource, VideoCapabilities sourceCapabilities)
        : source(std::move(frameSource)), declaredCapabilities(std::move(sourceCapabilities))
    {
        connect(&progressTimer, &QTimer::timeout, this, [this] { sampleController(); });
        connect(&displayTimer, &QTimer::timeout, this, [this] {
            try {
                if (sessionDisplay && sessionDisplay->attached()) {
                    if (sessionDisplay->active()) return;
                } else if (desktop && desktop->virtualDisplayIntact()) return;
            } catch (const std::exception& failure) {
                qWarning("Cannot verify virtual display: %s", failure.what());
            }
            displayTimer.stop();
            if (displayLost) displayLost();
        });
    }

    bool capturesWindowsDesktop() const { return !source; }
    DesktopSource desktopSource;
    std::optional<TrayVideo> trayVideo;

    void attachTray(std::wstring channel)
    {
        try {
            trayVideo.emplace(channel);
        } catch (const std::exception& failure) {
            qWarning("Cannot attach tray capture: %s", failure.what());
        }
    }
    std::optional<VideoCapabilities> resumedCapabilities;
    std::function<void()> displayLost;
    ControllerProgress controller;
    std::atomic<CaptureClock::time_point> sessionTick{};

    void setSessionDisplay(std::shared_ptr<sign_in::SessionDisplay> display)
    {
        sessionDisplay = std::move(display);
        if (sessionDisplay && sessionDisplay->attached()) displayTimer.start(std::chrono::milliseconds(250));
    }

    void watchController(std::string id)
    {
        if (!traceId.empty()) sampleController();
        traceId = std::move(id);
        if (traceId.empty()) progressTimer.stop();
        else {
            lastCheck = CaptureClock::now();
            lastPause = {};
            progressTimer.start(std::chrono::milliseconds(streamStallMs / 2));
        }
    }

    VideoCapabilities capabilities(std::string& error)
    {
        if (source) return declaredCapabilities;
        if (desktopSource.update()) {
            startingStream = true;
            recovery = VideoRecovery{};
            refreshRetryAt = {};
        }
        if (desktopSource.usesWorker()) {
            loginCapabilities = desktopSource.active();
            return desktopSource.capabilities(error);
        }
        loginCapabilities = false;
        if (!desktop) desktop.emplace();
        return desktop->capabilities(error);
    }

    CaptureSetupTiming takeSetupTiming() { return desktop ? desktop->takeSetupTiming() : CaptureSetupTiming{}; }

    bool capturedNewImage() const { return desktopSource.usesWorker() ? desktopSource.client.capturedNewImage() : (desktop && desktop->capturedNewImage()); }

    std::optional<CapturePipelineStats> pipelineStats() const
    {
        if (desktopSource.usesWorker()) return desktopSource.client.pipelineStats();
        return desktop ? desktop->pipelineStats() : std::nullopt;
    }

    std::optional<EncodedVideoFrame> capture(VideoSettings settings, VideoCaptureRate rate, bool encrypted,
                                             std::optional<CapturePickup>& pickup, std::string& error)
    {
        if (rate.recovery && (!recovery || !recovery->requiresIdr() || rate.recovery->requiresIdr())) {
            recovery = rate.recovery;
            refreshRetryAt = {};
        }
        const auto now = CaptureClock::now();
        if (now < refreshRetryAt) return {};
        std::optional<EncodedVideoFrame> frame;
        if (!source && desktopSource.update()) {
            if (desktop) desktop->suspendCapture();
            if (desktopSource.active()) loginCapabilities = true;
            if (!desktopSource.active() && (loginCapabilities || !desktop)) {
                std::string probeError;
                resumedCapabilities = capabilities(probeError);
                if (!probeError.empty()) qWarning("Desktop capture after login: %s", probeError.c_str());
            }
            startingStream = true;
            recovery = VideoRecovery{};
            refreshRetryAt = {};
        }
        if (!source && !rate.outputOnly) prepareOutput(settings);
        if (!source && desktopSource.usesWorker()) {
            rate.recovery = recovery;
            frame = desktopSource.capture(settings, rate, encrypted, pickup);
            if (displayTimer.isActive() && sessionDisplay && !sessionDisplay->active()) {
                if (displayLost) displayLost();
                return {};
            }
        } else if (source) {
            startingStream |= encoderParametersChanged(sourceSettings, settings) || screenChanged(sourceSettings, settings);
            sourceSettings = settings;
            if (!rate.outputOnly) settings.bitrate = rate.bitrate;
            rate.recovery = recovery;
            frame = source(settings, rate);
            if (frame && !frame->bytes.empty()) {
                const auto format = std::tuple{frame->width, frame->height, frame->encoder};
                startingStream |= sourceFormat != format;
                sourceFormat = format;
            }
        } else {
            if (!desktop) desktop.emplace();
            if (!rate.outputOnly) {
                settings.bitrate = rate.bitrate;
                desktop->setSettings(settings);
                if (settings.hasVirtualOutputs() && !displayTimer.isActive()) displayTimer.start(std::chrono::milliseconds(250));
                if (!settings.hasVirtualOutputs() && !(sessionDisplay && sessionDisplay->attached())) displayTimer.stop();
                if (recovery && !desktop->requestIndependentRefresh(*recovery)) desktop->restartEncoder();
            }
            frame = desktop->capture(pickup, error, std::move(rate));
        }

        if (!frame) {
            if (recovery && !error.empty()) delayRefresh(now);
            return {};
        }
        startingStream |= frame->streamStart;
        if (!frame->bytes.empty() && !frame->pairedChroma()) {
            frame->bytes.resize(frame->bytesWithoutFiller().size());
            if (frame->bytes.empty()) return {};
        }
        if (frame->rejectedBytes || frame->bytes.size() > maxDesktopFrameBytes) {
            error = std::format("Encoded frame exceeds the 4 MiB session limit ({} bytes)",
                                std::max(frame->rejectedBytes, frame->bytes.size()));
            recovery = VideoRecovery{};
            frame->rejectedBytes = std::max(frame->rejectedBytes, frame->bytes.size());
            frame->bytes.clear();
            return frame;
        }
        if (frame->bytes.empty()) return frame;
        if (startingStream && !frame->keyFrame) return {};
        if (frame->keyFrame) {
            frame->streamStart = std::exchange(startingStream, false);
            recovery.reset();
        }
        if (frame->ltrRecovery && recovery && !recovery->requiresIdr()) recovery.reset();
        if (!frame->appliedBudget) frame->appliedBudget = rate.budget;
        return frame;
    }

    bool restoreScreenSettings(const VideoSettings& previous)
    {
        if (source) return true;
        try {
            startingStream = true;
            if (sessionDisplay) {
                if (previous.hasVirtualOutputs() && !sessionDisplay->attached()) return false;
                auto settings = previous;
                prepareOutput(settings);
                return previous.hasVirtualOutputs() ? sessionDisplay->matches(previous) : !sessionDisplay->attached();
            }
            if (!desktop || desktop->displayRestoreFailed()) return false;
            desktop->setSettings(previous);
            if (previous.hasVirtualOutputs()) return desktop->virtualDisplayIntact();
            displayTimer.stop();
            return true;
        } catch (const std::exception& error) {
            qWarning("Could not restore the confirmed display settings: %s", error.what());
            return false;
        }
    }

    void reset()
    {
        displayTimer.stop();
        desktop.reset();
        startingStream = true;
        desktopSource.reset();
        sessionDisplay.reset();
        loginCapabilities = false;
        resumedCapabilities.reset();
        displayLost = {};
        sourceSettings = {};
        sourceFormat.reset();
        recovery.reset();
        refreshRetryAt = {};
    }

private:
    QTimer displayTimer{this};
    std::shared_ptr<sign_in::SessionDisplay> sessionDisplay;
    bool loginCapabilities = false;

    void restoreOutput()
    {
        displayTimer.stop();
        try {
            desktopSource.client.suspend();
        } catch (const std::exception& error) {
            qWarning("Cannot suspend capture before restoring displays: %s", error.what());
        }
        sessionDisplay->restore();
        startingStream = true;
    }

    void prepareOutput(VideoSettings& settings)
    {
        if (!sessionDisplay) return;
        if (sessionDisplay->attached() && !settings.hasVirtualOutputs()) {
            restoreOutput();
            return;
        }
        if (!settings.hasVirtualOutputs()) return;
        if (!sessionDisplay->matches(settings)) {
            if (displayTimer.isActive() && !sessionDisplay->active())
                throw std::runtime_error("虚拟屏已失效。");
            desktopSource.client.suspend();
            startingStream = true;
            sessionDisplay->activate(settings);
            displayTimer.start(std::chrono::milliseconds(250));
        }
        // The display owner already applied this mode. The capture process must
        // never request a second monitor or take ownership of the system layout.
        settings.outputs = {};
        settings.display = {};
        settings.virtualDisplay.reset();
    }

    QTimer progressTimer{this};
    std::string traceId;
    CaptureClock::time_point lastCheck{};
    CaptureClock::time_point lastPause{};

    void sampleController()
    {
        const auto now = CaptureClock::now();
        const auto observerGap = streamElapsedMs(lastCheck, now);
        lastCheck = now;
        const auto guiGap = streamElapsedMs(controller.guiTick.load(), now);
        const auto sessionGap = streamElapsedMs(sessionTick.load(), now);
        // The normal GUI statistics timer runs every 300 ms even without video.
        if (guiGap < 450 && sessionGap < streamStallMs * 3 / 4 && observerGap < 150) {
            lastPause = {};
            return;
        }
        if (lastPause != CaptureClock::time_point{} && now - lastPause < std::chrono::seconds(1)) return;
        lastPause = now;
        QJsonObject sample{{"event", "controller_pause"}, {"guiGapMs", guiGap}, {"sessionGapMs", sessionGap},
            {"observerGapMs", observerGap}, {"dispatchedFrame", controller.dispatchedFrame.load()},
            {"decodingFrame", controller.decodingFrame.load()}, {"decodedFrame", controller.decodedFrame.load()},
            {"submittedFrame", controller.submittedFrame.load()}, {"swappedFrame", controller.swappedFrame.load()}};
        PROCESS_MEMORY_COUNTERS_EX memory{};
        if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory)))
            sample.insert("privateMiB", static_cast<qint64>(memory.PrivateUsage >> 20));
        recordStreamEvent(false, traceId, std::move(sample));
    }

    SessionService::FrameSource source;
    VideoCapabilities declaredCapabilities;
    std::optional<DesktopVideo> desktop;
    VideoSettings sourceSettings;
    std::optional<std::tuple<int, int, VideoEncoder>> sourceFormat;
    bool startingStream = true;
    std::optional<VideoRecovery> recovery;
    CaptureClock::time_point refreshRetryAt{};

    void delayRefresh(CaptureClock::time_point now)
    {
        refreshRetryAt = now + std::chrono::milliseconds(250);
    }
};
}
