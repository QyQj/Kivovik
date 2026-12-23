export module kivovik.game_mouse_motion;

import std;
import kivovik.input;

namespace kivovik {
export inline constexpr auto relativeMoveCoalesceInterval = std::chrono::milliseconds(2);

export class GameMouseMotion {
public:
    using Clock = std::chrono::steady_clock;

    int speedPercent() const { return percent; }

    void setSpeedPercent(int value)
    {
        const auto next = std::clamp(value, 10, 300);
        if (next == percent) return;
        percent = next;
        reset();
    }

    void reset()
    {
        remainderXHundredths = remainderYHundredths = 0;
        pendingX = pendingY = 0;
        lastEmitted.reset();
    }

    std::pair<std::int32_t, std::int32_t> scale(std::int32_t deltaXCounts, std::int32_t deltaYCounts)
    {
        return {scaleAxis(deltaXCounts, remainderXHundredths), scaleAxis(deltaYCounts, remainderYHundredths)};
    }

    bool hasPending() const { return pendingX != 0 || pendingY != 0; }

    std::chrono::milliseconds delayUntilDue(Clock::time_point now) const
    {
        if (!hasPending()) return std::chrono::milliseconds(0);
        if (!lastEmitted || now - *lastEmitted >= relativeMoveCoalesceInterval) return std::chrono::milliseconds(0);
        const auto remaining = relativeMoveCoalesceInterval - (now - *lastEmitted);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            remaining + std::chrono::microseconds(999));
        return std::max(std::chrono::milliseconds(1), ms);
    }

    std::optional<std::pair<std::int32_t, std::int32_t>> push(
        std::int32_t deltaXCounts, std::int32_t deltaYCounts, Clock::time_point now, bool rightDown = false)
    {
        const auto [scaledX, scaledY] = scale(deltaXCounts, deltaYCounts);
        pendingX += scaledX;
        pendingY += scaledY;
        if (!hasPending()) return std::nullopt;
        const bool overflowsSingleReport = std::abs(pendingX) >= maxRelativeMoveCounts
            || std::abs(pendingY) >= maxRelativeMoveCounts;
        // Backlogged raw reports can arrive in one GUI turn. Preserve each step of a right drag.
        if (rightDown || !lastEmitted || now - *lastEmitted >= relativeMoveCoalesceInterval || overflowsSingleReport)
            return flush(now);
        return std::nullopt;
    }

    std::optional<std::pair<std::int32_t, std::int32_t>> flush(Clock::time_point now)
    {
        if (!hasPending()) return std::nullopt;
        const auto emitX = std::clamp<std::int64_t>(pendingX, -maxRelativeMoveCounts, maxRelativeMoveCounts);
        const auto emitY = std::clamp<std::int64_t>(pendingY, -maxRelativeMoveCounts, maxRelativeMoveCounts);
        pendingX -= emitX;
        pendingY -= emitY;
        lastEmitted = now;
        return std::pair{static_cast<std::int32_t>(emitX), static_cast<std::int32_t>(emitY)};
    }

private:
    int percent = 100;
    std::int64_t remainderXHundredths = 0;
    std::int64_t remainderYHundredths = 0;
    std::int64_t pendingX = 0;
    std::int64_t pendingY = 0;
    std::optional<Clock::time_point> lastEmitted;

    std::int32_t scaleAxis(std::int32_t deltaCounts, std::int64_t& remainderHundredths)
    {
        const auto scaledHundredths = std::int64_t{deltaCounts} * percent + remainderHundredths;
        const auto wholeCounts = scaledHundredths / 100;
        const auto boundedCounts = std::clamp(wholeCounts,
            -std::int64_t{maxRelativeMoveCounts}, std::int64_t{maxRelativeMoveCounts});
        // Carry sub-count motion forward so low speeds preserve small raw reports.
        remainderHundredths = wholeCounts == boundedCounts ? scaledHundredths % 100 : 0;
        return static_cast<std::int32_t>(boundedCounts);
    }
};
}
