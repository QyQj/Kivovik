#include <windows.h>
#include <QCoreApplication>
#include <QEventLoop>
#include <QTimer>

import std;
import kivovik.session;
import kivovik.settings;
import kivovik.sign_in;
import kivovik.startup;
import kivovik.host_ipc;

namespace {
using namespace kivovik;
using namespace std::chrono_literals;

SERVICE_STATUS_HANDLE handle{};
std::atomic<bool> stopping{};

void report(DWORD state, DWORD error = ERROR_SUCCESS)
{
    SERVICE_STATUS status{};
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = state;
    status.dwWin32ExitCode = error;
    if (state == SERVICE_RUNNING) status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    if (state == SERVICE_STOP_PENDING) status.dwWaitHint = 6000;
    SetServiceStatus(handle, &status);
}

void WINAPI control(DWORD code)
{
    if (code == SERVICE_CONTROL_STOP || code == SERVICE_CONTROL_SHUTDOWN) stopping.store(true);
}

DWORD listen()
{
    DWORD result = ERROR_SUCCESS;
    QEventLoop loop;
    Session host(L"default", {}, AuthorizationPolicy::listener);
    const bool local = sign_in::localConnectionsOnly();
    std::optional<Discovery> discovery;
    if (!local) discovery.emplace(host.computerName(), host.deviceId());

    bool published = false;
    QTimer retry;
    const auto bind = [&] {
        if (!host.status().listenEnabled && !host.setListening(true, sessionPort, local ? ListenScope::loopback : ListenScope::lan)) return;
        if (discovery && (!published || !discovery->takeError().empty())) published = discovery->publish(sessionPort);
        if (!discovery) retry.stop();
    };
    QObject::connect(&retry, &QTimer::timeout, bind);
    retry.start(3s);
    bind();

    QTimer monitor;
    bool draining = false;
    QObject::connect(&monitor, &QTimer::timeout, [&] {
        if (!draining) {
            const auto enabled = sign_in::bootStatus();
            if (!stopping.load() && enabled.value_or(false)) return host.update();
            // A failed permission check also stops access, but SCM must see the read error.
            if (!enabled) result = enabled.error();
            draining = true;
            retry.stop();
            if (!enabled.value_or(false) || !startup::upgradeRequested() || !host.prepareUpgrade())
                host.setListening(false);
        }
        if (host.status().state == SessionState::idle) loop.quit();
    });
    monitor.start(40ms);
    host.update();
    loop.exec();
    return result;
}

DWORD run()
{
    const auto enabled = sign_in::bootStatus();
    if (!enabled) return enabled.error();
    if (!*enabled) return ERROR_SUCCESS;
    int argc = 1;
    char program[] = "KivovikService";
    char* argv[]{program, nullptr};
    QCoreApplication app(argc, argv);
    configureUserData();
    QCoreApplication::setLibraryPaths({QCoreApplication::applicationDirPath()});
    const SessionRuntime runtime;
    const auto result = listen();
    report(SERVICE_STOP_PENDING);
    return result;
}

void WINAPI serviceMain(DWORD, LPWSTR*)
{
    handle = RegisterServiceCtrlHandlerW(host::serviceName, control);
    if (!handle) return;
    report(SERVICE_RUNNING);
    try {
        report(SERVICE_STOPPED, run());
    } catch (const std::exception&) {
        report(SERVICE_STOPPED, ERROR_GEN_FAILURE);
    }
}
}

int main(int argc, char** argv)
{
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (argc >= 2 && std::string_view(argv[1]) == "--host-settings")
        return kivovik::runHostSettings(argc, argv);
    SERVICE_TABLE_ENTRYW services[]{{const_cast<wchar_t*>(host::serviceName), serviceMain}, {}};
    return StartServiceCtrlDispatcherW(services) ? 0 : int(GetLastError());
}
