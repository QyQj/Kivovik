module;
#include <QJsonObject>
#include <QLoggingCategory>
#include <QString>

module kivovik.session;
import :stream_log;
import kivovik.audio_transport;
import std;

namespace kivovik {
void recordCompositorBoost(const std::string& traceId, bool enable, std::int32_t result)
{
    recordStreamEvent(false, traceId, {{"event", "compositor_boost"}, {"enable", enable},
        {"hresult", QStringLiteral("0x%1").arg(quint32(result), 8, 16, QLatin1Char('0'))}});
}

SessionRuntime::SessionRuntime(std::optional<DisplayRefresh> refresh)
{
    QJsonObject display;
    if (refresh) {
        const auto hr = refresh->disableVirtualizationResult;
        display = {{"vblankVirtualizationDisabled", hr == 0},
                   {"vblankHresult", QStringLiteral("0x%1").arg(quint32(hr), 8, 16, QLatin1Char('0'))},
                   {"requestedSwapInterval", refresh->swapInterval},
                   {"amdFreeSync", QString::fromStdString(refresh->amdFreeSync)}};
    }
    startStreamLogs(std::move(display));
}

SessionRuntime::~SessionRuntime()
{
    if (!audio::waitForAudioWorkers(std::chrono::seconds(1)))
        qWarning("Audio devices are still closing at shutdown");
    stopStreamLogs();
}

std::wstring streamLogDirectory() { return streamLogFolder().toStdWString(); }

int PresentationTiming::confirmedSourceGapMs() const
{
    if (!frame.host) return 0;
    const auto& host = *frame.host;
    if (host.imagesWithoutOutput || host.sourceGapMs < 90
        || std::abs(std::int64_t(host.sendGapMs) - host.sourceGapMs) > 20) return 0;
    return host.sourceGapMs;
}

std::string_view PresentationTiming::longestStage() const
{
    if (swapWaitMs >= streamStallMs) return "window_swap";
    std::string_view stage = "output_gap";
    std::int64_t largest = 0;
    const auto consider = [&](std::int64_t ms, std::string_view name) {
        if (ms > largest) {
            largest = ms;
            stage = name;
        }
    };
    consider(swapWaitMs, "window_swap");
    consider(uiWaitMs, "ui_dispatch");
    consider(decodeWorkMs, "decode");
    consider(decoderQueueMs, "decoder_queue");
    consider(guiPickupMs, "gui_pickup");
    consider(presentationWaitMs, "presentation_queue");
    consider(receiverQueueMs, "receiver_queue");
    consider(frame.assembleMs, "receive_payload");
    const auto sourceGapMs = confirmedSourceGapMs();
    if (frame.host) {
        const auto& host = *frame.host;
        consider(encodeMs, "encode");
        consider(std::int64_t(host.captureWorkMs) - encodeMs - sourceGapMs, "capture");
        consider(host.sendQueueWaitMs, "packet_pacing");
        if (host.sendGapMs >= 0) {
            // Compare intervals because the machines have different clock origins.
            consider(std::int64_t(frame.arrivalGapMs) - host.sendGapMs, "delivery_gap");
            consider(std::int64_t(host.sendGapMs) - host.captureWorkMs - host.sendQueueWaitMs - sourceGapMs,
                     host.imagesWithoutOutput > 0 ? "encoder_pending" : "host_output_gap");
        } else {
            consider(std::int64_t(frame.arrivalGapMs) - host.captureWorkMs, "receive_gap");
        }
    } else {
        consider(frame.arrivalGapMs, "receive_gap");
    }
    if (largest >= streamStallMs / 2) return stage;
    if (sourceGapMs && !skippedOutputFrames && outputGapMs - sourceGapMs < streamStallMs / 2) return "source_update_gap";
    return "output_gap";
}

std::string_view PresentationTiming::gapEvent() const
{
    return longestStage() == "source_update_gap" ? "source_wait" : "stall";
}
}
