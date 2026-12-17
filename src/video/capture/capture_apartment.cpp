module;
#include <windows.h>
#include <winrt/base.h>

module kivovik.video:capture_apartment;

namespace kivovik {

class CaptureApartment {
public:
    CaptureApartment() { winrt::init_apartment(); }
    CaptureApartment(const CaptureApartment&) = delete;
    CaptureApartment& operator=(const CaptureApartment&) = delete;

    static void keepWgcRuntimeLoaded()
    {
        // Free-threaded WGC callbacks can outlive Close() and the last apartment.
        // Retain only the already loaded system implementation, never the frame pool or device.
        HMODULE runtime{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, L"GraphicsCapture.dll", &runtime)
            && GetLastError() != ERROR_MOD_NOT_FOUND)
            winrt::throw_last_error();
    }

    ~CaptureApartment()
    {
        // Close the WGC objects first, then release their factories while the apartment is alive.
        winrt::clear_factory_cache();
        winrt::uninit_apartment();
    }
};
}
