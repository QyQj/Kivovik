#include <windows.h>
#include <shellapi.h>
#include <QCoreApplication>
#include <QScopeGuard>

import std;
import kivovik.host_ipc;
import kivovik.sign_in;
import kivovik.desktop_worker;
import kivovik.display_broker;
import kivovik.video;
import kivovik.virtual_hid;

namespace {
using namespace kivovik;
using namespace kivovik::sign_in;
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
SERVICE_STATUS_HANDLE statusHandle{};
HANDLE stopEvent{};
bool inputOnly{};

bool report(DWORD state, DWORD error = ERROR_SUCCESS, DWORD checkpoint = 1)
{
    SERVICE_STATUS status{};
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = state;
    status.dwWin32ExitCode = error;
    if (state == SERVICE_RUNNING) {
        status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
        if (inputOnly) status.dwControlsAccepted |= SERVICE_ACCEPT_SESSIONCHANGE;
    }
    if (state == SERVICE_STOP_PENDING) {
        status.dwWaitHint = 15000;
        status.dwCheckPoint = checkpoint;
    }
    return SetServiceStatus(statusHandle, &status) != FALSE;
}

void WINAPI control(DWORD code)
{
    if (code == SERVICE_CONTROL_STOP || code == SERVICE_CONTROL_SHUTDOWN) {
        report(SERVICE_STOP_PENDING);
        SetEvent(stopEvent);
    }
}

constexpr bool endsInput(DWORD event, DWORD session, DWORD console)
{
    if (!console || console == 0xffffffff || event == WTS_CONSOLE_CONNECT || event == WTS_CONSOLE_DISCONNECT)
        return true;
    return session == console && (event == WTS_SESSION_LOCK || event == WTS_SESSION_LOGOFF
        || event == WTS_SESSION_TERMINATE || event == WTS_REMOTE_CONNECT || event == WTS_REMOTE_DISCONNECT);
}

static_assert(endsInput(WTS_SESSION_LOCK, 1, 1) && !endsInput(WTS_SESSION_LOCK, 2, 1));
static_assert(endsInput(WTS_CONSOLE_DISCONNECT, 1, 2) && endsInput(WTS_SESSION_LOGOFF, 1, 1));

DWORD WINAPI inputControl(DWORD code, DWORD event, void* data, void*)
{
    if (code == SERVICE_CONTROL_SESSIONCHANGE) {
        const auto change = static_cast<const WTSSESSION_NOTIFICATION*>(data);
        if (!change || change->cbSize < sizeof(*change)
            || endsInput(event, change->dwSessionId, WTSGetActiveConsoleSessionId())) SetEvent(stopEvent);
    } else if (code == SERVICE_CONTROL_STOP || code == SERVICE_CONTROL_SHUTDOWN) {
        control(code);
    } else if (code != SERVICE_CONTROL_INTERROGATE) {
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
    return NO_ERROR;
}

Handle desktopToken(DWORD session)
{
    HANDLE raw{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE, &raw)) return {nullptr, CloseHandle};
    const Handle service(raw, CloseHandle);
    HANDLE primary{};
    if (!DuplicateTokenEx(raw, TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_DUPLICATE | TOKEN_ADJUST_SESSIONID
            | TOKEN_ADJUST_DEFAULT, nullptr, SecurityImpersonation, TokenPrimary, &primary))
        return {nullptr, CloseHandle};
    Handle token(primary, CloseHandle);
    if (!SetTokenInformation(primary, TokenSessionId, &session, sizeof(session))) return {nullptr, CloseHandle};
    return token;
}

enum class Role { capture, restore };

Handle launch(DWORD session, host::Desktop desktop, const std::wstring& ticket, Role role, std::wstring_view secure = {})
{
    const auto token = desktopToken(session);
    if (!token) return {nullptr, CloseHandle};
    wchar_t path[MAX_PATH]{};
    const auto length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return {nullptr, CloseHandle};
    const auto directory = std::filesystem::path(path).parent_path();
    const auto program = directory / L"KivovikWorker.exe";
    const auto mode = role == Role::restore ? L"--restore-display"
        : desktop == host::Desktop::user ? L"--desktop" : L"--sign-in";
    auto command = std::format(L"\"{}\" {} {}", program.native(), mode, ticket);
    STARTUPINFOW startup{sizeof(startup)};
    wchar_t login[] = L"WinSta0\\Winlogon";
    wchar_t normal[] = L"WinSta0\\Default";
    const bool wallpaper = role == Role::capture && desktop == host::Desktop::signIn && secure == L"Default";
    startup.lpDesktop = desktop == host::Desktop::user || wallpaper ? normal : login;
    PROCESS_INFORMATION child{};
    if (!CreateProcessAsUserW(token.get(), program.c_str(), command.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, nullptr, directory.c_str(), &startup, &child))
        return {nullptr, CloseHandle};
    CloseHandle(child.hThread);
    return {child.hProcess, CloseHandle};
}

DWORD serve(std::wstring ticket)
{
    host::ConnectionLink link(std::move(ticket));
    auto& state = link.state();
    const Handle parent(OpenProcess(SYNCHRONIZE, FALSE, state.service), CloseHandle);
    const Handle stream(OpenProcess(SYNCHRONIZE, FALSE, state.stream), CloseHandle);
    if (!parent || !stream || !link.live() || !bootEnabled()) return ERROR_ACCESS_DENIED;
    const HANDLE wait[]{parent.get(), stream.get(), stopEvent};
    Handle worker(nullptr, CloseHandle);
    DisplayBroker display(link);
    const auto stopWorker = [&] {
        state.worker = 0;
        state.desktop = host::Desktop::waiting;
        state.session = 0;
        ++state.generation;
        if (worker && WaitForSingleObject(worker.get(), 750) == WAIT_TIMEOUT) {
            TerminateProcess(worker.get(), ERROR_CANCELLED);
            WaitForSingleObject(worker.get(), 1000);
        }
        worker.reset();
    };
    const auto release = qScopeGuard([&] {
        // Stream exit also enters this path without a service control request.
        report(SERVICE_STOP_PENDING, ERROR_SUCCESS, 2);
        display.shutdown();
        state.closing = true;
        while (!display.stopped()) {
            // The stream may have exited between desktop workers. Only start a
            // replacement for restoration in the original local console.
            const auto session = display.recoverySession();
            if (session && (!worker || WaitForSingleObject(worker.get(), 0) == WAIT_OBJECT_0)
                && displayConsole(session)) {
                const auto desktop = stateOf(session) == SessionState::unlocked
                    ? host::Desktop::user : host::Desktop::signIn;
                worker = launch(session, desktop, link.ticket(), Role::restore);
            }
            Sleep(40);
        }
        report(SERVICE_STOP_PENDING, ERROR_SUCCESS, 3);
        stopWorker();
    });
    ULONGLONG retry{};
    while (!state.closing && WaitForMultipleObjects(3, wait, FALSE, 0) == WAIT_TIMEOUT && bootEnabled()) {
        const auto now = GetTickCount64();
        state.brokerTick = now;
        const auto session = bootTarget().value_or(0);
        const auto desktop = !session ? host::Desktop::waiting : stateOf(session) == SessionState::unlocked
            ? host::Desktop::user : host::Desktop::signIn;
        // bootTarget has verified the signed-in owner. Keep the encrypted
        // worker for this session. The stream also waits for Default to be active.
        if (worker && session && state.session == session && state.desktop == host::Desktop::signIn
            && desktop == host::Desktop::user) {
            state.desktop = desktop;
        }
        if (worker && (state.session != session || state.desktop != desktop
             || WaitForSingleObject(worker.get(), 0) != WAIT_TIMEOUT || state.restart == state.generation.load()))
            stopWorker();
        if (session && !worker) {
            const auto secure = display.takeDesktop(session);
            if (secure.empty() && now < retry) {
                if (WaitForMultipleObjects(3, wait, FALSE, 30) != WAIT_TIMEOUT) break;
                continue;
            }
            const auto generation = state.generation.load() + 1;
            const auto name = link.workerName(generation);
            retry = now + 300;
            worker = launch(session, desktop, name, Role::capture, secure);
            if (worker) {
                state.session = session;
                state.desktop = desktop;
                state.worker = GetProcessId(worker.get());
                state.generation = generation;
            }
        }
        if (WaitForMultipleObjects(3, wait, FALSE, 60) != WAIT_TIMEOUT) break;
    }
    return ERROR_SUCCESS;
}

void WINAPI serviceMain(DWORD count, LPWSTR* args)
{
    const Handle stop(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
    stopEvent = stop.get();
    statusHandle = inputOnly ? RegisterServiceCtrlHandlerExW(inputService, inputControl, nullptr)
                             : RegisterServiceCtrlHandlerW(host::brokerName, control);
    if (!statusHandle) return;
    if (!stop || count != 2 || !host::validTicket(args[1])) {
        report(SERVICE_STOPPED, ERROR_INVALID_PARAMETER);
        return;
    }
    if (!report(SERVICE_RUNNING) && inputOnly) {
        report(SERVICE_STOPPED, GetLastError());
        return;
    }
    try {
        report(SERVICE_STOPPED, inputOnly ? serveInputRelay(args[1], stopEvent) : serve(args[1]));
    } catch (const std::exception&) {
        report(SERVICE_STOPPED, ERROR_GEN_FAILURE);
    }
}
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    int argc{};
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return ERROR_INVALID_PARAMETER;
    const std::unique_ptr<void, decltype(&LocalFree)> release(argv, LocalFree);
    if (argc == 3 && std::wstring_view(argv[1]) == L"--probe-video-hardware")
        return kivovik::DesktopVideo::probeHardware(QString::fromWCharArray(argv[2]).toStdString());
    if (argc == 3) {
        const std::wstring_view mode = argv[1];
        try {
            if (mode == L"--restore-display") return kivovik::sign_in::restoreDesktop(argv[2]);
            if (mode != L"--desktop" && mode != L"--sign-in") return ERROR_INVALID_PARAMETER;
            return kivovik::sign_in::runDesktopWorker(argv[2], mode == L"--desktop");
        } catch (const std::exception&) {
            return ERROR_GEN_FAILURE;
        }
    }
    inputOnly = argc == 2 && std::wstring_view(argv[1]) == L"--input-relay";
    if (argc != 1 && !inputOnly) return ERROR_INVALID_PARAMETER;
    SERVICE_TABLE_ENTRYW table[]{{const_cast<wchar_t*>(inputOnly ? inputService : host::brokerName), serviceMain}, {}};
    return StartServiceCtrlDispatcherW(table) ? 0 : int(GetLastError());
}
