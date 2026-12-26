module;
#include <windows.h>
#include <QScopeGuard>

module kivovik.input;

import std;

namespace kivovik {
namespace {
bool submitWindows(InputEvent event, const std::set<std::int32_t>& buttons, MouseInjection& injection)
{
    INPUT input{};
    input.type = INPUT_MOUSE;
    const auto move = [&] {
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        const auto sent = SendInput(1, &input, sizeof(input));
        const auto error = GetLastError();
        injection = {start, (Clock::now() - start) / std::chrono::microseconds(1),
                     event.x, event.y, event.kind, 1, sent};
        if (sent != 1) SetLastError(error);
        return sent == 1;
    };
    switch (event.kind) {
    case InputKind::absoluteMove:
        input.mi.dx = event.x;
        input.mi.dy = event.y;
        input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
        if (buttons.contains(std::to_underlying(MouseButton::right)))
            input.mi.dwFlags |= MOUSEEVENTF_MOVE_NOCOALESCE;
        break;
    case InputKind::cursorDelta: {
        // A game can recenter its cursor between reports. Never integrate from our last target.
        POINT origin{};
        if (!GetPhysicalCursorPos(&origin)) return false;
        const auto x = cursorTurnCoordinate(origin.x, event.x, GetSystemMetrics(SM_CXSCREEN));
        const auto y = cursorTurnCoordinate(origin.y, event.y, GetSystemMetrics(SM_CYSCREEN));
        if (!x || !y) return false;
        input.mi.dx = *x;
        input.mi.dy = *y;
        input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
        return move();
    }
    case InputKind::rawTurn:
    case InputKind::relativeMove:
        input.mi.dx = event.x;
        input.mi.dy = event.y;
        input.mi.dwFlags = MOUSEEVENTF_MOVE;
        if (event.kind == InputKind::relativeMove) input.mi.dwFlags |= MOUSEEVENTF_MOVE_NOCOALESCE;
        return move();
    case InputKind::keyDown:
    case InputKind::keyUp:
        input.type = INPUT_KEYBOARD;
        input.ki.wScan = static_cast<WORD>(event.x & 0xff);
        input.ki.dwFlags = KEYEVENTF_SCANCODE;
        if ((event.x & 0x100) != 0) input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        if (event.kind == InputKind::keyUp) input.ki.dwFlags |= KEYEVENTF_KEYUP;
        break;
    case InputKind::buttonDown:
    case InputKind::buttonUp: {
        constexpr std::array<DWORD, 5> down{MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN,
            MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XDOWN};
        constexpr std::array<DWORD, 5> up{MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP,
            MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_XUP, MOUSEEVENTF_XUP};
        const auto index = static_cast<std::size_t>(event.x - 1);
        input.mi.dwFlags = event.kind == InputKind::buttonDown ? down[index] : up[index];
        if (index >= 3) input.mi.mouseData = index == 3 ? XBUTTON1 : XBUTTON2;
        break;
    }
    case InputKind::wheel:
        input.mi.dwFlags = event.y == 0 ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_HWHEEL;
        input.mi.mouseData = static_cast<DWORD>(event.x);
        break;
    default:
        return false;
    }
    return SendInput(1, &input, sizeof(input)) == 1;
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

std::int32_t normalizePixel(int position, int extent)
{
    if (extent <= 1) return 0;
    return static_cast<std::int32_t>(static_cast<std::int64_t>(std::clamp(position, 0, extent - 1))
                                     * 65535 / (extent - 1));
}
}

Playback::Playback(Submit callback) : submit(std::move(callback))
{
    if (!submit) submit = [this](InputEvent event) {
        if (signIn) {
            if (const auto result = signIn(event, injection)) return *result;
        }
        return submitWindows(event, buttons, injection);
    };
}

Playback::~Playback() { releaseAll(); }

bool Playback::apply(InputEvent event, std::optional<GameTurnMode> turnMode)
{
    injection = {};
    switch (event.kind) {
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
        if (down) pressed.insert(event.x);
        else pressed.erase(event.x);
        return true;
    }
    case InputKind::absoluteMove:
        return event.x >= 0 && event.x <= 65535 && event.y >= 0 && event.y <= 65535 && submit(event);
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
    std::erase_if(keys, [this](auto key) { return submit({InputKind::keyUp, key}); });
    std::erase_if(buttons, [this](auto button) { return submit({InputKind::buttonUp, button}); });
    return keys.empty() && buttons.empty();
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

std::optional<CursorAppearance> cursorChange(std::uintptr_t& lastHandle, bool useSystemArrow)
{
    CURSORINFO pointer{sizeof(CURSORINFO)};
    if (!GetCursorInfo(&pointer)) return {};
    const auto monitor = MonitorFromPoint(pointer.ptScreenPos, MONITOR_DEFAULTTONULL);
    const auto primary = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    const auto shape = (pointer.flags & CURSOR_SHOWING) && monitor == primary ? pointer.hCursor : nullptr;
    const auto handle = reinterpret_cast<std::uintptr_t>(shape);
    if (handle == std::exchange(lastHandle, handle)) return {};
    if (!shape) return CursorAppearance{};
    if (useSystemArrow && shape == LoadCursorW(nullptr, IDC_ARROW))
        return CursorAppearance{.systemArrow = true};

    const auto copy = CopyIcon(shape);
    if (!copy) return CursorAppearance{};
    const auto freeIcon = qScopeGuard([&] { DestroyIcon(copy); });
    ICONINFO icon{};
    if (!GetIconInfo(copy, &icon)) return CursorAppearance{};
    const auto bitmaps = qScopeGuard([&] {
        if (icon.hbmColor) DeleteObject(icon.hbmColor);
        DeleteObject(icon.hbmMask);
    });
    BITMAP bitmap{};
    if (!GetObjectW(icon.hbmColor ? icon.hbmColor : icon.hbmMask, sizeof(bitmap), &bitmap))
        return CursorAppearance{};
    CursorAppearance result{bitmap.bmWidth, icon.hbmColor ? bitmap.bmHeight : bitmap.bmHeight / 2,
                            static_cast<int>(icon.xHotspot), static_cast<int>(icon.yHotspot)};
    if (!validCursorGeometry(result.width, result.height, result.hotX, result.hotY)) return CursorAppearance{};

    const auto dc = CreateCompatibleDC(nullptr);
    if (!dc) return CursorAppearance{};
    const auto freeDc = qScopeGuard([&] { DeleteDC(dc); });
    BITMAPINFO dib{};
    dib.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    dib.bmiHeader.biWidth = result.width;
    dib.bmiHeader.biHeight = -result.height;
    dib.bmiHeader.biPlanes = 1;
    dib.bmiHeader.biBitCount = 32;
    void* pixels = nullptr;
    const auto surface = CreateDIBSection(dc, &dib, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!surface) return CursorAppearance{};
    const auto freeSurface = qScopeGuard([&] { DeleteObject(surface); });
    const auto previous = SelectObject(dc, surface);
    if (!previous) return CursorAppearance{};
    const auto deselect = qScopeGuard([&] { SelectObject(dc, previous); });

    const std::span rendered(static_cast<std::uint32_t*>(pixels), result.width * result.height);
    const auto draw = [&](std::uint32_t background) {
        std::ranges::fill(rendered, background);
        const bool drawn = DrawIconEx(dc, 0, 0, copy, result.width, result.height, 0, nullptr, DI_NORMAL);
        GdiFlush();
        return drawn;
    };
    if (!draw(0)) return CursorAppearance{};
    result.premultipliedArgb.assign(rendered.begin(), rendered.end());
    if (!draw(0xffffff)) return CursorAppearance{};

    // The change between black and white gives alpha for both color and monochrome cursors.
    // shortcut: inverse-mask pixels render solid until the transport supports an inverse mask.
    for (std::size_t i = 0; i < rendered.size(); ++i) {
        const auto black = result.premultipliedArgb[i];
        const auto white = rendered[i];
        const auto difference = [black, white](int shift) {
            return static_cast<int>((white >> shift) & 255) - static_cast<int>((black >> shift) & 255);
        };
        const auto alpha = 255 - std::max({0, difference(0), difference(8), difference(16)});
        result.premultipliedArgb[i] = (static_cast<std::uint32_t>(alpha) << 24) | (black & 0xffffff);
    }
    return result;
}

std::optional<PointerState> observePointer()
{
    CURSORINFO cursor{sizeof(CURSORINFO)};
    if (!GetCursorInfo(&cursor)) return {};
    return PointerState{
        (cursor.flags & CURSOR_SHOWING) != 0,
        normalizePixel(cursor.ptScreenPos.x, GetSystemMetrics(SM_CXSCREEN)),
        normalizePixel(cursor.ptScreenPos.y, GetSystemMetrics(SM_CYSCREEN))};
}
}
