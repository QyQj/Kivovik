module;
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <QScopeGuard>
extern "C" {
#include <libavcodec/avcodec.h>
}

module kivovik.video:cuda_d3d11;

import :ffmpeg;
import std;

namespace kivovik {
// Only the Windows x64 CUDA driver ABI is required. No CUDA runtime or toolkit is deployed.
class CudaD3d11 {
    using Address = std::uint64_t;
    using Handle = void*;
    using Module = std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)>;
    Module driver_{LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), FreeLibrary};

    template<class... Args>
    using DriverCall = int (WINAPI*)(Args...);

    template<class... Args>
    DriverCall<Args...> load(const char* name)
    {
        auto symbol = driver_ ? GetProcAddress(driver_.get(), name) : nullptr;
        if (!symbol) throw std::runtime_error(std::format("CUDA driver entry unavailable: {}", name));
        return reinterpret_cast<DriverCall<Args...>>(symbol);
    }

    static void require(int status, const char* operation)
    {
        if (status) throw std::runtime_error(std::format("{} failed (CUDA {})", operation, status));
    }

    DriverCall<Handle> push_ = load<Handle>("cuCtxPushCurrent_v2");
    DriverCall<Handle*> pop_ = load<Handle*>("cuCtxPopCurrent_v2");
    DriverCall<Handle*, int, Address> query_ = load<Handle*, int, Address>("cuPointerGetAttribute");
    DriverCall<Handle*, ID3D11Resource*, unsigned> register_ =
        load<Handle*, ID3D11Resource*, unsigned>("cuGraphicsD3D11RegisterResource");
    DriverCall<Handle> unregister_ = load<Handle>("cuGraphicsUnregisterResource");
    DriverCall<unsigned, Handle*, Handle> map_ = load<unsigned, Handle*, Handle>("cuGraphicsMapResources");
    DriverCall<unsigned, Handle*, Handle> unmap_ = load<unsigned, Handle*, Handle>("cuGraphicsUnmapResources");
    DriverCall<Address*, size_t*, Handle> pointer_ =
        load<Address*, size_t*, Handle>("cuGraphicsResourceGetMappedPointer_v2");
    DriverCall<Address, Address, size_t, Handle> copy_ =
        load<Address, Address, size_t, Handle>("cuMemcpyDtoDAsync_v2");

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> buffer_;
    Handle context_ = nullptr;
    Handle resource_ = nullptr;
    UINT capacity_ = 0;
    int ordinal_ = 0;

    void resize(UINT bytes)
    {
        if (resource_ && capacity_ == bytes) return;
        if (resource_) {
            require(unregister_(resource_), "Unregister CUDA display buffer");
            resource_ = nullptr;
        }
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = bytes;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        check(device_->CreateBuffer(&desc, nullptr, buffer_.ReleaseAndGetAddressOf()), "Allocate CUDA display buffer");
        require(register_(&resource_, buffer_.Get(), 0), "Register D3D11 buffer with CUDA");
        capacity_ = bytes;
    }

public:
    explicit CudaD3d11(ID3D11Device& device) : device_(&device)
    {
        Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        check(device.QueryInterface(IID_PPV_ARGS(&dxgi)), "Query display adapter");
        check(dxgi->GetAdapter(&adapter), "Get display adapter");
        require(load<unsigned>("cuInit")(0), "Initialize CUDA");
        require(load<int*, IDXGIAdapter*>("cuD3D11GetDevice")(&ordinal_, adapter.Get()), "Match NVDEC to D3D11");
    }
    ~CudaD3d11()
    {
        if (resource_ && !push_(context_)) {
            unregister_(resource_);
            Handle previous{};
            pop_(&previous);
        }
    }

    int ordinal() const { return ordinal_; }

    ID3D11Buffer& copyPlanes(const AVFrame& frame)
    {
        const int stride = frame.linesize[0];
        if (stride < frame.width || stride != frame.linesize[1] || stride != frame.linesize[2]
            || !frame.data[0] || !frame.data[1] || !frame.data[2])
            throw std::runtime_error("Invalid NVDEC YUV444P layout");
        const auto plane = static_cast<size_t>(stride) * frame.height;
        if (plane > UINT_MAX / 3) throw std::runtime_error("NVDEC frame is too large");
        // CU_POINTER_ATTRIBUTE_CONTEXT identifies the actual context used by FFmpeg's CUDA frame pool.
        constexpr int pointerContext = 1;
        if (!context_) require(query_(&context_, pointerContext, reinterpret_cast<Address>(frame.data[0])),
                               "Query NVDEC context");
        require(push_(context_), "Activate NVDEC context");
        const auto leave = qScopeGuard([&] { Handle previous{}; pop_(&previous); });
        resize(static_cast<UINT>(3 * plane));
        require(map_(1, &resource_, nullptr), "Map CUDA display buffer");
        auto unmap = qScopeGuard([&] { unmap_(1, &resource_, nullptr); });
        Address destination{};
        size_t bytes{};
        require(pointer_(&destination, &bytes, resource_), "Get CUDA display address");
        if (bytes < 3 * plane) throw std::runtime_error("Incomplete CUDA display buffer");
        for (int i = 0; i < 3; ++i)
            require(copy_(destination + i * plane, reinterpret_cast<Address>(frame.data[i]), plane, nullptr),
                    "Copy NVDEC plane to D3D11");
        // Unmapping orders the device copies before subsequent D3D11 shader reads.
        unmap.dismiss();
        require(unmap_(1, &resource_, nullptr), "Release CUDA display buffer");
        return *buffer_.Get();
    }
};
}
