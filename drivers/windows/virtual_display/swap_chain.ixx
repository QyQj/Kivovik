// Adapted from VirtualDrivers/Virtual-Display-Driver 26.12.3 (MIT).
// Copyright (c) Microsoft Corporation and 2024 Virtual Display. See LICENSE.txt.
module;
#define NOMINMAX
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <wdf.h>
#include <IddCx.h>
#include <dxgi1_5.h>
#include <avrt.h>
#include <wrl/client.h>

export module kivovik.display_swap_chain;

namespace kivovik::display_driver {
namespace {
using Microsoft::WRL::ComPtr;

bool bindD3D12(IDDCX_SWAPCHAIN chain, IDXGIAdapter1* adapter, ID3D12CommandQueue** queue)
{
    ComPtr<ID3D12Device> device;
    if (FAILED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) return false;
    D3D12_COMMAND_QUEUE_DESC desc{};
    desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> created;
    if (FAILED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&created)))) return false;
    IDARG_IN_SWAPCHAINSETDEVICE2 input{};
    input.Type = IDDCX_SWAPCHAIN_DEVICE_TYPE_D3D12;
    input.Device.pD3d12Device = device.Get();
    if (FAILED(IddCxSwapChainSetDevice2(chain, &input))) return false;
    *queue = created.Detach();
    return true;
}

HRESULT acquire(IDDCX_SWAPCHAIN chain, ID3D12CommandQueue* queue)
{
    // Capture stays in the existing desktop worker. IddCx only needs the
    // acquired surface released before we acknowledge each presented frame.
    if (IDD_IS_FUNCTION_AVAILABLE(IddCxSwapChainReleaseAndAcquireBuffer2)) {
        IDARG_IN_RELEASEANDACQUIREBUFFER2 args{};
        args.Size = queue ? sizeof(args) : FIELD_OFFSET(IDARG_IN_RELEASEANDACQUIREBUFFER2, pD3D12CommandQueue);
        args.pD3D12CommandQueue = queue;
        IDARG_OUT_RELEASEANDACQUIREBUFFER2 buffer{};
        if (queue) buffer.MetaData.Size = sizeof(buffer.MetaData);
        const auto hr = IddCxSwapChainReleaseAndAcquireBuffer2(chain, &args, &buffer);
        if (SUCCEEDED(hr)) {
            if (buffer.MetaData.ValidFlags & IDDCX_METADATA2_VALID_FLAGS_D3D12_SURFACE)
                buffer.MetaData.pD3D12Surface->Release();
            else if (buffer.MetaData.pSurface)
                buffer.MetaData.pSurface->Release();
        }
        return hr;
    }
    IDARG_OUT_RELEASEANDACQUIREBUFFER buffer{};
    const auto hr = IddCxSwapChainReleaseAndAcquireBuffer(chain, &buffer);
    if (SUCCEEDED(hr) && buffer.MetaData.pSurface) buffer.MetaData.pSurface->Release();
    return hr;
}

struct SwapChain {
    IDARG_IN_SETSWAPCHAIN input;
    bool d3d12;
    HANDLE stop;
    HANDLE thread;

    void process()
    {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))
            || FAILED(factory->EnumAdapterByLuid(input.RenderAdapterLuid, IID_PPV_ARGS(&adapter)))) return;

        const auto chain = input.hSwapChain;
        ComPtr<ID3D12CommandQueue> queue;
        ComPtr<ID3D11Device> device;
        if (!d3d12 || !bindD3D12(chain, adapter.Get(), &queue)) {
            if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                    D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr))) return;
            ComPtr<IDXGIDevice> dxgi;
            if (FAILED(device.As(&dxgi))) return;
            IDARG_IN_SWAPCHAINSETDEVICE args{dxgi.Get()};
            if (FAILED(IddCxSwapChainSetDevice(chain, &args))) return;
        }

        const HANDLE events[]{stop, input.hNextSurfaceAvailable};
        while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
            const auto hr = acquire(chain, queue.Get());
            if (hr == E_PENDING) {
                if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) break;
            } else if (FAILED(hr) || FAILED(IddCxSwapChainFinishedProcessingFrame(chain))) {
                break;
            }
        }
    }

    static DWORD WINAPI run(void* parameter)
    {
        auto& self = *static_cast<SwapChain*>(parameter);
        DWORD index{};
        const auto task = AvSetMmThreadCharacteristicsW(L"Distribution", &index);
        self.process();
        WdfObjectDelete(self.input.hSwapChain);
        if (task) AvRevertMmThreadCharacteristics(task);
        return 0;
    }

    void release()
    {
        if (thread) {
            SetEvent(stop);
            WaitForSingleObject(thread, INFINITE);
            CloseHandle(thread);
            thread = nullptr;
        }
        if (stop) {
            CloseHandle(stop);
            stop = nullptr;
        }
    }
};

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(SwapChain, swapChain)

NTSTATUS NTAPI assign(IDDCX_MONITOR monitor, const IDARG_IN_SETSWAPCHAIN* input)
{
    auto& worker = *swapChain(monitor);
    worker.release();
    worker.input = *input;
    worker.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (worker.stop) {
        worker.thread = CreateThread(nullptr, 0, SwapChain::run, &worker, 0, nullptr);
        if (worker.thread) return STATUS_SUCCESS;
        worker.release();
    }
    return STATUS_GRAPHICS_INDIRECT_DISPLAY_ABANDON_SWAPCHAIN;
}

NTSTATUS NTAPI unassign(IDDCX_MONITOR monitor)
{
    swapChain(monitor)->release();
    return STATUS_SUCCESS;
}
}

export void configureSwapChains(IDD_CX_CLIENT_CONFIG& config)
{
    config.EvtIddCxMonitorAssignSwapChain = assign;
    config.EvtIddCxMonitorUnassignSwapChain = unassign;
}

export void configureMonitor(IDDCX_MONITOR monitor, bool d3d12)
{
    swapChain(monitor)->d3d12 = d3d12 && IDD_IS_FUNCTION_AVAILABLE(IddCxSwapChainSetDevice2)
        && IDD_IS_FUNCTION_AVAILABLE(IddCxSwapChainReleaseAndAcquireBuffer2);
}

export void monitorAttributes(WDF_OBJECT_ATTRIBUTES& attributes)
{
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, SwapChain);
    attributes.EvtCleanupCallback = [](WDFOBJECT object) { swapChain(object)->release(); };
}
}
