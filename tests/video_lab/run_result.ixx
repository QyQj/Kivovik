export module video_lab.run_result;

import std;

namespace lab {
export struct RunResult {
    static constexpr int cancelled = 2;

    bool timed;
    bool ready = false;
    bool complete = false;
    std::optional<int> outcome;

    void observe(std::string_view line)
    {
        if (line.starts_with("READY ")) ready = true;
        if (ready && line == "COMPLETE") complete = true;
    }

    int childExit(bool normal, int code) const
    {
        if (!normal) return 1;
        if (timed && code == cancelled) return cancelled;
        return !code && ready && (!timed || complete) ? 0 : 1;
    }

    int finish(int code)
    {
        if (!outcome) outcome = code;
        return *outcome;
    }

    void close()
    {
        if (timed) finish(cancelled);
    }

    int exitCode(int eventCode) const
    {
        if (!timed) return eventCode;
        return outcome.value_or(eventCode ? eventCode : cancelled);
    }
};
}
