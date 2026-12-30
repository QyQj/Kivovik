module;
#include <windows.h>
#include <QScopeGuard>

module kivovik.desktop_geometry;
import std;

namespace kivovik {
namespace {
std::optional<DesktopGeometry> readGeometry()
{
    const auto dpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!dpi) return {};
    const auto restore = qScopeGuard([&] { SetThreadDpiAwarenessContext(dpi); });
    const auto monitor = MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO info{sizeof(info)};
    if (!monitor || !GetMonitorInfoW(monitor, &info) || !(info.dwFlags & MONITORINFOF_PRIMARY)) return {};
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

std::optional<DesktopGeometry> desktopGeometry()
{
    using Clock = std::chrono::steady_clock;
    static std::mutex mutex;
    static std::optional<DesktopGeometry> layout;
    static Clock::time_point expires;
    const std::lock_guard lock(mutex);
    const auto now = Clock::now();
    if (now >= expires) {
        layout = readGeometry();
        expires = now + std::chrono::milliseconds(16);
    }
    return layout;
}
}
