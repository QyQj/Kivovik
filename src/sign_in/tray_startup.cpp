module;
#include <windows.h>

module kivovik.startup;

import std;

namespace kivovik::startup {
namespace {
constexpr auto runKey = LR"(Software\Microsoft\Windows\CurrentVersion\Run)";
constexpr auto valueName = L"Kivovik";

std::wstring trayCommand()
{
    wchar_t path[MAX_PATH]{};
    const auto length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return {};
    return std::format(LR"("{}" --after-sign-in)", path);
}
}

bool upgradeRequested()
{
    // Setup registers the target PID only while stopping a verified installation.
    const auto name = std::format(L"Upgrade{}", GetCurrentProcessId());
    wchar_t stamp[24]{};
    DWORD bytes = sizeof(stamp);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Kivovik)", name.c_str(), RRF_RT_REG_SZ,
                     nullptr, stamp, &bytes) != ERROR_SUCCESS) return false;
    wchar_t* end{};
    const auto requested = std::wcstoull(stamp, &end, 10);
    if (!requested || *end) return false;
    FILETIME created{}, exited{}, kernel{}, user{}, now{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return false;
    GetSystemTimeAsFileTime(&now);
    return requested >= std::bit_cast<ULONGLONG>(created)
        && std::bit_cast<ULONGLONG>(now) - requested < 60ULL * 10'000'000;
}

bool canResumeTray(std::string_view owner)
{
    TOKEN_ELEVATION elevation{};
    DWORD bytes{};
    if (!GetTokenInformation(GetCurrentProcessToken(), TokenElevation, &elevation, sizeof(elevation), &bytes)
        || elevation.TokenIsElevated) return false;
    return currentOwner() == std::wstring(owner.begin(), owner.end());
}

bool trayStartupEnabled()
{
    wchar_t value[MAX_PATH + 1]{};
    DWORD bytes = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, runKey, valueName, RRF_RT_REG_SZ, nullptr, value, &bytes)
        != ERROR_SUCCESS || !value[0]) return false;
    return _wcsicmp(value, trayCommand().c_str()) == 0;
}

void setTrayStartup(bool enabled)
{
    if (enabled) {
        const auto command = trayCommand();
        if (command.empty() || command.size() > MAX_PATH)
            throw std::runtime_error("程序路径过长，无法设置托盘自启。");
        const auto error = RegSetKeyValueW(HKEY_CURRENT_USER, runKey, valueName, REG_SZ,
            command.c_str(), DWORD((command.size() + 1) * sizeof(wchar_t)));
        if (error) throw std::runtime_error(std::format("保存托盘自启设置失败 (Windows {})。", error));
    } else if (trayStartupEnabled()) {
        const auto error = RegDeleteKeyValueW(HKEY_CURRENT_USER, runKey, valueName);
        if (error && error != ERROR_FILE_NOT_FOUND)
            throw std::runtime_error(std::format("关闭托盘自启失败 (Windows {})。", error));
    }
}
}
