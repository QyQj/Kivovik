module;
#include <windows.h>

module kivovik.user_exchange;
import kivovik.host_ipc;
import std;

namespace kivovik::host {
UserExchange::UserExchange(std::wstring_view name, bool create)
    : region_(workerSection(name, L"User"), sizeof(UserData), create)
{
    if (create) ::new (region_.data()) UserData;
}

std::unique_ptr<UserExchange> UserExchange::join(std::wstring_view name)
{
    auto channel = std::make_unique<UserExchange>(name, false);
    auto& data = channel->state();
    if (data.process != GetCurrentProcessId() || data.closing)
        throw std::runtime_error("托盘进程标识不匹配。");
    return channel;
}
}
