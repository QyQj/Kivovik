module;
#include <windows.h>
#include <QScopeGuard>

module kivovik.remote_input:raw_mouse;

import std;
import kivovik.session;
import kivovik.game_mouse_motion;
import kivovik.game_mouse_turn;

namespace kivovik {
class RawMouseCapture {
    using Clock = GameMouseMotion::Clock;
    SessionService& session;
    std::mutex mutex;
    GameMouseMotion motion;
    GameMouseTurn turn;
    GameTurnMode mode = defaultGameTurnMode;
    HWND target{};
    bool clipped{};
    std::atomic_bool registered{};
    std::jthread thread;
    HANDLE quit{};

    bool active() const { return clipped && GetForegroundWindow() == target; }
    bool curve() const { return mode == GameTurnMode::controllerCurve && turn.pressed(); }

    void flush()
    {
        const auto now = Clock::now();
        while (const auto delta = motion.flush(now))
            session.sendInput({InputKind::relativeMove, delta->first, delta->second});
    }

    void sampleCurve(RawMouseSample raw = {})
    {
        POINT point{};
        std::pair<int, int> delta{};
        const bool valid = GetPhysicalCursorPos(&point);
        if (valid) {
            if (const auto pixels = turn.curveDelta({point.x, point.y}))
                delta = motion.scale(pixels->first, pixels->second);
        } else {
            turn.resetCurve();
        }
        if (delta.first || delta.second || raw.captured != Clock::time_point{})
            session.sendInput({InputKind::relativeMove, delta.first, delta.second}, raw);
        if (!valid) return;
        RECT clip{};
        if (!GetClipCursor(&clip)) return;
        const auto marginX = (clip.right - clip.left) / 4;
        const auto marginY = (clip.bottom - clip.top) / 4;
        if (point.x < clip.left + marginX || point.x >= clip.right - marginX
            || point.y < clip.top + marginY || point.y >= clip.bottom - marginY) {
            const auto x = std::midpoint(clip.left, clip.right - 1);
            const auto y = std::midpoint(clip.top, clip.bottom - 1);
            if (SetPhysicalCursorPos(x, y)) turn.resetCurve(GameMouseTurn::Position{x, y});
        }
    }

    void readMouse(const MSG& message)
    {
        RAWINPUT input{};
        UINT size = sizeof(input);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(message.lParam), RID_INPUT, &input, &size,
                            sizeof(RAWINPUTHEADER)) != sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE)
            || input.header.dwType != RIM_TYPEMOUSE || (input.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) return;
        const auto& mouse = input.data.mouse;
        if (!mouse.lLastX && !mouse.lLastY) return;
        const RawMouseSample raw{Clock::now(), mouse.lLastX, mouse.lLastY, message.time};
        std::lock_guard lock(mutex);
        if (!active() || turn.ignoreRelativeMove(raw.captured)) return;
        if (message.time) {
            const auto age = static_cast<int>(GetTickCount() - message.time);
            auto& peak = session.controllerProgress().mouseMessageAgeMs;
            if (age > peak.load(std::memory_order_relaxed)) peak.store(age, std::memory_order_relaxed);
        }
        if (curve()) {
            sampleCurve(raw);
            return;
        }
        const auto delta = motion.push(raw.dx, raw.dy, raw.captured, turn.pressed()).value_or(std::pair{0, 0});
        session.sendInput({InputKind::relativeMove, delta.first, delta.second}, raw);
    }

    void run(std::promise<bool> ready)
    {
        SetThreadDescription(GetCurrentThread(), L"GameMouseCapture");
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        const auto window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
        if (!window) return ready.set_value(false);
        const auto destroy = qScopeGuard([&] { DestroyWindow(window); });
        RAWINPUTDEVICE device{0x01, 0x02, 0, window};
        if (!RegisterRawInputDevices(&device, 1, sizeof(device))) return ready.set_value(false);
        registered = true;
        ready.set_value(true);
        for (;;) {
            DWORD wait = INFINITE;
            {
                std::lock_guard lock(mutex);
                if (motion.hasPending()) wait = static_cast<DWORD>(motion.delayUntilDue(Clock::now()).count());
            }
            const auto result = MsgWaitForMultipleObjectsEx(1, &quit, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (result == WAIT_OBJECT_0 || result == WAIT_FAILED) break;
            if (result == WAIT_TIMEOUT) {
                std::lock_guard lock(mutex);
                if (active()) flush();
                else motion.reset();
                continue;
            }
            MSG message{};
            if (!PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) continue;
            if (message.message == WM_QUIT) break;
            if (message.message == WM_INPUT && message.hwnd == window) readMouse(message);
            DispatchMessageW(&message);
        }
        registered = false;
        device = {0x01, 0x02, RIDEV_REMOVE, nullptr};
        RegisterRawInputDevices(&device, 1, sizeof(device));
    }

public:
    explicit RawMouseCapture(SessionService& owner) : session(owner) {}
    ~RawMouseCapture() { stop(); }
    bool available() const { return registered; }
    int speedPercent() const { return motion.speedPercent(); }
    void setSpeedPercent(int percent)
    {
        std::lock_guard lock(mutex);
        motion.setSpeedPercent(percent);
    }

    void start(HWND foreground, GameTurnMode selected, const GameMouseTurn& initial, bool hasClip)
    {
        if (thread.joinable()) return;
        quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!quit) return;
        target = foreground;
        mode = selected;
        turn = initial;
        clipped = hasClip;
        if (curve() && active()) sampleCurve();
        std::promise<bool> ready;
        auto started = ready.get_future();
        try {
            thread = std::jthread([this, ready = std::move(ready)]() mutable { run(std::move(ready)); });
        } catch (const std::system_error&) {
            stop();
            return;
        }
        if (!started.get()) stop();
    }

    void stop()
    {
        if (!quit) return;
        SetEvent(quit);
        if (thread.joinable()) thread.join();
        CloseHandle(std::exchange(quit, nullptr));
        motion.reset();
        turn.reset();
        clipped = false;
    }

    void clipChanged(bool enabled, const GameMouseTurn& current)
    {
        std::lock_guard lock(mutex);
        clipped = enabled;
        if (!enabled) turn = current;
        turn.resetCurve();
        if (!enabled) motion.reset();
        else if (registered && curve() && active()) sampleCurve();
    }

    void edge(InputEvent event)
    {
        std::lock_guard lock(mutex);
        const bool right = event.kind != InputKind::wheel && event.x == std::to_underlying(MouseButton::right);
        if (right && event.kind == InputKind::buttonUp && curve() && active()) sampleCurve();
        flush();
        session.sendInput(event);
        if (!right) return;
        if (mode == GameTurnMode::controllerCurve) motion.reset();
        if (event.kind == InputKind::buttonDown) {
            turn.press(MouseMode::game, {});
            if (curve() && active()) sampleCurve();
        } else turn.release(Clock::now());
    }
};
}
