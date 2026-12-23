export module kivovik.session:runtime;

import std;

namespace kivovik {
export struct DisplayRefresh {
    std::int32_t disableVirtualizationResult;
    int swapInterval;
    std::string amdFreeSync;
};

export void recordCompositorBoost(const std::string& traceId, bool enable, std::int32_t result);

// Construct after the application and destroy after all session producers.
export class SessionRuntime {
public:
    explicit SessionRuntime(std::optional<DisplayRefresh> refresh = {});
    ~SessionRuntime();
    SessionRuntime(const SessionRuntime&) = delete;
    SessionRuntime& operator=(const SessionRuntime&) = delete;
};
}
