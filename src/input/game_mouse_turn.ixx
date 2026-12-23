export module kivovik.game_mouse_turn;

import std;
import kivovik.input;

namespace kivovik {
export class GameMouseTurn {
public:
    using Clock = std::chrono::steady_clock;

    void press(MouseMode mode, InputEvent position)
    {
        if (mode == MouseMode::desktop) origin = position;
        released.reset();
    }

    void release(Clock::time_point now)
    {
        if (turning) released = now;
        else origin.reset();
    }

    std::optional<InputEvent> update(MouseMode mode)
    {
        if (mode == MouseMode::game && origin) turning = true;
        if (mode != MouseMode::desktop || !released) return {};
        const auto position = origin;
        reset();
        return position;
    }

    const InputEvent* anchor() const { return turning ? &*origin : nullptr; }

    bool ignoreRelativeMove(Clock::time_point now) const
    {
        // Allow four 16 ms visibility samples plus delivery time. A game that keeps
        // the cursor hidden after release must still accept free mouse movement.
        return released && now - *released < std::chrono::milliseconds(100);
    }

    void reset() { *this = {}; }

private:
    std::optional<InputEvent> origin;
    bool turning = false;
    std::optional<Clock::time_point> released;
};
}
