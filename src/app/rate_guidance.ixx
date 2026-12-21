export module kivovik.rate_guidance;

import std;
import kivovik.session;

namespace kivovik {

export class RateGuidance {
    using Clock = std::chrono::steady_clock;
    Clock::time_point started{}, lastSample{}, lowSince{}, recoveredSince{};
    unsigned configuredLimit = 0;
    bool reminded = false;
    bool choosing = false;
    unsigned samples = 0;
    int worstRtt = 0;
    double worstLoss = 0;

public:
    void start(Clock::time_point now, bool firstStream)
    {
        *this = {};
        started = now;
        choosing = firstStream;
    }

    bool running() const { return started != Clock::time_point{}; }
    void cancelSelection() { choosing = false; }

    std::optional<unsigned> choose(Clock::time_point now)
    {
        using namespace std::chrono_literals;
        if (!choosing || now - started < 5s) return {};
        choosing = false;
        if (samples < 2) return 14;
        if (worstLoss >= 2 || worstRtt >= 100) return 8;
        return worstLoss <= 0.2 && worstRtt <= 30 ? 30 : 14;
    }

    bool observe(const SessionStatus& sample)
    {
        using namespace std::chrono_literals;
        const auto now = sample.hostSampleReceived;
        if (!running() || now <= lastSample || now < started) return false;
        if (choosing && sample.videoRoundTrip && sample.videoPacketLossPercent) {
            ++samples;
            worstRtt = std::max(worstRtt, int(sample.videoRoundTrip->count() / 1000));
            worstLoss = std::max(worstLoss, *sample.videoPacketLossPercent);
        }
        const auto target = sample.hostTargetBps;
        const auto limit = sample.hostLimitBps;
        if (configuredLimit != sample.videoSettings.bitrate) {
            configuredLimit = sample.videoSettings.bitrate;
            reminded = false;
            lowSince = recoveredSince = {};
        }
        if (now - lastSample > 2500ms) lowSince = recoveredSince = {};
        lastSample = now;
        if (now - started < 12s || !sample.hostActive || !target || !limit
            || limit + sample.hostAudioReservedBps != configuredLimit || sample.videoSettingsPending) {
            lowSince = recoveredSince = {};
            return false;
        }
        if (target >= limit * 0.85) {
            if (recoveredSince == Clock::time_point{}) recoveredSince = now;
            if (now - recoveredSince >= 3s) reminded = false;
        } else recoveredSince = {};
        if (target > limit * 0.65 || reminded) {
            lowSince = {};
            return false;
        }
        if (lowSince == Clock::time_point{}) lowSince = now;
        if (now - lowSince < 8s) return false;
        reminded = true;
        return true;
    }
};

}
