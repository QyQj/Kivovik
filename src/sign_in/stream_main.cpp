#include <windows.h>
#include <shellapi.h>
#include <QCoreApplication>
#include <QTimer>

import std;
import kivovik.host_ipc;
import kivovik.session;
import kivovik.settings;

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    using namespace kivovik;
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    int argc{};
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const std::unique_ptr<void, decltype(&LocalFree)> release(argv, LocalFree);
    if (!argv || argc != 3 || std::wstring_view(argv[1]) != L"--session" || !host::validTicket(argv[2]))
        return ERROR_INVALID_PARAMETER;
    try {
        int count = 1;
        char program[] = "KivovikStream";
        char* arguments[]{program, nullptr};
        QCoreApplication app(count, arguments);
        configureUserData();
        QCoreApplication::setLibraryPaths({QCoreApplication::applicationDirPath()});
        const SessionRuntime runtime;
        SessionService stream(AuthorizationPolicy::stream, argv[2]);
        QTimer monitor;
        QObject::connect(&monitor, &QTimer::timeout, [&] {
            if (stream.snapshot(false).status.state == SessionState::idle) app.quit();
        });
        monitor.start(100);
        return app.exec();
    } catch (const std::exception&) {
        return ERROR_GEN_FAILURE;
    }
}
