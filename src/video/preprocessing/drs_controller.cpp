module kivovik.video:drs_controller;
import std;
import kivovik.video;

namespace kivovik {
class DrsController {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;

    void reset(DisplayResolution source, Time now)
    {
        *this = {};
        sizes_[0] = source;
        lastSwitch_ = observedAt_ = now;
        for (const auto [numerator, denominator] : std::array<std::pair<int, int>, 3>{{{3, 4}, {5, 8}, {1, 2}}}) {
            const int width = source.width * numerator;
            const int height = source.height * numerator;
            const bool exact = width % (2 * denominator) == 0 && height % (2 * denominator) == 0;
            const DisplayResolution scaled = exact
                ? DisplayResolution{width / denominator, height / denominator}
                : DisplayResolution{width / denominator / 16 * 16, height / denominator / 16 * 16};
            if (scaled.width >= 64 && scaled.height >= 64 && scaled != sizes_[maxTier_])
                sizes_[++maxTier_] = scaled;
        }
    }

    DisplayResolution sourceSize() const { return sizes_[0]; }
    DisplayResolution currentSize() const { return sizes_[tier_]; }
    unsigned tier() const { return tier_; }
    unsigned maxTier() const { return maxTier_; }
    bool atLowestTier() const { return tier_ == maxTier_; }

    bool observeFrame(Time now, std::size_t dirtyBlocks, std::size_t totalBlocks, bool dirtyMeasured,
        bool roiBypassed, std::uint32_t encoderBps, int fps, const EncodeFrameResult& result)
    {
        const auto [width, height] = currentSize();
        const double bpp = encoderBps / (double(width) * height * fps);
        const double motion = dirtyMeasured ? double(dirtyBlocks) / totalBlocks : (roiBypassed ? 1.0 : 0.0);
        return observe(now, motion, bpp, result);
    }

    bool observeIdle(Time now) { return observe(now, 0.0, 0.0, {}); }

private:
    bool observe(Time now, double motion, double bpp, const EncodeFrameResult& result)
    {
        using namespace std::chrono_literals;
        if (now < observedAt_) return false;
        observedAt_ = now;
        if (now - lastSwitch_ >= 15s) stillDelay_ = 400ms;
        const bool severeCompression = motion >= 0.05 && bpp < 0.012 && result.qpReported && result.avgQp >= 45;
        const bool down = tier_ < maxTier_
            && ((motion > 0.35 && ((result.qpReported && result.avgQp > 36) || bpp < 0.025)) || severeCompression);
        const bool still = tier_ > 0 && motion < 0.05;
        const bool up = tier_ > 0 && !still && bpp >= 0.045 && (!result.qpReported || result.avgQp < 24);
        if (heldFor(downSince_, down, now, 1s)) {
            if (tier_ == 0 && lastStillUpscale_ && now - *lastStillUpscale_ < 3s) stillDelay_ = 1200ms;
            return switchTier(tier_ + 1, now);
        }
        if (heldFor(stillSince_, still, now, stillDelay_)) {
            lastStillUpscale_ = now;
            return switchTier(0, now);
        }
        if (heldFor(upSince_, up, now, 5s)) return switchTier(tier_ - 1, now);
        return false;
    }

    static bool heldFor(std::optional<Time>& since, bool condition, Time now, std::chrono::milliseconds duration)
    {
        if (!condition) {
            since.reset();
            return false;
        }
        if (!since) since = now;
        return now - *since >= duration;
    }

    bool switchTier(unsigned tier, Time now)
    {
        tier_ = tier;
        lastSwitch_ = now;
        downSince_.reset();
        stillSince_.reset();
        upSince_.reset();
        return true;
    }

    std::array<DisplayResolution, 4> sizes_{};
    unsigned tier_ = 0, maxTier_ = 0;
    Time lastSwitch_{}, observedAt_{};
    std::optional<Time> downSince_, stillSince_, upSince_, lastStillUpscale_;
    std::chrono::milliseconds stillDelay_{400};
};
}
