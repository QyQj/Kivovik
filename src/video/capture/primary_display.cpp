module;
#include <windows.h>
#include <QLoggingCategory>
#include <QScopeGuard>

module kivovik.video:primary_display;

import kivovik.video;
import kivovik.virtual_device;
import :display_topology;
import std;

namespace kivovik {

namespace {
DisplayResolution resolutionOf(const DEVMODEW& mode)
{
    return {static_cast<int>(mode.dmPelsWidth), static_cast<int>(mode.dmPelsHeight)};
}
}

std::vector<ScreenInfo> display::physicalScreens()
{
    std::vector<ScreenInfo> screens;
    try {
        const auto layout = DisplayTopology::query();
        for (const auto& path : layout.paths) {
            const auto id = DisplayTopology::sourceId(path);
            if (!id.physical() || std::ranges::contains(screens, id, &ScreenInfo::id)
                || path.sourceInfo.modeInfoIdx >= layout.modes.size()) continue;
            const auto& info = layout.modes[path.sourceInfo.modeInfoIdx];
            if (info.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) continue;
            const auto& mode = info.sourceMode;
            const auto timing = layout.refreshRate(path);
            const auto milliHz = timing.Denominator ? std::llround(1000.0 * timing.Numerator / timing.Denominator) : 0;
            const bool primary = !mode.position.x && !mode.position.y;
            screens.push_back({id, {int(mode.width), int(mode.height)},
                               milliHz >= 1000 && milliHz <= 1'000'000 ? int(milliHz) : 60'000, primary});
        }
        if (VirtualDisplayDevice::configured()) {
            for (unsigned slot = 0; slot < VirtualLayout{}.size(); ++slot) {
                const auto instance = VirtualDisplayDevice::connectedInstance(slot);
                if (instance.empty()) continue;
                if (const auto path = layout.findDevice(instance))
                    std::erase_if(screens, [&](const auto& item) { return item.id == DisplayTopology::sourceId(*path); });
            }
        }
    } catch (const std::exception& error) {
        qWarning("Cannot enumerate desktop outputs: %s", error.what());
        return {};
    }
    if (std::ranges::count(screens, true, &ScreenInfo::primary) != 1) return {};
    std::ranges::stable_partition(screens, &ScreenInfo::primary);
    if (screens.size() > maxPhysicalScreens) screens.resize(maxPhysicalScreens);
    return screens;
}

void display::selectScreen(ScreenId id)
{
    if (id == ScreenId{}) return selectDesktopMonitor(0);
    const auto layout = DisplayTopology::query();
    std::optional<DISPLAYCONFIG_PATH_INFO> path;
    if (id.physical()) {
        const auto found = std::ranges::find(layout.paths, id, &DisplayTopology::sourceId);
        if (found != layout.paths.end()) path = *found;
    } else if (id.slot() >= 0) {
        const auto instance = VirtualDisplayDevice::connectedInstance(id.slot());
        if (!instance.empty()) path = layout.findDevice(instance);
    }
    if (!path || path->sourceInfo.modeInfoIdx >= layout.modes.size()
        || layout.modes[path->sourceInfo.modeInfoIdx].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)
        throw std::runtime_error("所选屏幕已断开，无法切换。");
    const auto& source = path->sourceInfo;
    const auto& mode = layout.modes[source.modeInfoIdx];
    const auto dpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!dpi)
        throw std::runtime_error("无法读取所选屏幕的物理坐标。");
    const auto restore = qScopeGuard([&] { SetThreadDpiAwarenessContext(dpi); });
    const auto origin = mode.sourceMode.position;
    const auto monitor = MonitorFromPoint({origin.x, origin.y}, MONITOR_DEFAULTTONULL);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
    name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name), source.adapterId, source.id};
    if (!monitor || !GetMonitorInfoW(monitor, &info) || DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS
        || _wcsicmp(info.szDevice, name.viewGdiDeviceName))
        throw std::runtime_error("屏幕布局已改变，无法确认所选输出。");
    selectDesktopMonitor(reinterpret_cast<std::uintptr_t>(monitor));
}

class PrimaryDisplay {
public:
    PrimaryDisplay()
    {
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &info)) name = info.szDevice;
    }

    ~PrimaryDisplay() { restore(); }

    DisplayResolution resolution() const
    {
        const auto mode = currentMode();
        return mode ? resolutionOf(*mode) : DisplayResolution{};
    }

    std::vector<DisplayResolution> resolutions() const
    {
        std::vector<DisplayResolution> values;
        for (const auto& mode : modes()) {
            const auto size = resolutionOf(mode);
            if (validVideoSize(size.width, size.height)) values.push_back(size);
        }
        std::ranges::sort(values, {}, [](DisplayResolution value) { return std::pair{value.width, value.height}; });
        const auto duplicates = std::ranges::unique(values);
        values.erase(duplicates.begin(), duplicates.end());
        return values;
    }

    void change(DisplayResolution target)
    {
        if (target == DisplayResolution{}) {
            restore();
            if (applied) throw std::runtime_error("Windows could not restore the primary display resolution");
            return;
        }
        const auto current = currentMode();
        if (!current) throw std::runtime_error("Cannot read the primary display mode");
        if (target == resolutionOf(*current)) return;

        auto available = modes();
        const auto distance = [&](const DEVMODEW& mode) {
            return std::abs(static_cast<int>(mode.dmDisplayFrequency) - static_cast<int>(current->dmDisplayFrequency));
        };
        std::ranges::stable_sort(available, {}, distance);
        for (auto& mode : available) {
            if (resolutionOf(mode) != target) continue;
            if (ChangeDisplaySettingsExW(deviceName(), &mode, nullptr, CDS_TEST, nullptr) != DISP_CHANGE_SUCCESSFUL)
                continue;
            if (ChangeDisplaySettingsExW(deviceName(), &mode, nullptr, 0, nullptr) != DISP_CHANGE_SUCCESSFUL)
                continue;
            // Preserve intervening changes made on the host itself.
            if (!applied || !sameMode(*applied, *current)) original = current;
            applied = currentMode().value_or(mode);
            return;
        }
        throw std::runtime_error("Windows could not apply the selected primary display resolution");
    }

private:
    std::wstring name;
    std::optional<DEVMODEW> original;
    std::optional<DEVMODEW> applied;

    const wchar_t* deviceName() const { return name.empty() ? nullptr : name.c_str(); }

    std::optional<DEVMODEW> currentMode() const
    {
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        if (!EnumDisplaySettingsExW(deviceName(), ENUM_CURRENT_SETTINGS, &mode, 0)) return {};
        return mode;
    }

    std::vector<DEVMODEW> modes() const
    {
        std::vector<DEVMODEW> values;
        for (DWORD index = 0; ; ++index) {
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            if (!EnumDisplaySettingsExW(deviceName(), index, &mode, 0)) break;
            if (mode.dmBitsPerPel >= 32 && !(mode.dmDisplayFlags & DM_INTERLACED))
                values.push_back(mode);
        }
        return values;
    }

    static bool sameMode(const DEVMODEW& a, const DEVMODEW& b)
    {
        return resolutionOf(a) == resolutionOf(b) && a.dmDisplayFrequency == b.dmDisplayFrequency
            && a.dmBitsPerPel == b.dmBitsPerPel && a.dmDisplayOrientation == b.dmDisplayOrientation;
    }

    bool restore()
    {
        if (!applied) return false;
        const auto current = currentMode();
        const bool restoreOriginal = current && sameMode(*current, *applied);
        if (restoreOriginal
            && ChangeDisplaySettingsExW(deviceName(), &*original, nullptr, 0, nullptr) != DISP_CHANGE_SUCCESSFUL) {
            qWarning("Cannot restore the primary display mode");
            return false;
        }
        applied.reset();
        original.reset();
        return restoreOriginal;
    }
};
}
