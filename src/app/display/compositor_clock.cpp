module;
#include <windows.h>

module kivovik.desktop_presentation:compositor_clock;

import kivovik.session;
import std;

namespace kivovik {

// The compositor counts requests. Keep one successful request for the active window.
class CompositorClockBoost {
public:
    CompositorClockBoost() = default;
    CompositorClockBoost(const CompositorClockBoost&) = delete;
    CompositorClockBoost& operator=(const CompositorClockBoost&) = delete;

    ~CompositorClockBoost()
    {
        if (held()) release();
        if (library) FreeLibrary(library);
    }

    bool held() const { return !heldFor.empty(); }

    void setTarget(std::string_view traceId)
    {
        if (requestedFor == traceId) return;
        requestedFor = traceId;
        if (held()) release();
        if (held() || requestedFor.empty()) return;

        const auto result = request();
        if (result == S_OK) heldFor = requestedFor;
        recordCompositorBoost(requestedFor, true, result);
    }

private:
    using Boost = HRESULT(WINAPI*)(BOOL);
    HMODULE library = nullptr;
    Boost boost = nullptr;
    std::string requestedFor;
    std::string heldFor;

    HRESULT request()
    {
        if (!library) {
            library = LoadLibraryExW(L"dcomp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!library) return HRESULT_FROM_WIN32(GetLastError());
            boost = reinterpret_cast<Boost>(GetProcAddress(library, "DCompositionBoostCompositorClock"));
        }
        return boost ? boost(TRUE) : HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }

    void release()
    {
        const auto result = boost(FALSE);
        recordCompositorBoost(heldFor, false, result);
        // A failed release must not allow a second request to accumulate.
        if (result == S_OK) heldFor.clear();
    }
};
}
