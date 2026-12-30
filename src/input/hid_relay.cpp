module;
#include <windows.h>
#include <sddl.h>

module kivovik.virtual_hid;

import std;
import kivovik.host_ipc;
import kivovik.sign_in;
import kivovik.hid_reports;
import :pipe;

namespace kivovik {
namespace {
hid::Handle relayPipe(std::wstring_view ticket)
{
    wchar_t owner[192]{};
    DWORD size = sizeof(owner);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SYSTEM\CurrentControlSet\Services\KivovikInput)", L"Owner",
            RRF_RT_REG_SZ, nullptr, owner, &size) != ERROR_SUCCESS) return {nullptr, CloseHandle};
    // Grant data and mode access, without FILE_CREATE_PIPE_INSTANCE or remote access.
    const auto acl = std::format(L"D:P(A;;GA;;;SY)(A;;0x12019b;;;{})", owner);
    PSECURITY_DESCRIPTOR descriptor{};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(acl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
        return {nullptr, CloseHandle};
    const std::unique_ptr<void, decltype(&LocalFree)> security(descriptor, LocalFree);
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
    const auto pipe = CreateNamedPipeW(hid::relayName(ticket).c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1, 64, 64, 0, &attributes);
    return {pipe == INVALID_HANDLE_VALUE ? nullptr : pipe, CloseHandle};
}

hid::Handle installedClient(HANDLE pipe, DWORD& session)
{
    ULONG pid{};
    wchar_t path[MAX_PATH]{};
    DWORD size = sizeof(path);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Kivovik)", L"InstallDirectory",
            RRF_RT_REG_SZ, nullptr, path, &size) != ERROR_SUCCESS || !GetNamedPipeClientProcessId(pipe, &pid))
        return {nullptr, CloseHandle};
    hid::Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid), CloseHandle);
    if (!process || !ProcessIdToSessionId(pid, &session) || !session || WTSGetActiveConsoleSessionId() != session
        || !hid::matchesImage(process.get(), std::filesystem::path(path) / L"Kivovik.exe")
        || sign_in::stateOf(session) != sign_in::SessionState::unlocked)
        return {nullptr, CloseHandle};
    return process;
}
}

// Each service invocation serves one installed client for one input grant.
// The relay has no listener on the network and accepts only complete HID reports.
unsigned long serveInputRelay(std::wstring_view ticket, void* stop)
{
    if (!host::validTicket(ticket)) return ERROR_INVALID_PARAMETER;
    const auto pipe = relayPipe(ticket);
    const hid::Handle ready(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
    if (!pipe || !ready) return ERROR_ACCESS_DENIED;
    OVERLAPPED io{.hEvent = ready.get()};
    DWORD bytes{};
    if (!ConnectNamedPipe(pipe.get(), &io) && GetLastError() != ERROR_PIPE_CONNECTED
        && !hid::finish(pipe.get(), io, bytes, 2000, stop)) return ERROR_CANCELLED;
    DWORD session{};
    const auto client = installedClient(pipe.get(), session);
    if (!client) return ERROR_ACCESS_DENIED;
    if (WaitForSingleObject(stop, 0) != WAIT_TIMEOUT) return ERROR_CANCELLED;
    const auto driver = hid::openDriver();
    if (!driver) return ERROR_DEVICE_NOT_AVAILABLE;
    while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
        hid::Command command{};
        io = {.hEvent = ready.get()};
        if (!ReadFile(pipe.get(), command.data(), DWORD(command.size()), &bytes, &io)
            && !hid::finish(pipe.get(), io, bytes, INFINITE, stop)) break;
        if (bytes < 2 || command[0] != hid::version || !hid::valid(command.data() + 1, bytes - 1)
            || WaitForSingleObject(client.get(), 0) != WAIT_TIMEOUT || WTSGetActiveConsoleSessionId() != session)
            return ERROR_ACCESS_DENIED;
        // A completed read and the session change can signal at the same time.
        if (WaitForSingleObject(stop, 0) != WAIT_TIMEOUT) break;
        hid::Reply reply{};
        if (!hid::request(driver.get(), ready.get(), command, bytes, reply)) return ERROR_DEVICE_NOT_AVAILABLE;
        io = {.hEvent = ready.get()};
        if (!WriteFile(pipe.get(), reply.data(), DWORD(reply.size()), &bytes, &io)
            && !hid::finish(pipe.get(), io, bytes, 200, stop)) break;
        if (bytes != reply.size()) break;
    }
    return ERROR_SUCCESS;
}
}
