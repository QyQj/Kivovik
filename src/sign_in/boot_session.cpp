module;
#include <windows.h>
#include <sddl.h>
#include <wtsapi32.h>

module kivovik.sign_in;

import std;
import kivovik.host_ipc;

namespace kivovik::sign_in {
namespace {
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;

std::expected<bool, std::uint32_t> flag(const wchar_t* name)
{
    DWORD value{};
    DWORD bytes = sizeof(value);
    const auto status = RegGetValueW(HKEY_LOCAL_MACHINE, host::settingsKey, name, RRF_RT_REG_DWORD, nullptr, &value, &bytes);
    if (status != ERROR_SUCCESS) return std::unexpected(std::uint32_t(status));
    if (value > 1) return std::unexpected(std::uint32_t(ERROR_INVALID_DATA));
    return value == 1;
}

bool ownerToken(HANDLE token)
{
    wchar_t sidText[192]{};
    DWORD bytes = sizeof(sidText);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, host::settingsKey, L"Owner", RRF_RT_REG_SZ, nullptr, sidText, &bytes)
        != ERROR_SUCCESS) return false;
    PSID owner{};
    if (!ConvertStringSidToSidW(sidText, &owner)) return false;
    const std::unique_ptr<void, decltype(&LocalFree)> release(owner, LocalFree);
    alignas(TOKEN_USER) std::byte user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    return GetTokenInformation(token, TokenUser, user, sizeof(user), &bytes)
        && EqualSid(owner, reinterpret_cast<TOKEN_USER*>(user)->User.Sid);
}

bool ownerSession(DWORD session)
{
    HANDLE raw{};
    if (!WTSQueryUserToken(session, &raw)) return false;
    const Handle token(raw, CloseHandle);
    return ownerToken(token.get());
}

bool activeOwner(DWORD session)
{
    const auto status = stateOf(session);
    return (status == SessionState::locked || status == SessionState::unlocked) && ownerSession(session);
}
}

bool displayConsole(std::uint32_t session)
{
    if (!session || WTSGetActiveConsoleSessionId() != session) return false;
    const auto state = stateOf(session);
    return state == SessionState::welcome || ((state == SessionState::locked || state == SessionState::unlocked)
        && ownerSession(session));
}

bool registeredUser(void* token) { return ownerToken(token); }

std::expected<bool, std::uint32_t> bootStatus() { return flag(L"Enabled"); }
bool bootEnabled() { return bootStatus().value_or(false); }

bool startAfterSignIn()
{
    // Older installations used Enabled for both the listener and the logon task.
    return bootOwner() && (flag(L"LogonEnabled").value_or(false) || bootEnabled());
}

bool localConnectionsOnly() { return flag(L"Loopback").value_or(false); }

bool bootOwner()
{
    HANDLE raw{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
    const Handle token(raw, CloseHandle);
    return ownerToken(token.get());
}

std::optional<std::uint32_t> bootTarget()
{
    if (!bootEnabled()) return {};
    const auto console = WTSGetActiveConsoleSessionId();
    if (console != 0xffffffff) {
        if (stateOf(console) == SessionState::welcome || activeOwner(console)) return console;
        return {};
    }

    // A remote-only Windows host may have no console. Never pick a different user or a disconnected session.
    PWTS_SESSION_INFOW entries{};
    DWORD count{};
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &entries, &count)) return {};
    const std::unique_ptr<void, decltype(&WTSFreeMemory)> release(entries, WTSFreeMemory);
    std::optional<std::uint32_t> target;
    for (const auto& entry : std::span(entries, count)) {
        if (!entry.SessionId || entry.State != WTSActive) continue;
        if (target || !activeOwner(entry.SessionId)) return {};
        target = entry.SessionId;
    }
    return target;
}
}
