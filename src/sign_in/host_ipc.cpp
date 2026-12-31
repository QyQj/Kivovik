module;
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <combaseapi.h>
#include <QScopeGuard>

module kivovik.host_ipc;

import std;

namespace kivovik::host {
namespace {
using Service = std::unique_ptr<SC_HANDLE__, decltype(&CloseServiceHandle)>;

Service openService(const wchar_t* name, DWORD permissions)
{
    const Service manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT), CloseServiceHandle);
    return Service(manager ? OpenServiceW(manager.get(), name, permissions) : nullptr, CloseServiceHandle);
}

std::wstring sidText(PSID sid)
{
    wchar_t* value{};
    if (!sid || !ConvertSidToStringSidW(sid, &value)) throw std::runtime_error("无法读取 Windows 帐户标识。");
    const auto release = qScopeGuard([&] { LocalFree(value); });
    return value;
}

bool expectedOwner(HANDLE mapping, bool systemOnly)
{
    PSID owner{};
    PSECURITY_DESCRIPTOR security{};
    if (GetSecurityInfo(mapping, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner,
                        nullptr, nullptr, nullptr, &security) != ERROR_SUCCESS) return false;
    const auto release = qScopeGuard([&] { LocalFree(security); });
    return systemOnly ? IsWellKnownSid(owner, WinLocalSystemSid) : sidText(owner) == serviceSid();
}
}

bool validTicket(std::wstring_view value)
{
    return value.size() == 32 && value.find_first_not_of(L"0123456789abcdef") == std::wstring_view::npos;
}

std::wstring newTicket()
{
    GUID id{};
    if (FAILED(CoCreateGuid(&id))) throw std::runtime_error("无法生成会话标识。");
    std::wstring text;
    for (const auto byte : std::as_bytes(std::span(&id, 1)))
        text += std::format(L"{:02x}", std::to_integer<unsigned>(byte));
    return text;
}

ProcessId serviceProcess(const wchar_t* name)
{
    const auto service = openService(name, SERVICE_QUERY_STATUS);
    SERVICE_STATUS_PROCESS status{};
    DWORD bytes{};
    if (service && QueryServiceStatusEx(service.get(), SC_STATUS_PROCESS_INFO,
        reinterpret_cast<BYTE*>(&status), sizeof(status), &bytes)
        && status.dwServiceType == SERVICE_WIN32_OWN_PROCESS && status.dwCurrentState == SERVICE_RUNNING)
        return status.dwProcessId;
    return 0;
}

bool serviceRunning(ProcessId pid) { return pid && serviceProcess() == pid; }

bool startBroker(std::wstring_view ticket)
{
    if (!validTicket(ticket) || !serviceRunning(GetCurrentProcessId())) return false;
    auto service = openService(brokerName, SERVICE_START | SERVICE_QUERY_STATUS);
    const std::wstring value(ticket);
    const wchar_t* args[]{value.c_str()};
    if (!service) return false;
    return StartServiceW(service.get(), 1, args) != 0;
}

std::wstring serviceSid()
{
    static const auto sid = [] {
        alignas(DWORD) BYTE value[SECURITY_MAX_SID_SIZE]{};
        wchar_t domain[256]{};
        DWORD length = sizeof(value), domainLength = 256;
        SID_NAME_USE type{};
        if (!LookupAccountNameW(nullptr, serviceAccount, value, &length, domain, &domainLength, &type))
            throw std::runtime_error("无法查询远程连接服务帐户。");
        return sidText(value);
    }();
    return sid;
}

std::wstring ownerSid()
{
    wchar_t sid[192]{};
    DWORD bytes = sizeof(sid);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, settingsKey, L"Owner", RRF_RT_REG_SZ, nullptr, sid, &bytes)
        != ERROR_SUCCESS) throw std::runtime_error("无法读取远程访问的 Windows 帐户。");
    PSID parsed{};
    if (!ConvertStringSidToSidW(sid, &parsed)) throw std::runtime_error("无效的 Windows 帐户标识。");
    const auto release = qScopeGuard([&] { LocalFree(parsed); });
    return sidText(parsed);
}

std::wstring serviceAccess()
{
    return std::format(L"D:P(A;;GA;;;SY)(A;;GA;;;{})", serviceSid());
}

struct SharedRegion::Storage {
    std::unique_ptr<void, decltype(&CloseHandle)> file{nullptr, CloseHandle};
    std::unique_ptr<void, decltype(&UnmapViewOfFile)> memory{nullptr, UnmapViewOfFile};
};

SharedRegion::SharedRegion(std::wstring_view name, std::size_t bytes, bool create)
    : storage(std::make_unique<Storage>())
{
    const std::wstring full = std::format(LR"(Global\Kivovik.{})", name);
    const bool systemOnly = name.starts_with(L"Layout.");
    if (create) {
        auto acl = systemOnly ? std::wstring(L"O:SYD:P(A;;GA;;;SY)") : serviceAccess();
        // The owner can manage the panel and exchange files, never submit desktop input.
        if (name.starts_with(L"Panel.") || name.starts_with(L"User."))
            acl += std::format(L"(A;;GRGW;;;{})", ownerSid());
        PSECURITY_DESCRIPTOR descriptor{};
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(acl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
            throw std::runtime_error("无法设置共享内存权限。");
        const auto release = qScopeGuard([&] { LocalFree(descriptor); });
        SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
        const auto mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &attributes, PAGE_READWRITE, 0, DWORD(bytes), full.c_str());
        const auto error = GetLastError();
        storage->file.reset(mapping);
        if (!mapping || error == ERROR_ALREADY_EXISTS)
            throw std::runtime_error(std::format("创建会话共享内存失败 (Windows {})。", error));
    } else {
        storage->file.reset(OpenFileMappingW(FILE_MAP_WRITE | READ_CONTROL, FALSE, full.c_str()));
        if (!storage->file || !expectedOwner(storage->file.get(), systemOnly))
            throw std::runtime_error("无法确认会话共享内存归属。");
    }
    storage->memory.reset(MapViewOfFile(storage->file.get(), FILE_MAP_WRITE, 0, 0, bytes));
    if (!storage->memory) throw std::runtime_error("无法映射会话共享内存。");
}

SharedRegion::~SharedRegion() = default;
void* SharedRegion::data() const { return storage->memory.get(); }

std::wstring workerSection(std::wstring_view name, std::wstring_view channel)
{
    if (name.size() < 34 || name.size() > 43 || name[32] != L'.' || !validTicket(name.substr(0, 32))
        || name.substr(33).find_first_not_of(L"0123456789") != std::wstring_view::npos)
        throw std::runtime_error("无效的桌面会话标识。");
    return std::format(L"{}.{}", channel, name);
}

std::wstring sessionName(std::wstring_view ticket)
{
    if (!validTicket(ticket)) throw std::runtime_error("会话标识无效。");
    return std::format(L"Session.2.{}", ticket);
}

ConnectionLink::ConnectionLink(std::wstring ticket, bool create)
    : ticket_(std::move(ticket)), region_(sessionName(ticket_), sizeof(Connection), create)
{
    if (create) {
        std::construct_at(static_cast<Connection*>(region_.data()));
        state().service = GetCurrentProcessId();
        std::ranges::copy(newTicket(), state().trayTicket.begin());
    }
    if (!serviceRunning(state().service)) throw std::runtime_error("会话不属于正在运行的远程连接服务。");
}

bool ConnectionLink::live() const
{
    return !state().closing.load() && state().stream.load() && serviceRunning(state().service);
}

std::wstring ConnectionLink::workerName(std::uint32_t generation) const
{
    return std::format(L"{}.{}", ticket_, generation);
}
}
