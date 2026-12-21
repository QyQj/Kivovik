module;
#include <windows.h>
#include <psapi.h>
#include <QJsonObject>
#include <QObject>
#include <QTimer>

module kivovik.session:capture_worker;

import kivovik.session;
import :stream_log;
import std;

namespace kivovik {

using CaptureClock = std::chrono::steady_clock;

class CaptureWorker : public QObject {
public:
    CaptureWorker(SessionService::FrameSource frameSource, VideoCapabilities sourceCapabilities)
        : source(std::move(frameSource)), declaredCapabilities(std::move(sourceCapabilities))
    {
        connect(&progressTimer, &QTimer::timeout, this, [this] { sampleController(); });
    }

    ControllerProgress controller;
    std::atomic<CaptureClock::time_point> sessionTick{};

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
        if (!desktop) desktop.emplace();
        return desktop->capabilities(error);
    }

    CaptureSetupTiming takeSetupTiming() { return desktop ? desktop->takeSetupTiming() : CaptureSetupTiming{}; }

    bool capturedNewImage() const { return desktop && desktop->capturedNewImage(); }

    std::optional<CapturePipelineStats> pipelineStats() const
    {
        return desktop ? desktop->pipelineStats() : std::nullopt;
    }

    std::optional<EncodedVideoFrame> capture(VideoSettings settings, VideoCaptureRate rate,
                                             std::optional<CapturePickup>& pickup, std::string& error)
    {
        if (rate.recovery && (!recovery || !recovery->requiresIdr() || rate.recovery->requiresIdr())) {
            recovery = rate.recovery;
            refreshRetryAt = {};
        }
        const auto now = CaptureClock::now();
        if (now < refreshRetryAt) return {};
        std::optional<EncodedVideoFrame> frame;
        if (source) {
            startingStream |= encoderParametersChanged(sourceSettings, settings);
            sourceSettings = settings;
            settings.bitrate = rate.bitrate;
            frame = source(settings, recovery.has_value());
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

    void reset()
    {
        desktop.reset();
        sourceSettings = {};
        sourceFormat.reset();
        startingStream = true;
        recovery.reset();
        refreshRetryAt = {};
    }

private:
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
