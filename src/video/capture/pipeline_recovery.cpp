module kivovik.video:pipeline_recovery;

import std;

namespace kivovik {

class PipelineRecovery {
    using Time = std::chrono::steady_clock::time_point;
    Time retryAt{};
    unsigned failures = 0;
    unsigned consecutiveFrames = 0;
    bool previouslyWorking = false;

public:
    constexpr bool ready(Time now) const { return now >= retryAt; }
    constexpr bool retrying() const { return failures != 0; }

    constexpr int failed(Time now)
    {
        constexpr std::array delaysMs{0, 500, 2000, 8000};
        consecutiveFrames = 0;
        // Avoid repeatedly interrupting compatibility capture on unsupported hardware.
        const auto delay = failures < delaysMs.size() ? delaysMs[failures++] : (previouslyWorking ? 30000 : -1);
        retryAt = delay < 0 ? Time::max() : now + std::chrono::milliseconds(delay);
        return delay;
    }

    constexpr void delivered()
    {
        previouslyWorking = true;
        if (failures && ++consecutiveFrames >= 60) failures = 0;
    }
};

static_assert([] {
    using namespace std::chrono_literals;
    const std::chrono::steady_clock::time_point start{1s};
    PipelineRecovery recovery;
    if (recovery.failed(start) != 0 || !recovery.ready(start)) return false;
    if (recovery.failed(start) != 500 || recovery.ready(start + 499ms) || !recovery.ready(start + 500ms)) return false;
    if (recovery.failed(start + 500ms) != 2000 || recovery.failed(start + 2500ms) != 8000) return false;
    auto unsupported = recovery;
    if (unsupported.failed(start + 11s) != -1 || unsupported.ready(start + 1h)) return false;
    recovery.delivered();
    if (recovery.failed(start + 11s) != 30000 || !recovery.ready(start + 41s)) return false;
    for (int i = 0; i < 60; ++i) recovery.delivered();
    return !recovery.retrying() && recovery.failed(start + 42s) == 0;
}());
}
