module;
#include <windows.h>

module kivovik.input;

import std;
import kivovik.virtual_hid;
import :hid_keyboard;

namespace kivovik {
int lockKeyState()
{
    return (GetKeyState(VK_CAPITAL) & 1) | ((GetKeyState(VK_NUMLOCK) & 1) << 1);
}

namespace {
constexpr KEYBDINPUT windowsKey(int scan, bool release)
{
    KEYBDINPUT key{};
    key.wScan = static_cast<WORD>(scan & 0xff);
    // Windows can ignore Num Lock when E0 45 is sent as a scan code alone.
    if (scan == 0x3a) key.wVk = VK_CAPITAL;
    else if (scan == 0x145) key.wVk = VK_NUMLOCK;
    else key.dwFlags = KEYEVENTF_SCANCODE;
    if (scan & 0x100) key.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    if (release) key.dwFlags |= KEYEVENTF_KEYUP;
    return key;
}

static_assert(windowsKey(0x3a, false).wVk == VK_CAPITAL && windowsKey(0x3a, false).dwFlags == 0);
static_assert(windowsKey(0x145, true).wVk == VK_NUMLOCK && windowsKey(0x145, true).wScan == 0x45
              && windowsKey(0x145, true).dwFlags == (KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP));
static_assert(windowsKey(0x45, false).wVk == 0 && windowsKey(0x45, false).dwFlags == KEYEVENTF_SCANCODE);

bool submitWindows(InputEvent event, const std::set<std::int32_t>& buttons, MouseInjection& injection,
                   const std::optional<DesktopGeometry>& bound, VirtualHid& device)
{
    const bool release = event.kind == InputKind::buttonUp || event.kind == InputKind::keyUp;
    const auto layout = release ? std::nullopt : desktopGeometry();
    if (!release && (!layout || (bound && *bound != *layout))) {
        injection.skipped = true;
        return true;
    }
    injection.backend = device.selected() ? InputBackend::umdf : InputBackend::windows;
    INPUT input{};
    input.type = INPUT_MOUSE;
    const auto move = [&](bool hid) {
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        std::uint32_t count = 1, sent = 0;
        if (!hid) sent = SendInput(1, &input, sizeof(input));
        else if (input.mi.dwFlags & MOUSEEVENTF_ABSOLUTE) {
            // A controller-curve turn uses absolute coordinates but stays in game mode.
            const auto desktop = event.kind == InputKind::absoluteMove ? std::optional(event.modeGeneration) : std::nullopt;
            sent = device.point(input.mi.dx, input.mi.dy, desktop);
        }
        else device.move(event.x, event.y, count, sent);
        const auto error = GetLastError();
        injection = {start, (Clock::now() - start) / std::chrono::microseconds(1),
                     event.x, event.y, event.kind, count, sent, false, hid ? InputBackend::umdf : InputBackend::windows};
        if (sent != count) SetLastError(error);
        return sent == count;
    };
    switch (event.kind) {
    case InputKind::absoluteMove:
    case InputKind::cursorDelta: {
        std::optional<PixelPoint> point;
        if (event.kind == InputKind::absoluteMove) {
            point = layout->point(event.x, event.y);
        } else {
            // Games may recenter between reports, so always use the current physical origin.
            POINT origin{};
            if (!GetPhysicalCursorPos(&origin)) return false;
            point = layout->turn({origin.x, origin.y}, event.x, event.y);
        }
        if (!point) return false;
        // Absolute HID targets the primary monitor. Keep virtual-desktop coordinates
        // on SendInput when a second screen or a very wide layout needs them.
        const bool hid = device.selected() && layout->desktop == layout->shared
            && layout->desktop.width() <= 32768 && layout->desktop.height() <= 32768;
        const auto target = layout->injection(*point, hid ? 32768 : 65536);
        if (!target) return false;
        input.mi.dx = target->x;
        input.mi.dy = target->y;
        input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
        if (buttons.contains(std::to_underlying(MouseButton::right)))
            input.mi.dwFlags |= MOUSEEVENTF_MOVE_NOCOALESCE;
        if (!move(hid)) return false;
        if (event.kind == InputKind::absoluteMove) {
            injection.dx = point->x;
            injection.dy = point->y;
        }
        return true;
    }
    case InputKind::rawTurn:
    case InputKind::relativeMove:
        input.mi.dx = event.x;
        input.mi.dy = event.y;
        input.mi.dwFlags = MOUSEEVENTF_MOVE;
        if (event.kind == InputKind::relativeMove) input.mi.dwFlags |= MOUSEEVENTF_MOVE_NOCOALESCE;
        return move(device.selected());
    case InputKind::keyDown:
    case InputKind::keyUp:
        if (const auto usage = keyboardUsage(event.x); usage && device.selected())
            return device.key(usage, !release);
        input.type = INPUT_KEYBOARD;
        input.ki = windowsKey(event.x, release);
        break;
    case InputKind::buttonDown:
    case InputKind::buttonUp: {
        constexpr std::array<DWORD, 5> down{MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN,
            MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XDOWN};
        constexpr std::array<DWORD, 5> up{MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP,
            MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_XUP, MOUSEEVENTF_XUP};
        const auto index = static_cast<std::size_t>(event.x - 1);
        if (device.selected()) return device.button(int(index), !release, event.modeGeneration);
        input.mi.dwFlags = event.kind == InputKind::buttonDown ? down[index] : up[index];
        if (index >= 3) input.mi.mouseData = index == 3 ? XBUTTON1 : XBUTTON2;
        break;
    }
    case InputKind::wheel:
        if (device.selected()) return device.wheel(event.x, event.y != 0, event.modeGeneration);
        input.mi.dwFlags = event.y == 0 ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_HWHEEL;
        input.mi.mouseData = static_cast<DWORD>(event.x);
        break;
    default:
        return false;
    }
    injection.backend = InputBackend::windows;
    if (SendInput(1, &input, sizeof(input)) != 1) return false;
    injection.started = std::chrono::steady_clock::now();
    return true;
}

std::optional<DWORD> integrityLevel(HANDLE process)
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return {};
    const std::unique_ptr<void, decltype(&CloseHandle)> tokenOwner(token, CloseHandle);
    DWORD size = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &size);
    if (!size) return {};
    std::vector<std::byte> data(size);
    if (!GetTokenInformation(token, TokenIntegrityLevel, data.data(), size, &size)) return {};

    const auto sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(data.data())->Label.Sid;
    return *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1);
}
}

Playback::Playback(Submit callback) : localSubmit(std::move(callback))
{
    if (!localSubmit) device.emplace();
}

bool Playback::submit(InputEvent event)
{
    if (signIn) {
        if (const auto result = signIn(event, injection)) return *result;
    }
    if (localSubmit) return localSubmit(event);
    if (event.kind == InputKind::lockKeys) return changeLockKeys(event.x);
    return submitWindows(event, buttons, injection, boundLayout, *device);
}

bool Playback::changeLockKeys(int target)
{
    if (!boundLayout || !boundLayout->valid()) return false;
    const bool led = device->hasLockState();
    const auto read = [&]() -> std::optional<int> {
        if (!device->onUnlockedDesktop()) return {};
        if (led || device->hasLockState()) return device->readLocks();
        return lockKeyState();
    };
    const auto current = read();
    if (!current) return false;
    // A late acknowledgement blocks only the key still awaiting its own toggle.
    pendingLocks &= expectedLocks ^ *current;
    const int changed = (target ^ *current) & ~pendingLocks;
    if (!changed) {
        injection.skipped = pendingLocks != 0;
        return true;
    }
    const auto tap = [&](int scan) {
        if (!device->onUnlockedDesktop()) return false;
        if (!submitWindows({InputKind::keyDown, scan}, buttons, injection, boundLayout, *device)
            || injection.skipped) return false;
        if (submitWindows({InputKind::keyUp, scan}, buttons, injection, boundLayout, *device)) return true;
        keys.insert(scan); // Keep a failed release for releaseAll().
        return false;
    };
    if ((changed & 1) && !tap(0x3a)) return false;
    if ((changed & 2) && !tap(0x145)) return false;

    expectedLocks = (expectedLocks & pendingLocks) | (target & changed);
    pendingLocks |= changed;
    const auto deadline = GetTickCount64() + 100;
    for (;;) {
        const auto locks = read();
        if (!locks) return false;
        pendingLocks &= expectedLocks ^ *locks;
        if (!(pendingLocks & changed) || GetTickCount64() >= deadline) {
            injection.skipped = pendingLocks || *locks != target;
            return true;
        }
        Sleep(1);
    }
}

Playback::~Playback() { releaseAll(); }

void Playback::bindDesktop(std::optional<DesktopGeometry> layout)
{
    boundLayout = layout;
    if (device && layout && layout->valid() && keys.empty() && buttons.empty()) device->open();
}

bool Playback::apply(InputEvent event, std::optional<GameTurnMode> turnMode)
{
    injection = {};
    switch (event.kind) {
    case InputKind::lockKeys:
        return validLockKeys(event) && submit(event);
    case InputKind::keyDown:
    case InputKind::keyUp:
    case InputKind::buttonDown:
    case InputKind::buttonUp: {
        const bool key = event.kind == InputKind::keyDown || event.kind == InputKind::keyUp;
        const bool down = event.kind == InputKind::keyDown || event.kind == InputKind::buttonDown;
        if (key ? (event.x < 1 || event.x > 0x1ff || (event.x & 0xff) == 0)
                : (event.x < 1 || event.x > std::to_underlying(MouseButton::forward)))
            return false;
        auto& pressed = key ? keys : buttons;
        if (!down && !pressed.contains(event.x)) return true;
        if (down && !key && pressed.contains(event.x)) return true;
        if (!submit(event)) return false;
        if (injection.skipped && down) return true;
        if (!injection.skipped) recordApplied(event);
        else if (!key && event.x == std::to_underlying(MouseButton::right)) {
            // The worker switched desktops before the release arrived.
            // Clear old evidence without recording a successful input.
            const std::lock_guard lock(activityMutex);
            applied.rightDown = false;
            applied.rightChanged = {};
        }
        if (down) pressed.insert(event.x);
        else pressed.erase(event.x);
        return true;
    }
    case InputKind::absoluteMove:
        if (event.x < 0 || event.x > 65535 || event.y < 0 || event.y > 65535 || !submit(event)) return false;
        if (!injection.skipped && injection.sent) recordApplied(event);
        return true;
    case InputKind::relativeMove:
        if (event.x < -maxRelativeMoveCounts || event.x > maxRelativeMoveCounts
            || event.y < -maxRelativeMoveCounts || event.y > maxRelativeMoveCounts) return false;
        if (buttons.contains(std::to_underlying(MouseButton::right))) {
            if (turnMode == GameTurnMode::raw) {
                event.kind = InputKind::rawTurn;
            } else if (turnMode == GameTurnMode::controllerCurve) {
                if (!event.x && !event.y) return true;
                event.kind = InputKind::cursorDelta;
            }
        }
        return submit(event);
    case InputKind::wheel:
        return event.x >= -32768 && event.x <= 32767 && (event.y == 0 || event.y == 1) && submit(event);
    default:
        return false;
    }
}

bool Playback::releaseAll()
{
    pendingLocks = 0;
    const bool hid = device && device->selected();
    // The device can release every held usage and mouse button in one transaction.
    // Unknown scans have always been submitted separately through Windows.
    std::erase_if(keys, [this, hid](auto key) { return (hid && keyboardUsage(key)) || submit({InputKind::keyUp, key}); });
    if (hid) buttons.clear();
    else std::erase_if(buttons, [this](auto button) { return submit({InputKind::buttonUp, button}); });
    const bool released = !hid || device->close();
    {
        const std::lock_guard lock(activityMutex);
        previousTarget.reset();
        applied = {};
    }
    return released && keys.empty() && buttons.empty();
}

void Playback::recordApplied(InputEvent event)
{
    const auto now = injection.started == std::chrono::steady_clock::time_point{}
        ? std::chrono::steady_clock::now() : injection.started + std::chrono::microseconds(injection.costUs);
    const std::lock_guard lock(activityMutex);
    if (event.kind == InputKind::absoluteMove) {
        PixelPoint target{injection.dx, injection.dy};
        if (previousTarget && target != *previousTarget) {
            applied.distance += static_cast<std::uint64_t>(std::lround(std::hypot(
                double(target.x) - previousTarget->x, double(target.y) - previousTarget->y)));
            applied.lastMove = now;
        }
        previousTarget = target;
    } else if (event.kind == InputKind::keyDown || event.kind == InputKind::keyUp) {
        applied.lastKey = now;
    } else if (event.x == std::to_underlying(MouseButton::right)) {
        applied.rightDown = event.kind == InputKind::buttonDown;
        applied.rightChanged = now;
    }
}

PointerActivity Playback::activity() const
{
    // Never hold this lock across SendInput or a desktop-worker round trip.
    const std::lock_guard lock(activityMutex);
    return applied;
}

bool foregroundRequiresHigherIntegrity()
{
    DWORD processId = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &processId);
    if (!processId || processId == GetCurrentProcessId()) return false;
    const std::unique_ptr<void, decltype(&CloseHandle)> foreground(
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId), CloseHandle);
    if (!foreground) return false;
    const auto local = integrityLevel(GetCurrentProcess());
    const auto active = integrityLevel(foreground.get());
    return local && active && *active > *local;
}
}
