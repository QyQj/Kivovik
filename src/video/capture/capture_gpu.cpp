module;
#include <windows.h>
#include <d3d11_4.h>
#include <winrt/base.h>

module kivovik.video:capture_gpu;
import std;

namespace kivovik {
class CaptureGpu {
public:
    explicit CaptureGpu(IDXGIAdapter* adapter = nullptr)
    {
        winrt::com_ptr<ID3D11Device> device;
        winrt::check_hresult(D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
            nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
            D3D11_SDK_VERSION, device.put(), nullptr, nullptr));
        device_ = device.as<ID3D11Device5>();
        winrt::com_ptr<ID3D11DeviceContext> context;
        device_->GetImmediateContext(context.put());
        context_ = context.as<ID3D11DeviceContext4>();
        multithread_ = context.as<ID3D11Multithread>();
        multithread_->SetMultithreadProtected(TRUE);
        winrt::check_hresult(device_->CreateFence(0, D3D11_FENCE_FLAG_NONE, __uuidof(ID3D11Fence), fence_.put_void()));
    }

    ID3D11Device5& device() const { return *device_.get(); }
    ID3D11DeviceContext4& context() const { return *context_.get(); }
    void lock() { multithread_->Enter(); }
    void unlock() { multithread_->Leave(); }

    // Caller holds the immediate-context lock.
    std::uint64_t markCompletion()
    {
        winrt::check_hresult(context_->Signal(fence_.get(), ++submitted_));
        return submitted_;
    }

    std::uint64_t signal()
    {
        const auto completion = markCompletion();
        context_->Flush();
        return completion;
    }

    // Each thread uses its own event. No context methods are called while waiting.
    void wait(std::uint64_t value) const
    {
        if (fence_->GetCompletedValue() < value) {
            thread_local winrt::handle event(CreateEventW(nullptr, FALSE, FALSE, nullptr));
            winrt::check_bool(static_cast<bool>(event));
            winrt::check_hresult(fence_->SetEventOnCompletion(value, event.get()));
            winrt::check_bool(WaitForSingleObject(event.get(), INFINITE) == WAIT_OBJECT_0);
        }
        if (fence_->GetCompletedValue() == std::numeric_limits<std::uint64_t>::max())
            winrt::check_hresult(device_->GetDeviceRemovedReason());
    }

private:
    winrt::com_ptr<ID3D11Device5> device_;
    winrt::com_ptr<ID3D11DeviceContext4> context_;
    winrt::com_ptr<ID3D11Multithread> multithread_;
    winrt::com_ptr<ID3D11Fence> fence_;
    std::uint64_t submitted_ = 0;
};
}
