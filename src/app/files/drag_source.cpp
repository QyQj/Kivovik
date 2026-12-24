module;
#include <windows.h>
#include <ole2.h>
#include <wrl/implements.h>
#include <QScopeGuard>

module kivovik.clipboard_sync:drag_source;

import std;
import kivovik.clipboard_files;

namespace kivovik {
using namespace Microsoft::WRL;

// The remote Explorer still owns the drag. Never report a successful Windows move or drop.
class DragSource final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IDropTarget> {
public:
    std::optional<std::vector<std::wstring>> selection;

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keys, POINTL, DWORD* effect) override
    {
        const bool copy = *effect & DROPEFFECT_COPY;
        *effect = DROPEFFECT_NONE;
        if (selection) return S_OK;
        std::vector<std::wstring> paths;
        const auto publish = qScopeGuard([&] { selection = std::move(paths); });
        if (!copy || !(keys & MK_LBUTTON) || !data) return S_OK;
        FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medium{};
        if (SUCCEEDED(data->GetData(&format, &medium))) {
            const auto release = qScopeGuard([&] { ReleaseStgMedium(&medium); });
            if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal)
                paths = filePaths(medium.hGlobal);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override
    {
        *effect = DROPEFFECT_NONE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override { return S_OK; }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject*, DWORD, POINTL, DWORD* effect) override
    {
        *effect = DROPEFFECT_NONE;
        return S_OK;
    }
};
}
