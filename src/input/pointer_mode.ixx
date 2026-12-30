export module kivovik.pointer_mode;
import std;
import kivovik.input;

namespace kivovik {
// Called only on the session thread. Input timestamps are copied after
// playback succeeds, so a queued or rejected button never starts a turn.
export class PointerModeDetector {
    using Time = std::chrono::steady_clock::time_point;
    using Ms = std::chrono::milliseconds;
    static constexpr Ms maxGap{100};

public:
    void reset(Time since)
    {
        *this = {};
        since_ = since;
    }

    static constexpr MouseMode initial(MouseMode requested, bool signIn)
    {
        return signIn || requested == MouseMode::automatic ? MouseMode::desktop : requested;
    }

    bool pollAfterPress(const PointerActivity& activity, Time previousPoll, Time now, bool worker) const
    {
        const auto press = activity.rightChanged;
        if (!activity.rightDown || press < since_ || press > now) return false;
        // Advance only the first direct observation. A worker publishes at its
        // own cadence, so check for fresh sequence numbers during the turn.
        return worker ? now - press < Ms(64) : press > previousPoll;
    }

    MouseMode sample(MouseMode current, const std::optional<PointerState>& pointer,
                     const PointerActivity& activity, Time now)
    {
        if (last_ != Time{} && now - last_ > maxGap) clearContinuity();
        if (!pointer || !pointer->sequence || pointer->sampled < since_ || pointer->sampled > now
            || now - pointer->sampled > maxGap || pointer->sequence <= sequence_ || pointer->sampled <= last_)
            return current;
        const auto& p = *pointer;
        const auto at = p.sampled;
        sequence_ = p.sequence;
        last_ = at;
        if (p.suppressed || !p.inside() || !p.layout.valid() || (p.visible && !p.handle)) {
            clearContinuity();
            return p.suppressed ? MouseMode::desktop : current;
        }

        // A sample taken before the press can establish prior visibility,
        // but cannot count as one of the two observations after it.
        if (activity.rightChanged > at) {
            clearContinuity();
            wasVisible_ = p.visible;
            return current;
        }
        if (rightChanged_ != activity.rightChanged) {
            clearEntry();
            rightChanged_ = activity.rightChanged;
        }
        if (p.visible) {
            clearEntry();
            wasVisible_ = true;
            if (current == MouseMode::game && ++visible_ >= 4) {
                visible_ = 0;
                return MouseMode::desktop;
            }
            return current;
        }
        visible_ = 0;
        const bool transition = std::exchange(wasVisible_, false);
        if (current == MouseMode::game) return current;

        const bool down = activity.rightDown && activity.rightChanged >= since_;
        if (p.mouse != MouseEvidence::local) hiddenOnPress_ = false;
        else if (down && transition) hiddenOnPress_ = true;
        if (down && (hiddenOnPress_ || p.locked())) {
            if (++fast_ >= 2) return enter();
        } else fast_ = 0;

        if (p.shell) {
            clearOrdinary();
            return current;
        }
        if (p.locked()) {
            if (lockSince_ == Time{}) lockSince_ = at;
            if (at - lockSince_ >= Ms(200)) return enter();
        } else lockSince_ = {};

        const auto& s = p.layout.shared;
        constexpr int margin = 24;
        const bool edge = p.position.x - s.left < margin || s.right - p.position.x <= margin
            || p.position.y - s.top < margin || s.bottom - p.position.y <= margin;
        if (edge || (activity.lastKey != Time{} && at - activity.lastKey < Ms(1200))) {
            anchor_.reset();
            return current;
        }
        // Some games hide at the click and only then warp to their capture point.
        if (!anchor_ || std::hypot(double(p.position.x) - anchor_->x, double(p.position.y) - anchor_->y) > margin) {
            anchor_ = p.position;
            firstDistance_ = lastDistance_ = activity.distance;
            moves_ = 0;
            return current;
        }
        if (activity.distance != lastDistance_ && activity.lastMove <= at) {
            if (!moves_ || activity.lastMove - lastMove_ > maxGap) {
                firstMove_ = activity.lastMove;
                firstDistance_ = lastDistance_;
                moves_ = 0;
            }
            lastMove_ = activity.lastMove;
            lastDistance_ = activity.distance;
            ++moves_;
        }
        if (moves_ >= 3 && lastMove_ - firstMove_ >= Ms(250) && at - lastMove_ <= maxGap
            && lastDistance_ >= firstDistance_ + 64) return enter();
        return current;
    }

private:
    void clearOrdinary()
    {
        lockSince_ = {};
        anchor_.reset();
    }
    void clearEntry()
    {
        fast_ = 0;
        hiddenOnPress_ = false;
        clearOrdinary();
    }
    void clearContinuity()
    {
        wasVisible_ = false;
        visible_ = 0;
        clearEntry();
    }
    MouseMode enter()
    {
        clearContinuity();
        return MouseMode::game;
    }

    Time since_{}, last_{}, rightChanged_{}, lockSince_{}, firstMove_{}, lastMove_{};
    std::uint64_t sequence_ = 0, firstDistance_ = 0, lastDistance_ = 0;
    std::optional<PixelPoint> anchor_;
    unsigned visible_ = 0, fast_ = 0, moves_ = 0;
    bool wasVisible_ = false, hiddenOnPress_ = false;
};
}
