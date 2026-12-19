module;
#include <windows.h>
#include <objbase.h>

module kivovik.audio:apartment;

import std;

namespace kivovik::audio {
class AudioApartment {
public:
    AudioApartment()
    {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(hr)) throw std::runtime_error(std::format("Audio COM initialization failed: {:#x}", unsigned(hr)));
    }
    ~AudioApartment() { CoUninitialize(); }
    AudioApartment(const AudioApartment&) = delete;
    AudioApartment& operator=(const AudioApartment&) = delete;
};
}
