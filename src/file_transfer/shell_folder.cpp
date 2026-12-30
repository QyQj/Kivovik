module;
#include <windows.h>
#include <shlobj.h>
#include <exdisp.h>
#include <shlguid.h>
#include <wrl/client.h>

module kivovik.shell_folder;

import std;
import kivovik.desktop_geometry;

namespace kivovik::files {
namespace {
using Microsoft::WRL::ComPtr;

bool isClass(HWND window, std::wstring_view name)
{
    wchar_t value[64]{};
    return GetClassNameW(window, value, 64) && name == value;
}

bool desktop(HWND window)
{
    return (isClass(window, L"Progman") || isClass(window, L"WorkerW"))
        && FindWindowExW(window, nullptr, L"SHELLDLL_DefView", nullptr);
}

std::wstring explorerDirectory(HWND target, HWND expected)
{
    ComPtr<IShellWindows> windows;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&windows)))) return {};
    long count = 0;
    if (FAILED(windows->get_Count(&count))) return {};
    for (long index = 0; index < count; ++index) {
        VARIANT item{};
        item.vt = VT_I4;
        item.lVal = index;
        ComPtr<IDispatch> dispatch;
        ComPtr<IWebBrowserApp> browser;
        SHANDLE_PTR handle = 0;
        if (windows->Item(item, &dispatch) != S_OK || !dispatch || FAILED(dispatch.As(&browser))
            || FAILED(browser->get_HWND(&handle)) || reinterpret_cast<HWND>(handle) != target) continue;

        // Windows 11 tabs share the top-level HWND. Match the visible view only.
        ComPtr<IServiceProvider> services;
        ComPtr<IShellBrowser> shell;
        ComPtr<IShellView> view;
        HWND child = nullptr;
        if (FAILED(browser.As(&services))
            || FAILED(services->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&shell)))
            || FAILED(shell->QueryActiveShellView(&view)) || !view
            || FAILED(view->GetWindow(&child)) || child != expected || !IsWindowVisible(child) || !IsChild(target, child)) continue;
        ComPtr<IFolderView> folder;
        ComPtr<IPersistFolder2> current;
        PIDLIST_ABSOLUTE id = nullptr;
        if (FAILED(view.As(&folder)) || FAILED(folder->GetFolder(IID_PPV_ARGS(&current)))
            || current->GetCurFolder(&id) != S_OK || !id) continue;
        std::unique_ptr<ITEMIDLIST, decltype(&CoTaskMemFree)> release(id, CoTaskMemFree);
        PWSTR path = nullptr;
        if (FAILED(SHGetNameFromIDList(id, SIGDN_FILESYSPATH, &path))) continue;
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> freePath(path, CoTaskMemFree);
        if (!IsWindowVisible(child) || !IsChild(target, child)) return {};
        return path;
    }
    return {};
}

HWND visibleView(HWND window)
{
    if (!window || IsIconic(window)) return nullptr;
    if (!desktop(window) && !isClass(window, L"CabinetWClass") && !isClass(window, L"ExploreWClass")) return 0;
    HWND visible = nullptr;
    EnumChildWindows(window, [](HWND child, LPARAM data) -> BOOL {
        if (!IsWindowVisible(child) || !isClass(child, L"SHELLDLL_DefView")) return TRUE;
        auto& view = *reinterpret_cast<HWND*>(data);
        if (view) {
            view = nullptr; // Ambiguous during a tab or folder transition.
            return FALSE;
        }
        view = child;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&visible));
    return visible;
}
}

std::uintptr_t shellViewAt(int screenX, int screenY)
{
    const auto hit = WindowFromPoint({screenX, screenY});
    const auto view = visibleView(GetAncestor(hit, GA_ROOT));
    if (!view || (hit != view && !IsChild(view, hit))) return 0;
    return reinterpret_cast<std::uintptr_t>(view);
}

std::uintptr_t shellView(int x, int y)
{
    if (x < 0 || y < 0) return reinterpret_cast<std::uintptr_t>(visibleView(GetForegroundWindow()));
    const auto layout = desktopGeometry();
    const auto p = layout ? layout->point(x, y) : std::nullopt;
    return p ? shellViewAt(p->x, p->y) : 0;
}

std::wstring shellDirectory(std::uintptr_t view)
{
    const auto child = reinterpret_cast<HWND>(view);
    if (!child || !IsWindowVisible(child) || !isClass(child, L"SHELLDLL_DefView")) return {};
    const auto target = GetAncestor(child, GA_ROOT);
    if (!target) return {};
    const auto result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(result) && result != RPC_E_CHANGED_MODE) return {};
    const auto uninitialize = [result](void*) { if (SUCCEEDED(result)) CoUninitialize(); };
    std::unique_ptr<void, decltype(uninitialize)> scope(target, uninitialize);
    if (!IsWindowVisible(target) || IsIconic(target)) return {};
    if (!desktop(target)) return explorerDirectory(target, child);
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Desktop, KF_FLAG_DEFAULT, nullptr, &path))) return {};
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> freePath(path, CoTaskMemFree);
    return path;
}
}