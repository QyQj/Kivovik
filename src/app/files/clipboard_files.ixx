module;
#include <windows.h>
#include <shellapi.h>

export module kivovik.clipboard_files;

import std;

export namespace kivovik {
std::vector<std::wstring> filePaths(void* handle)
{
    const auto drop = static_cast<HDROP>(handle);
    const auto count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
    if (count == 0 || count > 50000) return {};
    std::vector<std::wstring> paths;
    unsigned chars = 0;
    for (unsigned i = 0; i < count; ++i) {
        const auto size = DragQueryFileW(drop, i, nullptr, 0);
        if (size < 3 || size > 32767 || (chars += size) > 8 * 1024 * 1024) return {};
        std::wstring path(size + 1, 0);
        if (DragQueryFileW(drop, i, path.data(), size + 1) != size) return {};
        path.resize(size);
        paths.push_back(std::move(path));
    }
    return paths;
}

std::vector<std::wstring> clipboardFiles()
{
    if (!OpenClipboard(nullptr)) return {};
    const auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
    auto paths = drop ? filePaths(drop) : std::vector<std::wstring>{};
    CloseClipboard();
    return paths;
}

}
