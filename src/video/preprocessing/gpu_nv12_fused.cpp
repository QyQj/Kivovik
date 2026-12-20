module;
#include <d3d11_4.h>
#include "shaders/desktopNv12.inc"
#include "shaders/desktopRgb.inc"
#include <winrt/base.h>

module kivovik.video:gpu_nv12_fused;
import std;
import :capture_gpu;
import :surface_pool;

namespace kivovik {
enum class FusedCursorMode : UINT { none, premultiplied, straightAlpha, monochrome, maskedColor };
struct FusedCursor {
    winrt::com_ptr<ID3D11ShaderResourceView> view;
    int x = 0;
    int y = 0;
    UINT width = 0;
    UINT height = 0;
    FusedCursorMode mode = FusedCursorMode::none;
};

class GpuNv12Fused {
public:
    static void checkPlanarSupport(CaptureGpu& gpu)
    {
        UINT support = 0;
        PreprocessedSurface sample;
        auto& device = gpu.device();
        if (FAILED(device.CheckFormatSupport(DXGI_FORMAT_NV12, &support))
            || !(support & D3D11_FORMAT_SUPPORT_TEXTURE2D)
            || FAILED(SurfacePool::createSurface(device, {16, 16}, sample))) {
            throw FusedPreprocessUnavailable("D3D11 single-pass NV12 planar SRV/UAV writes are unavailable");
        }
        {
            std::scoped_lock lock(gpu);
            auto& context = gpu.context();
            ID3D11UnorderedAccessView* planes[]{sample.uavs[0].get(), sample.uavs[1].get()};
            context.CSSetUnorderedAccessViews(0, 2, planes, nullptr);
            winrt::com_ptr<ID3D11UnorderedAccessView> boundY, boundUv;
            ID3D11UnorderedAccessView* bound[2]{};
            context.CSGetUnorderedAccessViews(0, 2, bound);
            boundY.attach(bound[0]);
            boundUv.attach(bound[1]);
            ID3D11UnorderedAccessView* clear[2]{};
            context.CSSetUnorderedAccessViews(0, 2, clear, nullptr);
            if (!boundY || !boundUv)
                throw FusedPreprocessUnavailable("D3D11 cannot bind both NV12 output planes in one dispatch");
        }
    }

    explicit GpuNv12Fused(CaptureGpu& gpu, bool fullChroma = false, bool regional = false)
        : comparisonMode_(regional ? 2u : 1u)
    {
        if (!fullChroma) checkPlanarSupport(gpu);
        auto& device = gpu.device();
        const auto code = fullChroma ? std::span<const BYTE>{desktopRgb} : std::span<const BYTE>{desktopNv12};
        winrt::check_hresult(device.CreateComputeShader(code.data(), code.size(), nullptr, shader_.put()));
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = sizeof(Constants);
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        winrt::check_hresult(device.CreateBuffer(&desc, nullptr, constants_.put()));
    }

    // Called with the immediate context locked. Only source and cursor views are transient.
    void dispatch(CaptureGpu& gpu, ID3D11ShaderResourceView& source, DisplayResolution sourceSize,
        DisplayResolution size, const FusedCursor& cursor, const PreprocessedSurface& output,
        const PreprocessedSurface* previous, ID3D11UnorderedAccessView* dirty, bool clearBeforeAccum)
    {
        auto& context = gpu.context();
        if (clearBeforeAccum) {
            constexpr UINT zeros[4]{};
            context.ClearUnorderedAccessViewUint(dirty, zeros);
        }
        const Constants constants{sourceSize, size, cursor.x, cursor.y, cursor.width, cursor.height,
            cursor.mode, previous ? comparisonMode_ : 0u};
        ID3D11ShaderResourceView* inputs[]{&source, cursor.view.get(),
            previous ? previous->srvs[0].get() : nullptr, previous ? previous->srvs[1].get() : nullptr};
        ID3D11UnorderedAccessView* outputs[]{output.uavs[0].get(), output.uavs[1].get(), dirty};
        ID3D11Buffer* buffer = constants_.get();
        context.UpdateSubresource(buffer, 0, nullptr, &constants, 0, 0);
        context.CSSetShader(shader_.get(), nullptr, 0);
        context.CSSetConstantBuffers(0, 1, &buffer);
        context.CSSetShaderResources(0, 4, inputs);
        context.CSSetUnorderedAccessViews(0, 3, outputs, nullptr);
        context.Dispatch((size.width + 15) / 16, (size.height + 15) / 16, 1);
        ID3D11UnorderedAccessView* emptyOutputs[3]{};
        ID3D11ShaderResourceView* emptyInputs[4]{};
        context.CSSetUnorderedAccessViews(0, 3, emptyOutputs, nullptr);
        context.CSSetShaderResources(0, 4, emptyInputs);
        context.CSSetShader(nullptr, nullptr, 0);
        buffer = nullptr;
        context.CSSetConstantBuffers(0, 1, &buffer);
    }

private:
    const UINT comparisonMode_;
    struct Constants {
        DisplayResolution sourceSize, outputSize;
        int cursorX, cursorY;
        UINT cursorWidth, cursorHeight;
        FusedCursorMode cursorMode;
        UINT enableRoi;
        UINT padding[2]{};
    };
    static_assert(sizeof(Constants) == 48);

    winrt::com_ptr<ID3D11ComputeShader> shader_;
    winrt::com_ptr<ID3D11Buffer> constants_;
};
}
