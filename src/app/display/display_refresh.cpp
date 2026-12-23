module;
#include <windows.h>
#include <QLoggingCategory>
#include <QScopeGuard>
#include <QSurfaceFormat>

module kivovik.display_refresh;

import kivovik.amd_sync;
import kivovik.session;

namespace kivovik {
namespace {
HRESULT disableVBlankVirtualization()
{
    // The export is absent on older versions of Windows.
    const auto dxgi = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dxgi) return HRESULT_FROM_WIN32(GetLastError());
    const auto release = qScopeGuard([dxgi] { FreeLibrary(dxgi); });
    using Disable = HRESULT(WINAPI*)();
    const auto disable = reinterpret_cast<Disable>(GetProcAddress(dxgi, "DXGIDisableVBlankVirtualization"));
    if (!disable) return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    return disable();
}
}

DisplayRefresh configureDisplayRefresh()
{
    const auto result = disableVBlankVirtualization();
    if (FAILED(result)) qWarning("DXGIDisableVBlankVirtualization failed (0x%08X)", unsigned(result));

    // Qt Quick's NoVSync path can opt into DXGI tearing and variable refresh.
    qunsetenv("QSG_NO_VSYNC");
    auto format = QSurfaceFormat::defaultFormat();
    format.setSwapInterval(1);
    QSurfaceFormat::setDefaultFormat(format);
    return {result, format.swapInterval(), amd_sync::configure()};
}
}
