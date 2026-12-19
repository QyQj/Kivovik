export module kivovik.connection_metrics;

import std;
import kivovik.session;

namespace kivovik {

export class ConnectionMetrics {
    using Clock = std::chrono::steady_clock;
    std::optional<Clock::time_point> started;
    Clock::time_point lastSample{}, lastLowBudget{};
    unsigned previousLimitBps = 0;

    int sampleBandwidth(const SessionStatus& view, Clock::time_point now, bool streaming)
    {
        using namespace std::chrono_literals;
        const auto limit = view.hostLimitBps;
        const auto sample = view.hostSampleReceived;
        // The host reports its video limit after reserving audio bandwidth.
        if (!streaming || !started || sample < *started + 5s || now - sample > 2500ms
            || !view.hostActive || view.videoSettingsPending || !limit || !view.hostTargetBps
            || view.hostTargetBps > limit * 0.60) {
            lastLowBudget = {};
            return 0;
        }
        if (sample == lastLowBudget && limit == previousLimitBps) return bandwidthDeficitPercent;
        const bool sustained = lastLowBudget != Clock::time_point{} && limit == previousLimitBps
            && sample > lastLowBudget && sample - lastLowBudget <= 2500ms;
        previousLimitBps = limit;
        lastLowBudget = sample;
        return sustained ? int(100LL * (limit - view.hostTargetBps) / limit) : 0;
    }

public:
    int seconds = 0;
    double rttMs = -1;
    double variationMs = -1;
    double lossPercent = -1;
    int bandwidthDeficitPercent = 0;

    bool update(const SessionStatus& view, Clock::time_point now, bool minimized = false)
    {
        const auto before = std::tuple{seconds, rttMs, variationMs, lossPercent, bandwidthDeficitPercent};
        const bool recovering = view.recovery != RecoveryStage::none;
        const bool active = view.state == SessionState::controlling && !recovering;
        if (active && !started) started = now;
        if (!active && !recovering) started.reset();
        seconds = started ? int(std::chrono::duration_cast<std::chrono::seconds>(now - *started).count()) : 0;
        bandwidthDeficitPercent = sampleBandwidth(view, now, active && !minimized);
        lossPercent = active ? view.videoPacketLossPercent.value_or(-1) : -1;

        if (!active || !view.videoRoundTrip) {
            lastSample = {};
            rttMs = variationMs = -1;
        } else {
            const double nextMs = view.videoRoundTrip->count() / 1000.0;
            // Repeated UI ticks share one pong. Equal RTTs on distinct pongs mean zero variation.
            if (view.hostSampleReceived != lastSample || nextMs != rttMs) {
                variationMs = rttMs >= 0 ? std::abs(nextMs - rttMs) : -1;
                rttMs = nextMs;
                lastSample = view.hostSampleReceived;
            }
        }
        return before != std::tuple{seconds, rttMs, variationMs, lossPercent, bandwidthDeficitPercent};
    }
};

}
