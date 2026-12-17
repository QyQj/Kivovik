module kivovik.session:reconnect_plan;

import kivovik.session;
import std;

namespace kivovik::session_detail {
struct ReconnectPlan {
    using Time = std::chrono::steady_clock::time_point;
    static constexpr auto wait = std::chrono::seconds(3);
    static constexpr auto retryInterval = std::chrono::seconds(3);
    static constexpr auto limit = std::chrono::seconds(60);

    std::string device;
    std::wstring name;
    std::string trace;
    VideoSettings settings;
    MouseMode mode;
    Time started;
    Time nextAttempt;
    Time awaitFrameSince{};
    int attempts = 0;

    RecoveryStage disconnectedStage(Time now) const
    {
        if (attempts) return RecoveryStage::reconnecting;
        return now - started < wait ? RecoveryStage::grace : RecoveryStage::waiting;
    }

    int remaining(Time now) const
    {
        return std::max(0, static_cast<int>(std::chrono::ceil<std::chrono::seconds>(started + limit - now).count()));
    }
};
}
