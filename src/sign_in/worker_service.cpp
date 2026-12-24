#include <windows.h>
#include <userenv.h>
#include <wtsapi32.h>
#include <shellapi.h>
#include <QCoreApplication>
#include <QScopeGuard>

import std;
import kivovik.host_ipc;
import kivovik.sign_in;
import kivovik.desktop_worker;
import kivovik.video;

namespace {
using namespace kivovik;
using namespace kivovik::sign_in;
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
SERVICE_STATUS_HANDLE statusHandle{};
HANDLE stopEvent{};

void report(DWORD state, DWORD error = ERROR_SUCCESS)
{
    SERVICE_STATUS status{};
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = state;
    status.dwWin32ExitCode = error;
    if (state == SERVICE_RUNNING) status.dwControlsAccepted = SERVICE_ACCEPT_STOP;
    SetServiceStatus(statusHandle, &status);
}

void WINAPI control(DWORD code)
{
    if (code == SERVICE_CONTROL_STOP) {
        report(SERVICE_STOP_PENDING);
        SetEvent(stopEvent);
    }
}

Handle desktopToken(DWORD session, bool user)
{
    HANDLE raw{};
    if (user) {
        if (!WTSQueryUserToken(session, &raw)) return {nullptr, CloseHandle};
        Handle token(raw, CloseHandle);
        if (!registeredUser(token.get())) return {nullptr, CloseHandle};
        return token;
    }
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

Handle launch(DWORD session, host::Desktop desktop, const std::wstring& ticket, bool display)
{
    const bool user = !display && desktop == host::Desktop::user;
    const auto token = desktopToken(session, user);
    if (!token) return {nullptr, CloseHandle};
    wchar_t path[MAX_PATH]{};
    const auto length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return {nullptr, CloseHandle};
    const auto directory = std::filesystem::path(path).parent_path();
    const auto program = directory / (display ? L"KivovikDisplay.exe" : L"KivovikWorker.exe");
    const auto mode = display ? L"--session" : user ? L"--desktop" : L"--sign-in";
    auto command = std::format(L"\"{}\" {} {}", program.native(), mode, ticket);
    STARTUPINFOW startup{sizeof(startup)};
    wchar_t login[] = L"WinSta0\\Winlogon";
    wchar_t normal[] = L"WinSta0\\Default";
    startup.lpDesktop = desktop == host::Desktop::user ? normal : login;
    PROCESS_INFORMATION child{};
    void* environment{};
    if (user && !CreateEnvironmentBlock(&environment, token.get(), FALSE)) return {nullptr, CloseHandle};
    const auto release = qScopeGuard([&] { if (environment) DestroyEnvironmentBlock(environment); });
    if (!CreateProcessAsUserW(token.get(), program.c_str(), command.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, environment, directory.c_str(), &startup, &child))
        return {nullptr, CloseHandle};
    CloseHandle(child.hThread);
    return {child.hProcess, CloseHandle};
}

void updateDisplay(host::ConnectionLink& link, Handle& display)
{
    using enum host::DisplayStatus;
    auto& state = link.state();
    auto& request = state.display;
    if (display && WaitForSingleObject(display.get(), 0) != WAIT_TIMEOUT) {
        display.reset();
        if (request.status == starting || request.status == running || request.status == restoring)
            request.status = failed;
    }
    if (display || request.status != requested) return;
    request.status = starting;
    if (request.release) {
        request.status = restored;
        return;
    }
    const auto session = state.session.load();
    if (session && validVirtualDisplay(request.size, request.mode))
        display = launch(session, state.desktop.load(), link.ticket(), true);
    if (!display) request.status = failed;
}

DWORD serve(std::wstring ticket)
{
    host::ConnectionLink link(std::move(ticket));
    auto& state = link.state();
    const Handle parent(OpenProcess(SYNCHRONIZE, FALSE, state.service), CloseHandle);
    const Handle stream(OpenProcess(SYNCHRONIZE, FALSE, state.stream), CloseHandle);
    if (!parent || !stream || !link.live() || !bootEnabled()) return ERROR_ACCESS_DENIED;
    const HANDLE wait[]{parent.get(), stream.get(), stopEvent};
    Handle worker(nullptr, CloseHandle), display(nullptr, CloseHandle);
    const auto stopWorker = [&] {
        state.worker = 0;
        state.desktop = host::Desktop::waiting;
        state.session = 0;
        ++state.generation;
        if (worker && WaitForSingleObject(worker.get(), 750) == WAIT_TIMEOUT)
            TerminateProcess(worker.get(), ERROR_CANCELLED);
        worker.reset();
    };
    const auto release = qScopeGuard([&] {
        state.closing = true;
        state.display.release = true;
        stopWorker();
        if (display) WaitForSingleObject(display.get(), 9000);
    });
    ULONGLONG retry{};
    while (!state.closing && WaitForMultipleObjects(3, wait, FALSE, 0) == WAIT_TIMEOUT && bootEnabled()) {
        const auto now = GetTickCount64();
        state.brokerTick = now;
        const auto session = bootTarget().value_or(0);
        const auto desktop = !session ? host::Desktop::waiting : stateOf(session) == SessionState::unlocked
            ? host::Desktop::user : host::Desktop::signIn;
        if (worker && (state.session != session || state.desktop != desktop
             || WaitForSingleObject(worker.get(), 0) != WAIT_TIMEOUT || state.restart == state.generation.load()))
            stopWorker();
        if (session && !worker && now >= retry) {
            const auto generation = state.generation.load() + 1;
            worker = launch(session, desktop, link.workerName(generation), false);
            retry = now + 300;
            if (worker) {
                state.session = session;
                state.desktop = desktop;
                state.worker = GetProcessId(worker.get());
                state.generation = generation;
            }
        }
        updateDisplay(link, display);
        if (WaitForMultipleObjects(3, wait, FALSE, 60) != WAIT_TIMEOUT) break;
    }
    return ERROR_SUCCESS;
}

void WINAPI serviceMain(DWORD count, LPWSTR* args)
{
    const Handle stop(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
    stopEvent = stop.get();
    statusHandle = RegisterServiceCtrlHandlerW(host::brokerName, control);
    if (!statusHandle) return;
    if (!stop || count != 2 || !host::validTicket(args[1])) {
        report(SERVICE_STOPPED, ERROR_INVALID_PARAMETER);
        return;
    }
    report(SERVICE_RUNNING);
    try {
        report(SERVICE_STOPPED, serve(args[1]));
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
        if (mode != L"--desktop" && mode != L"--sign-in") return ERROR_INVALID_PARAMETER;
        try {
            return kivovik::sign_in::runDesktopWorker(argv[2], mode == L"--desktop");
        } catch (const std::exception&) {
            return ERROR_GEN_FAILURE;
        }
    }
    if (argc != 1) return ERROR_INVALID_PARAMETER;
    SERVICE_TABLE_ENTRYW table[]{{const_cast<wchar_t*>(host::brokerName), serviceMain}, {}};
    return StartServiceCtrlDispatcherW(table) ? 0 : int(GetLastError());
}
