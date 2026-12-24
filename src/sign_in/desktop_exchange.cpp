module;
#include <windows.h>
#include <sddl.h>
#include <QScopeGuard>

module kivovik.desktop_exchange;

import kivovik.host_ipc;
import std;

namespace kivovik::host {
namespace {
std::wstring sectionName(std::wstring_view name)
{
    if (name.size() < 34 || name.size() > 43 || name[32] != L'.' || !validTicket(name.substr(0, 32))
        || name.substr(33).find_first_not_of(L"0123456789") != std::wstring_view::npos)
        throw std::runtime_error("无效的桌面会话标识。");
    return std::format(L"Desktop.{}", name);
}
}

struct DesktopExchange::Events {
    std::array<HANDLE, std::to_underlying(Signal::count)> values{};
    ~Events() { for (const auto event : values) if (event) CloseHandle(event); }
};

DesktopExchange::DesktopExchange(std::wstring_view name, bool create, bool user)
    : region_(sectionName(name), sizeof(DesktopData), create, user), events_(std::make_unique<Events>())
{
    PSECURITY_DESCRIPTOR descriptor{};
    // Event generic read/write does not include SYNCHRONIZE. The user only
    // needs to signal and wait on these events, never change their ACL.
    std::wstring access;
    if (create) {
        access = desktopAccess(false);
        if (user) access += std::format(L"(A;;0x00100002;;;{})", ownerSid());
    }
    if (create && !ConvertStringSecurityDescriptorToSecurityDescriptorW(access.c_str(),
        SDDL_REVISION_1, &descriptor, nullptr)) throw std::runtime_error("无法设置桌面通知权限。");
    const auto release = qScopeGuard([&] { if (descriptor) LocalFree(descriptor); });
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
    for (unsigned i = 0; i != events_->values.size(); ++i) {
        const auto key = std::format(LR"(Global\Kivovik.Desktop.{}.{})", name, i);
        auto& event = events_->values[i];
        event = create ? CreateEventW(&attributes, FALSE, FALSE, key.c_str())
                       : OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, key.c_str());
        if (!event || (create && GetLastError() == ERROR_ALREADY_EXISTS))
            throw std::runtime_error(std::format("无法打开桌面通知 (Windows {})。", GetLastError()));
    }
    // The paging file provides zeroed storage. Default initialization leaves
    // the large video slots untouched until the first encoded frame arrives.
    if (create) ::new (region_.data()) DesktopData;
}

DesktopExchange::~DesktopExchange() = default;
void* DesktopExchange::event(Signal signal) const { return events_->values[std::to_underlying(signal)]; }
void DesktopExchange::signal(Signal id) const { SetEvent(event(id)); }
bool DesktopExchange::wait(Signal id, unsigned timeoutMs) const
{
    return WaitForSingleObject(event(id), timeoutMs) == WAIT_OBJECT_0;
}

void DesktopExchange::close()
{
    state().closing = true;
    for (const auto handle : events_->values) SetEvent(handle);
}

std::shared_ptr<DesktopExchange> DesktopExchange::join(std::wstring_view name, bool user)
{
    const auto until = GetTickCount64() + 5000;
    for (;;) {
        try {
            auto exchange = std::make_shared<DesktopExchange>(name, false, user);
            auto& data = exchange->state();
            if (data.worker && data.worker == GetCurrentProcessId() && data.user == user && !data.closing)
                return exchange;
        } catch (const std::exception&) {
            // The broker publishes the PID after CreateProcessAsUser returns.
            if (GetTickCount64() >= until) throw;
        }
        if (GetTickCount64() >= until) throw std::runtime_error("桌面进程标识不匹配。");
        Sleep(15);
    }
}
}
