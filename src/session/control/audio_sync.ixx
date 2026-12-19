export module kivovik.session:audio_sync;

import std;

export namespace kivovik {
// Each audio epoch owns its own swap history. The render thread only writes
// completed swaps. Matching and all control decisions run on the session thread.
class AudioSync {
    using Time = std::chrono::steady_clock::time_point;
    struct Swap { std::uint32_t frame{}; Time at{}; };
    std::mutex mutex_;
    std::array<Swap, 128> swaps_{};
    unsigned cursor_{};
    std::uint32_t frame_{};
    std::int64_t sample_{};
    Time received_{}, lastMatch_{};
    std::optional<int> offset_;
    int targetMs_ = 30;

public:
    void swapped(std::uint32_t frame, Time at)
    {
        std::lock_guard lock(mutex_);
        swaps_[cursor_++ % swaps_.size()] = {frame, at};
    }

    void mark(std::uint32_t frame, std::int64_t sample, Time now)
    {
        frame_ = frame;
        sample_ = sample;
        received_ = now;
    }

    // A positive offset means that the corresponding sound is heard later.
    std::optional<int> measure(Time now, std::int64_t playing, Time output)
    {
        using namespace std::chrono_literals;
        if (now - lastMatch_ > 2s) {
            offset_.reset();
            targetMs_ = 30;
        }
        if (!frame_ || now - received_ > 500ms || output == Time{} || output < now - 100ms
            || output > now + 100ms || sample_ < playing - 12'000 || sample_ > playing + 12'000)
            return offset_;
        Time shown{};
        {
            std::lock_guard lock(mutex_);
            for (const auto& swap : swaps_)
                if (swap.frame == frame_ && swap.at > shown) shown = swap.at;
        }
        if (shown == Time{} || shown < now - 500ms) return offset_;
        frame_ = 0;
        const auto heard = output + std::chrono::microseconds((sample_ - playing) * 1000 / 48);
        const int delta = int(std::chrono::round<std::chrono::milliseconds>(heard - shown).count());
        if (std::abs(delta) > 250) return offset_;
        // Only consecutive, consistent measurements may move the delay target.
        if (offset_ && std::abs(delta - *offset_) <= 8 && now - lastMatch_ <= 1500ms) {
            if (delta > 10) targetMs_ = std::max(25, targetMs_ - 1);
            if (delta < -10) targetMs_ = std::min(40, targetMs_ + 1);
        }
        lastMatch_ = now;
        offset_ = delta;
        return offset_;
    }

    int targetMs() const { return targetMs_; }
};
}
