module;
#include <windows.h>
#include <QScopeGuard>

module kivovik.desktop_geometry;
import std;

namespace kivovik {
namespace {
using Clock = std::chrono::steady_clock;
std::mutex geometryMutex;
HMONITOR selected{};
std::optional<DesktopGeometry> cached;
Clock::time_point expires;

HMONITOR currentMonitor()
{
    return selected ? selected : MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY);
}

std::optional<DesktopGeometry> readGeometry()
{
    const auto dpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!dpi) return {};
    const auto restore = qScopeGuard([&] { SetThreadDpiAwarenessContext(dpi); });
    const auto monitor = currentMonitor();
    MONITORINFO info{sizeof(info)};
    if (!monitor || !GetMonitorInfoW(monitor, &info) || (!selected && !(info.dwFlags & MONITORINFOF_PRIMARY))) return {};
    const auto& rect = info.rcMonitor;
    const auto left = GetSystemMetrics(SM_XVIRTUALSCREEN), top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const auto width = GetSystemMetrics(SM_CXVIRTUALSCREEN), height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (width <= 0 || height <= 0 || left > 0 || top > 0) return {};
    DesktopGeometry layout{{rect.left, rect.top, rect.right, rect.bottom},
        {left, top, left + width, top + height}, reinterpret_cast<std::uintptr_t>(monitor)};
    if (!layout.valid()) return {};
    return layout;
}
}

// Each hosting process shares one screen between capture, input playback and shell drag/drop.
void selectDesktopMonitor(std::uintptr_t monitor)
{
    const std::lock_guard lock(geometryMutex);
    selected = reinterpret_cast<HMONITOR>(monitor);
    expires = {};
}

std::uintptr_t desktopMonitor()
{
    const std::lock_guard lock(geometryMutex);
    return reinterpret_cast<std::uintptr_t>(currentMonitor());
}

std::optional<DesktopGeometry> desktopGeometry()
{
    const std::lock_guard lock(geometryMutex);
    const auto now = Clock::now();
    if (now >= expires) {
        cached = readGeometry();
        expires = now + std::chrono::milliseconds(16);
    }
    return cached;
}
}
