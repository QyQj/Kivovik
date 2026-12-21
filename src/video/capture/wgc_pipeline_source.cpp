module;
#include <windows.h>
#include <d3d11_4.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

module kivovik.video:wgc_pipeline_source;
import std;
import kivovik.video;
import :capture_gpu;
import :capture_source;
import :capture_apartment;

namespace kivovik {
class WgcPipelineSource {
public:
    WgcPipelineSource(CaptureGpu& gpu, HMONITOR monitor, bool localCursor, std::shared_ptr<winrt::handle> wake)
        : gpu_(gpu)
    {
        using namespace winrt::Windows::Graphics::Capture;
        if (!GraphicsCaptureSession::IsSupported()) throw std::runtime_error("Windows Graphics Capture is unavailable");
        const auto factory = winrt::get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        GraphicsCaptureItem item{nullptr};
        winrt::check_hresult(factory->CreateForMonitor(monitor, winrt::guid_of<GraphicsCaptureItem>(), winrt::put_abi(item)));
        winrt::com_ptr<::IInspectable> inspectable;
        winrt::com_ptr<IDXGIDevice> dxgi;
        winrt::check_hresult(gpu.device().QueryInterface(__uuidof(IDXGIDevice), dxgi.put_void()));
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(), inspectable.put()));
        device_ = inspectable.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();
        size_ = item.Size();
        if (!validVideoSize(size_.Width, size_.Height))
            throw std::runtime_error("The monitor size is outside the supported video dimensions");
        pool_ = Direct3D11CaptureFramePool::CreateFreeThreaded(device_, pixelFormat, bufferCount, size_);
        session_ = pool_.CreateCaptureSession(item);
        if (auto cursor = session_.try_as<IGraphicsCaptureSession2>())
            cursor.IsCursorCaptureEnabled(!localCursor);
        else if (localCursor)
            throw std::runtime_error("Windows Graphics Capture cannot exclude the cursor on this system");
        arrival_ = pool_.FrameArrived(winrt::auto_revoke, [wake = std::move(wake)](auto&&, auto&&) noexcept {
            SetEvent(wake->get());
        });
        session_.StartCapture();
        CaptureApartment::keepWgcRuntimeLoaded();
    }

    ~WgcPipelineSource()
    {
        arrival_.revoke();
        close(session_);
        close(lastWgcFrame_);
        close(pool_);
    }

    std::optional<CaptureSourceFrame> acquire(std::uint64_t previousFence)
    {
        auto frame = pool_.TryGetNextFrame();
        if (!frame) return {};
        bool replaced = false;
        for (int i = 1; i < bufferCount; ++i) {
            auto newer = pool_.TryGetNextFrame();
            if (!newer) break;
            frame = std::move(newer);
            replaced = true;
        }

        // Keep the old frame alive until the GPU stops sampling its pool buffer.
        gpu_.wait(previousFence);
        close(lastWgcFrame_);
        lastWgcFrame_ = std::move(frame);
        const auto size = lastWgcFrame_.ContentSize();
        if (size.Width != size_.Width || size.Height != size_.Height) {
            if (!validVideoSize(size.Width, size.Height))
                throw std::runtime_error("WGC desktop dimensions are outside the supported video sizes");
            size_ = size;
            close(lastWgcFrame_);
            pool_.Recreate(device_, pixelFormat, bufferCount, size_);
            return {};
        }
        sourceTime_.reset();
        if (!replaced) sourceTime_ = std::chrono::duration_cast<std::chrono::microseconds>(lastWgcFrame_.SystemRelativeTime());
        const auto surface = lastWgcFrame_.Surface()
            .as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        winrt::com_ptr<ID3D11Texture2D> texture;
        winrt::check_hresult(surface->GetInterface(__uuidof(ID3D11Texture2D), texture.put_void()));
        return CaptureSourceFrame{std::move(texture), {size_.Width, size_.Height}};
    }

    std::optional<std::chrono::microseconds> sourceTime() const { return sourceTime_; }
    bool ownsFrame() const { return static_cast<bool>(lastWgcFrame_); }

private:
    static void close(auto& resource) noexcept
    {
        if (const auto closable = resource.template try_as<ABI::Windows::Foundation::IClosable>())
            closable->Close();
        resource = nullptr;
    }

    static constexpr auto pixelFormat = winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized;
    static constexpr int bufferCount = 3;

    CaptureGpu& gpu_;
    std::optional<std::chrono::microseconds> sourceTime_;
    winrt::Windows::Graphics::SizeInt32 size_{};
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice device_{nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool pool_{nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession session_{nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::FrameArrived_revoker arrival_;
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame lastWgcFrame_{nullptr};
};
}
