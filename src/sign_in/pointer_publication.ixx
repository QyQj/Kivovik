export module kivovik.pointer_publication;
import std;
import kivovik.input;

namespace kivovik::host {
// One worker publishes, the stream process samples without waiting. Odd
// revisions are in progress. Every shared value is independently atomic.
export class PointerPublication {
    using Time = std::chrono::steady_clock::time_point;
    static_assert(std::atomic<Time>::is_always_lock_free && std::atomic_uint64_t::is_always_lock_free);
    std::atomic_uint64_t revision_{};
    std::atomic<Time> sampled_{};
    std::atomic_uintptr_t handle_{}, monitor_{};
    std::atomic<MouseEvidence> evidence_{};
    std::atomic_bool visible_{}, suppressed_{}, shell_{};
    std::array<std::atomic_int, 14> values_{};

public:
    std::atomic_bool reportsInput{};
    std::atomic_bool refreshDevices{true};
    std::atomic_bool supportsLockKeys{}; // Formerly zero-filled padding in older exchanges.
    std::atomic_uint32_t inputEpoch{};

    void publish(const std::optional<PointerState>& value)
    {
        // A replacement writer may inherit an odd revision after a worker exits.
        const auto writing = revision_.load() | 1;
        revision_ = writing;
        if (value) {
            const auto& p = *value;
            const auto& s = p.layout.shared;
            const auto& v = p.layout.desktop;
            const std::array coords{p.position.x, p.position.y, p.clip.left, p.clip.top, p.clip.right, p.clip.bottom,
                                    s.left, s.top, s.right, s.bottom, v.left, v.top, v.right, v.bottom};
            for (std::size_t i = 0; i < coords.size(); ++i) values_[i] = coords[i];
            sampled_ = p.sampled;
            handle_ = p.handle;
            monitor_ = p.layout.monitor;
            evidence_ = p.mouse;
            visible_ = p.visible;
            suppressed_ = p.suppressed;
            shell_ = p.shell;
        } else sampled_ = Time{};
        revision_ = writing + 1;
    }

    std::optional<PointerState> read() const
    {
        const auto before = revision_.load();
        if (!before || (before & 1)) return {};
        const auto& a = values_;
        PointerState p{before, sampled_.load(), {{a[6], a[7], a[8], a[9]}, {a[10], a[11], a[12], a[13]}, monitor_.load()},
            {a[0], a[1]}, {a[2], a[3], a[4], a[5]}, handle_.load(), evidence_.load(), visible_, suppressed_, shell_};
        if (before != revision_ || p.sampled == Time{}) return {};
        return p;
    }
};
}
