module kivovik.audio:loopback_clock;

import std;

namespace kivovik::audio {
// The capture thread observes a packet's end when WASAPI hands it off.
// Device frame numbers are useful even if the loopback QPC has a large bias.
class LoopbackClock {
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    struct Observation {
        std::uint64_t end;
        Time read;
    };

    unsigned rate_;
    std::uint64_t next_{}, windowStart_{};
    unsigned consecutive_{};
    Observation anchor_{};
    std::optional<Observation> earliest_;
    double scale_ = 1.0;

    Clock::duration duration(std::uint64_t frames) const
    {
        return std::chrono::round<Clock::duration>(std::chrono::duration<double>(frames * scale_ / rate_));
    }

    Time project(Observation from, std::uint64_t end) const
    {
        return from.read + duration(end - from.end);
    }

    void reset()
    {
        consecutive_ = 0;
        earliest_.reset();
        scale_ = 1.0;
    }

    Time estimate(std::uint64_t position, unsigned count, Time read)
    {
        using namespace std::chrono_literals;
        const Observation current{position + count, read};
        if (consecutive_ && position != next_) reset();
        next_ = current.end;
        if (consecutive_) {
            const auto error = read - project(anchor_, next_);
            // A whole-period phase change must not become a new rate estimate.
            if (error < -3ms || error > 6ms) reset();
        }
        if (!consecutive_) {
            anchor_ = current;
            windowStart_ = next_;
        }

        // Scheduling can delay a read. Keep the earliest arrival relative to
        // the sample clock in each second, not the average callback latency.
        if (!earliest_ || read < project(*earliest_, next_)) earliest_ = current;
        if (next_ - windowStart_ >= rate_) {
            const auto span = earliest_->end - anchor_.end;
            if (span >= rate_ / 2) {
                const double seconds = std::chrono::duration<double>(earliest_->read - anchor_.read).count();
                scale_ = std::clamp(seconds * rate_ / span, 0.998, 1.002);
            }
            anchor_ = *earliest_;
            windowStart_ = next_;
            earliest_.reset();
        }
        auto end = project(anchor_, next_);
        if (earliest_) end = std::min(end, project(*earliest_, next_));
        if (consecutive_ < 3) ++consecutive_;
        return consecutive_ == 3 ? end - duration(count) : Time{};
    }

public:
    explicit LoopbackClock(unsigned rate) : rate_(rate) {}

    struct Stamp {
        Time calibrated{};
        Time raw{};
    };

    Stamp packet(std::uint64_t position, unsigned count, Time read, std::uint64_t qpc100ns,
                 bool continuous)
    {
        if (!qpc100ns || qpc100ns > std::uint64_t(std::chrono::nanoseconds::max().count()) / 100) {
            reset();
            return {};
        }
        const Time raw{std::chrono::nanoseconds(qpc100ns * 100)};
        if (!continuous) {
            reset();
            return {{}, raw};
        }
        return {estimate(position, count, read), raw};
    }
};
}
