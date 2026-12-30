module;
#include <windows.h>
#include <QScopeGuard>

module kivovik.input;
import :mouse_devices;
import std;

namespace kivovik {
namespace {
bool sampleWindowsCursor(CURSORINFO& cursor, RECT* clip = nullptr)
{
    const auto dpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!dpi) return false;
    const auto restore = qScopeGuard([&] { SetThreadDpiAwarenessContext(dpi); });
    return GetCursorInfo(&cursor) && (!clip || GetClipCursor(clip));
}
}

std::optional<PointerState> observePointer(bool refreshDevices)
{
    using Clock = std::chrono::steady_clock;
    static thread_local MouseDevices devices;
    static thread_local std::uint64_t sequence = 0;
    const auto mouse = devices.evidence(refreshDevices);
    const auto layout = desktopGeometry();
    if (!layout) return {};
    const auto sampled = Clock::now();
    CURSORINFO cursor{sizeof(CURSORINFO)};
    RECT clip{};
    if (!sampleWindowsCursor(cursor, &clip)) return {};
    const auto foreground = GetForegroundWindow();
    wchar_t name[128]{};
    const auto known = foreground && GetClassNameW(foreground, name, 128);
    const bool shell = !known || foreground == GetShellWindow() || !std::wcscmp(name, L"Progman")
        || !std::wcscmp(name, L"WorkerW") || !std::wcscmp(name, L"Shell_TrayWnd") || !std::wcscmp(name, L"Shell_SecondaryTrayWnd");
    return PointerState{++sequence, sampled, *layout, {cursor.ptScreenPos.x, cursor.ptScreenPos.y},
        {clip.left, clip.top, clip.right, clip.bottom}, reinterpret_cast<std::uintptr_t>(cursor.hCursor), mouse,
        bool(cursor.flags & CURSOR_SHOWING), bool(cursor.flags & CURSOR_SUPPRESSED), shell};
}

std::optional<CursorAppearance> cursorChange(std::uintptr_t& lastHandle, bool useSystemArrow)
{
    CURSORINFO pointer{sizeof(CURSORINFO)};
    if (!sampleWindowsCursor(pointer)) return {};
    const auto layout = desktopGeometry();
    const auto shape = (pointer.flags & CURSOR_SHOWING) && !(pointer.flags & CURSOR_SUPPRESSED)
        && layout && layout->shared.contains({pointer.ptScreenPos.x, pointer.ptScreenPos.y}) ? pointer.hCursor : nullptr;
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
}
