module;
#include <winsock2.h>
#include <windows.h>
#include <sddl.h>
#include <aclapi.h>
#include <QScopeGuard>

module kivovik.startup;

import kivovik.sign_in;
import kivovik.host_ipc;
import std;

namespace kivovik::startup {
namespace {
using Service = std::unique_ptr<SC_HANDLE__, decltype(&CloseServiceHandle)>;
constexpr auto account = host::serviceAccount;

[[noreturn]] void failed(const char* operation, DWORD error = GetLastError())
{
    throw std::runtime_error(std::format("{} (Windows {})。", operation, error));
}

std::wstring sidString(PSID sid)
{
    LPWSTR raw{};
    if (!ConvertSidToStringSidW(sid, &raw)) failed("读取 Windows 帐户标识失败");
    const auto release = qScopeGuard([&] { LocalFree(raw); });
    return raw;
}

}

std::wstring currentOwner()
{
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) failed("读取当前帐户失败");
    const auto close = qScopeGuard([&] { CloseHandle(token); });
    alignas(TOKEN_USER) std::byte user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    DWORD length{};
    if (!GetTokenInformation(token, TokenUser, user, sizeof(user), &length)) failed("读取当前用户失败");
    return sidString(reinterpret_cast<TOKEN_USER*>(user)->User.Sid);
}

namespace {
Service install(SC_HANDLE manager, const std::wstring& directory, bool boot)
{
    const auto name = boot ? host::serviceName : host::brokerName;
    const auto label = boot ? L"Kivovik - 远程连接服务" : L"Kivovik - 桌面会话启动器";
    const auto command = std::format(LR"("{}\{}.exe")", directory, name);
    const DWORD access = SERVICE_QUERY_CONFIG | SERVICE_CHANGE_CONFIG | READ_CONTROL | WRITE_DAC;
    Service service(CreateServiceW(manager, name, label, access, SERVICE_WIN32_OWN_PROCESS,
        SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL, command.c_str(), nullptr, nullptr,
        boot ? L"Tcpip\0" : nullptr, boot ? account : nullptr, nullptr), CloseServiceHandle);
    if (service) return service;
    if (GetLastError() != ERROR_SERVICE_EXISTS) failed("创建 Kivovik 服务失败");
    service.reset(OpenServiceW(manager, name, access));
    if (!service) failed("读取已有 Kivovik 服务失败");
    alignas(QUERY_SERVICE_CONFIGW) BYTE buffer[8192]{};
    const auto config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buffer);
    DWORD bytes{};
    if (!QueryServiceConfigW(service.get(), config, sizeof(buffer), &bytes)
        || config->dwServiceType != SERVICE_WIN32_OWN_PROCESS
        || _wcsicmp(command.c_str(), config->lpBinaryPathName)
        || _wcsicmp(boot ? account : L"LocalSystem", config->lpServiceStartName))
        throw std::runtime_error("已有同名服务但安装位置或帐户不同，请先检查 Windows 服务列表。");
    return service;
}

void allowScreenRequests(SC_HANDLE service, PSID sid)
{
    PACL previous{};
    PSECURITY_DESCRIPTOR descriptor{};
    if (const auto error = GetSecurityInfo(service, SE_SERVICE, DACL_SECURITY_INFORMATION,
            nullptr, nullptr, &previous, nullptr, &descriptor))
        failed("读取登录服务权限失败", error);
    const auto release = qScopeGuard([&] { LocalFree(descriptor); });
    EXPLICIT_ACCESSW entry{};
    entry.grfAccessPermissions = SERVICE_START | SERVICE_QUERY_STATUS;
    entry.grfAccessMode = SET_ACCESS;
    BuildTrusteeWithSidW(&entry.Trustee, sid);
    PACL next{};
    if (const auto error = SetEntriesInAclW(1, &entry, previous, &next)) failed("创建登录服务权限失败", error);
    const auto freeAcl = qScopeGuard([&] { LocalFree(next); });
    if (const auto error = SetSecurityInfo(service, SE_SERVICE, DACL_SECURITY_INFORMATION,
            nullptr, nullptr, next, nullptr))
        failed("设置登录服务权限失败", error);
}

void installProfile(std::wstring_view listenerSid, const std::wstring& owner, bool local)
{
    // Machine DPAPI requires a separate protected ACL. Only the dedicated listener may read it.
    std::wstring acl = L"D:P(A;CI;KA;;;SY)(A;CI;KA;;;BA)";
    if (!listenerSid.empty()) acl += std::format(L"(A;CI;KR;;;{})", listenerSid);
    // Owner access is confined to flags and the original settings path on the root.
    const auto rootAcl = acl + std::format(L"(A;;0x0001;;;{})", owner);
    PSECURITY_DESCRIPTOR security{};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(rootAcl.c_str(), SDDL_REVISION_1, &security, nullptr))
        failed("初始化开机权限失败");
    const auto release = qScopeGuard([&] { LocalFree(security); });
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), security, FALSE};
    DWORD disposition{};
    HKEY key{};
    const auto error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, host::settingsKey, 0, nullptr, 0,
        KEY_ALL_ACCESS, &attributes, &key, &disposition);
    if (error) failed("创建开机配置失败", error);
    const auto close = qScopeGuard([&] { RegCloseKey(key); });
    if (disposition != REG_CREATED_NEW_KEY && !sign_in::bootOwner())
        throw std::runtime_error("本机开机访问由另一 Windows 帐户管理。");
    constexpr auto rights = DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION;
    if (const auto status = RegSetKeySecurity(key, rights, security)) failed("设置开机配置权限失败", status);

    // Existing identity material must keep its contents and must never inherit the owner's query right.
    HKEY identity{};
    const auto opened = RegOpenKeyExW(key, L"identity", 0, WRITE_DAC, &identity);
    if (opened == ERROR_SUCCESS) {
        const auto closeIdentity = qScopeGuard([&] { RegCloseKey(identity); });
        PSECURITY_DESCRIPTOR restricted{};
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(acl.c_str(), SDDL_REVISION_1, &restricted, nullptr))
            failed("初始化开机身份权限失败");
        const auto freeIdentity = qScopeGuard([&] { LocalFree(restricted); });
        if (const auto status = RegSetKeySecurity(identity, rights, restricted)) failed("设置开机身份权限失败", status);
    } else if (opened != ERROR_FILE_NOT_FOUND) {
        failed("读取开机身份权限失败", opened);
    }
    if (const auto status = RegSetValueExW(key, L"Owner", 0, REG_SZ, reinterpret_cast<const BYTE*>(owner.c_str()),
            DWORD((owner.size() + 1) * sizeof(wchar_t)))) failed("保存开机用户失败", status);
    const auto preferences = preferencesDirectory();
    if (const auto status = RegSetValueExW(key, L"PreferencesDirectory", 0, REG_SZ,
            reinterpret_cast<const BYTE*>(preferences.c_str()), DWORD((preferences.size() + 1) * sizeof(wchar_t))))
        failed("保存开机设置路径失败", status);
    DWORD scope = local ? 1 : 0;
    if (const auto status = RegSetValueExW(key, L"Loopback", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&scope),
            sizeof(scope))) failed("保存监听范围失败", status);
}

void changeStart(SC_HANDLE service, DWORD mode)
{
    if (!ChangeServiceConfigW(service, SERVICE_NO_CHANGE, mode, SERVICE_NO_CHANGE, nullptr, nullptr, nullptr,
            nullptr, nullptr, nullptr, nullptr)) failed("配置开机服务失败");
}
}

void configureLogon(bool enable, bool loopback)
{
    const auto owner = currentOwner();
    if (!enable) {
        if (sign_in::bootOwner()) setLogonStart(false, owner, installedDirectory());
        return;
    }
    HKEY profile{};
    const auto status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, host::settingsKey, 0, KEY_QUERY_VALUE, &profile);
    if (status == ERROR_SUCCESS) {
        RegCloseKey(profile);
        if (!sign_in::bootOwner()) throw std::runtime_error("本机开机访问由另一 Windows 帐户管理。");
    } else if (status != ERROR_FILE_NOT_FOUND && status != ERROR_PATH_NOT_FOUND) {
        failed("无法查询开机配置", status);
    }
    const auto directory = installFiles();
    const auto listening = sign_in::bootStatus();
    if (!listening && listening.error() != ERROR_FILE_NOT_FOUND && listening.error() != ERROR_PATH_NOT_FOUND)
        failed("读取开机服务状态失败", listening.error());
    installProfile(listening.value_or(false) ? host::serviceSid() : std::wstring{}, owner, loopback);
    setLogonStart(true, owner, directory);
}

void configureHost(bool enable, bool loopback)
{
    if (!sign_in::bootOwner()) throw std::runtime_error("本机开机访问由另一 Windows 帐户管理。");
    const Service manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE), CloseServiceHandle);
    if (!manager) failed("管理开机程序需要管理员权限");
    if (!enable) {
        const Service boot(OpenServiceW(manager.get(), host::serviceName, SERVICE_CHANGE_CONFIG | SERVICE_STOP | SERVICE_QUERY_STATUS), CloseServiceHandle);
        if (boot) changeStart(boot.get(), SERVICE_DISABLED);
        else if (GetLastError() != ERROR_SERVICE_DOES_NOT_EXIST) failed("停用开机服务失败");
        // The listener also exits on Enabled=0. It may already be stopping when SCM receives our request.
        for (unsigned retry = 0; boot; ++retry) {
            SERVICE_STATUS current{};
            if (!QueryServiceStatus(boot.get(), &current)) failed("读取远程连接服务状态失败");
            if (current.dwCurrentState == SERVICE_STOPPED) break;
            if (retry >= 100) throw std::runtime_error("远程连接服务仍在退出。");
            if (current.dwCurrentState == SERVICE_RUNNING && !ControlService(boot.get(), SERVICE_CONTROL_STOP, &current)) {
                const auto error = GetLastError();
                if (error != ERROR_SERVICE_NOT_ACTIVE && error != ERROR_SERVICE_CANNOT_ACCEPT_CTRL)
                    failed("停止远程连接服务失败", error);
            }
            Sleep(50);
        }
        return;
    }
    const auto directory = installedDirectory();
    const auto boot = install(manager.get(), directory, true);
    const auto screen = install(manager.get(), directory, false);
    alignas(DWORD) BYTE sid[SECURITY_MAX_SID_SIZE]{};
    wchar_t domain[256]{};
    DWORD length = sizeof(sid), domainLength = 256;
    SID_NAME_USE use{};
    if (!LookupAccountNameW(nullptr, account, sid, &length, domain, &domainLength, &use))
        failed("读取开机服务帐户失败");
    installProfile(sidString(sid), currentOwner(), loopback);
    allowScreenRequests(screen.get(), sid);
    changeStart(boot.get(), SERVICE_AUTO_START);
}

bool startHost()
{
    if (!sign_in::bootOwner() || !sign_in::bootEnabled()) return false;
    if (host::serviceProcess()) return true;
    const Service manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT), CloseServiceHandle);
    if (!manager) return false;
    const Service service(OpenServiceW(manager.get(), host::serviceName, SERVICE_START), CloseServiceHandle);
    return service && (StartServiceW(service.get(), 0, nullptr) || GetLastError() == ERROR_SERVICE_ALREADY_RUNNING);
}
}
