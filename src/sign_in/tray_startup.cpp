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
