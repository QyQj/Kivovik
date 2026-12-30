module;
#include <windows.h>

module kivovik.virtual_hid:pipe;

import std;
import kivovik.hid_reports;

namespace kivovik::hid {
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
using Command = std::array<unsigned char, 1 + keyboardSize>;
using Reply = std::array<unsigned char, 3>;

std::wstring relayName(std::wstring_view ticket)
{
    return std::format(LR"(\\.\pipe\KivovikInput-{})", ticket);
}

bool matchesImage(HANDLE process, const std::filesystem::path& expected)
{
    wchar_t image[MAX_PATH]{};
    DWORD length = MAX_PATH;
    return QueryFullProcessImageNameW(process, 0, image, &length) && !_wcsicmp(image, expected.c_str());
}

Handle openPipe(const wchar_t* name)
{
    const auto pipe = CreateFileW(name, FILE_GENERIC_READ | FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES,
        0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return {nullptr, CloseHandle};
    Handle handle(pipe, CloseHandle);
    DWORD mode = PIPE_READMODE_MESSAGE;
    if (!SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)) handle.reset();
    return handle;
}

Handle openDriver()
{
    auto pipe = openPipe(LR"(\\.\pipe\KivovikHid-{789ab540-a0d2-4fa6-ae76-2bb2cab0616a})");
    if (!pipe) return pipe;
    ULONG server{};
    wchar_t system[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(system, MAX_PATH);
    if (!length || length >= MAX_PATH || !GetNamedPipeServerProcessId(pipe.get(), &server))
        return {nullptr, CloseHandle};
    const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, server), CloseHandle);
    if (!process || !matchesImage(process.get(), std::filesystem::path(system) / L"WUDFHost.exe")) pipe.reset();
    return pipe;
}

bool finish(HANDLE pipe, OVERLAPPED& io, DWORD& transferred, DWORD timeout, HANDLE stop = nullptr)
{
    if (GetLastError() != ERROR_IO_PENDING) return false;
    const HANDLE events[]{io.hEvent, stop};
    if (WaitForMultipleObjects(stop ? 2 : 1, events, FALSE, timeout) != WAIT_OBJECT_0) {
        CancelIoEx(pipe, &io);
        GetOverlappedResult(pipe, &io, &transferred, TRUE);
        return false;
    }
    return GetOverlappedResult(pipe, &io, &transferred, FALSE) != FALSE;
}

bool request(HANDLE pipe, HANDLE ready, Command& command, DWORD size, Reply& reply)
{
    DWORD bytes{};
    OVERLAPPED io{.hEvent = ready};
    if (!TransactNamedPipe(pipe, command.data(), size, reply.data(), DWORD(reply.size()), &bytes, &io)
        && !finish(pipe, io, bytes, 200)) return false;
    return bytes == reply.size() && reply[0] == version && reply[1] == 0;
}
}
