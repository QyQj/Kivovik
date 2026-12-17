module;
#include <windows.h>
#include <QLoggingCategory>

module kivovik.video:primary_display;

import kivovik.video;
import std;

namespace kivovik {

namespace {
DisplayResolution resolutionOf(const DEVMODEW& mode)
{
    return {static_cast<int>(mode.dmPelsWidth), static_cast<int>(mode.dmPelsHeight)};
}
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
