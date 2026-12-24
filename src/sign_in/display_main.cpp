#include <windows.h>
#include <shellapi.h>
#include <QCoreApplication>

import std;
import kivovik.session_display;

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    int count = 1;
    char name[] = "KivovikDisplay";
    char* arguments[]{name, nullptr};
    QCoreApplication app(count, arguments);
    QCoreApplication::setLibraryPaths({QCoreApplication::applicationDirPath()});
    int argc{};
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const std::unique_ptr<void, decltype(&LocalFree)> release(argv, LocalFree);
    if (!argv || argc != 3 || std::wstring_view(argv[1]) != L"--session") return ERROR_INVALID_PARAMETER;
    try {
        return kivovik::sign_in::holdSessionDisplay(argv[2]);
    } catch (const std::exception&) {
        return ERROR_GEN_FAILURE;
    }
}
