module;
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

export module kivovik.session:cursor_output;
import std;

namespace kivovik {
using Microsoft::WRL::ComPtr;
using CursorClock = std::chrono::steady_clock;

namespace {
HRESULT openOutput(HMONITOR monitor, ComPtr<IDXGIAdapter1>& adapter, ComPtr<IDXGIOutput>& output)
{
    ComPtr<IDXGIFactory1> factory;
    auto hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) return hr;
    for (UINT i = 0; ; ++i) {
        hr = factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf());
        if (FAILED(hr)) return hr;
        for (UINT j = 0; ; ++j) {
            ComPtr<IDXGIOutput> candidate;
            hr = adapter->EnumOutputs(j, &candidate);
            if (FAILED(hr)) break;
            DXGI_OUTPUT_DESC desc{};
            if (SUCCEEDED(candidate->GetDesc(&desc)) && desc.Monitor == monitor) {
                output = std::move(candidate);
                return S_OK;
            }
        }
    }
}

HRESULT duplicate(IDXGIAdapter1* adapter, IDXGIOutput* output, ComPtr<IDXGIOutputDuplication>& duplication)
{
    ComPtr<IDXGIOutput1> source;
    auto hr = output->QueryInterface(IID_PPV_ARGS(&source));
    if (FAILED(hr)) return hr;
    ComPtr<ID3D11Device> device;
    hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                           nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);
    if (FAILED(hr)) return hr;
    return source->DuplicateOutput(device.Get(), &duplication);
}
}

export class CursorOutput {
public:
    explicit CursorOutput(HMONITOR monitor)
    {
        outputResult = openOutput(monitor, adapter, output);
        dxgiResult = outputResult;
    }

    ~CursorOutput()
    {
        if (ownsFrame) duplication->ReleaseFrame();
    }

    std::int64_t wait(bool useDuplication)
    {
        reopened = false;
        if (useDuplication && output && !duplication && CursorClock::now() >= retry) {
            dxgiResult = duplicate(adapter.Get(), output.Get(), duplication);
            retry = CursorClock::now() + std::chrono::seconds(5);
            reopened = true;
        }
        if (output && SUCCEEDED(outputResult)) {
            outputResult = output->WaitForVBlank();
            const auto now = CursorClock::now();
            // Some virtual outputs return success without waiting. Avoid a busy polling loop.
            if (now - lastWake < std::chrono::microseconds(500)) {
                if (++earlyWakes == 4) outputResult = DXGI_ERROR_UNSUPPORTED;
            } else {
                earlyWakes = 0;
            }
            lastWake = now;
        }
        if (FAILED(outputResult)) std::this_thread::sleep_for(std::chrono::milliseconds(8));
        LARGE_INTEGER stamp;
        QueryPerformanceCounter(&stamp);
        return stamp.QuadPart;
    }

    std::optional<DXGI_OUTDUPL_FRAME_INFO> pointerUpdate()
    {
        if (!duplication) return {};
        // Keep ownership during the vblank wait to avoid extra desktop copies by DXGI.
        if (std::exchange(ownsFrame, false)) dxgiResult = duplication->ReleaseFrame();
        if (SUCCEEDED(dxgiResult)) {
            DXGI_OUTDUPL_FRAME_INFO frame{};
            ComPtr<IDXGIResource> resource;
            dxgiResult = duplication->AcquireNextFrame(0, &frame, &resource);
            if (dxgiResult == DXGI_ERROR_WAIT_TIMEOUT) {
                dxgiResult = S_OK;
                return {};
            }
            if (SUCCEEDED(dxgiResult)) {
                ownsFrame = true;
                if (frame.LastMouseUpdateTime.QuadPart) return frame;
                return {};
            }
        }
        duplication.Reset();
        retry = CursorClock::now() + std::chrono::seconds(5);
        return {};
    }

    HRESULT outputResult = S_OK;
    HRESULT dxgiResult = S_OK;
    bool reopened = false;

private:
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> output;
    ComPtr<IDXGIOutputDuplication> duplication;
    CursorClock::time_point retry{}, lastWake{};
    int earlyWakes = 0;
    bool ownsFrame = false;
};
}
