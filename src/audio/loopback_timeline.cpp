module kivovik.audio:loopback_timeline;

import std;

namespace kivovik::audio {
// All positions and lengths use the endpoint's per-channel sample clock.
class LoopbackTimeline {
    unsigned rate_;
    unsigned capacity_;
    std::optional<std::uint64_t> next_;
    std::uint64_t idle_{};

public:
    LoopbackTimeline(unsigned rate, unsigned capacity) : rate_(rate), capacity_(capacity) {}

    std::uint64_t idleSilence(std::chrono::milliseconds elapsed)
    {
        using namespace std::chrono_literals;
        // Allow two normal device periods for a late callback. Compute the
        // cumulative total to preserve fractional samples at 44.1 kHz.
        if (elapsed <= 20ms) return 0;
        const auto total = std::uint64_t((elapsed - 20ms).count()) * rate_ / 1000;
        if (total <= idle_) return 0;
        if (total - idle_ > rate_ / 4) throw std::runtime_error("Loopback worker stalled");
        return total - std::exchange(idle_, total);
    }

    struct Adjustment {
        std::uint64_t silence{};
        std::uint64_t skip{};
    };

    Adjustment packet(std::uint64_t position, unsigned count, bool timestampValid)
    {
        const auto idle = std::exchange(idle_, 0);
        if (!timestampValid) {
            next_.reset();
            return {};
        }
        const auto expected = next_ ? *next_ + idle : position;
        // A device may suspend its clock during silence. Once overlap exceeds
        // the entire buffer no queued packet can still cover the idle interval.
        if (expected > position && expected - position > capacity_) {
            if (!idle) throw std::runtime_error("Loopback device clock moved backwards");
            next_ = position + count;
            return {};
        }
        if (position > expected && position - expected > rate_ / 4) {
            if (!idle) throw std::runtime_error("Loopback device clock jumped");
            // Wall-clock idle padding and device samples drift independently.
            next_ = position + count;
            return {};
        }
        next_ = std::max(expected, position + count);
        if (position > expected) return {position - expected, 0};
        return {0, std::min<std::uint64_t>(count, expected - position)};
    }
};
}
