module;
#include <windows.h>
#include <wtsapi32.h>

module kivovik.sign_in;

import std;

namespace kivovik::sign_in {
std::uint32_t currentSession()
{
    DWORD id{};
    return ProcessIdToSessionId(GetCurrentProcessId(), &id) ? id : 0;
}

SessionState stateOf(std::uint32_t session)
{
    if (!session || session == 0xffffffff) return SessionState::unavailable;
    LPWSTR buffer = nullptr;
    DWORD bytes{};
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session, WTSSessionInfoEx, &buffer, &bytes))
        return SessionState::unavailable;
    const std::unique_ptr<void, decltype(&WTSFreeMemory)> release(buffer, WTSFreeMemory);
    const auto* info = reinterpret_cast<WTSINFOEXW*>(buffer);
    if (bytes < sizeof(WTSINFOEXW) || info->Level != 1) return SessionState::unavailable;
    const auto& state = info->Data.WTSInfoExLevel1;
    if (state.SessionId != session) return SessionState::unavailable;
    if (state.SessionState == WTSDisconnected && state.UserName[0]) return SessionState::disconnected;
    if (state.SessionState != WTSActive && state.SessionState != WTSConnected) return SessionState::unavailable;
    if (!state.UserName[0]) return SessionState::welcome;
    if (state.SessionFlags == WTS_SESSIONSTATE_LOCK) return SessionState::locked;
    if (state.SessionFlags == WTS_SESSIONSTATE_UNLOCK) return SessionState::unlocked;
    return SessionState::unavailable;
}

}
