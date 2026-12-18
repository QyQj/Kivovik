module;
#include <d3d11_4.h>
#include <d3dcompiler.h>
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

    explicit GpuNv12Fused(CaptureGpu& gpu, bool fullChroma = false)
    {
        if (!fullChroma) checkPlanarSupport(gpu);
        auto& device = gpu.device();
        const D3D_SHADER_MACRO rgb[]{{"FULL_CHROMA", "1"}, {nullptr, nullptr}};
        winrt::com_ptr<ID3DBlob> code, errors;
        const auto hr = D3DCompile(source_, sizeof(source_) - 1, "Desktop preprocessing", fullChroma ? rgb : nullptr, nullptr,
            "convert", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(), errors.put());
        if (FAILED(hr) && errors)
            throw std::runtime_error(static_cast<const char*>(errors->GetBufferPointer()));
        winrt::check_hresult(hr);
        winrt::check_hresult(device.CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(),
            nullptr, shader_.put()));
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
            cursor.mode, previous ? 1u : 0u};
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

    static constexpr char source_[] = R"hlsl(
Texture2D<float4> desktop : register(t0);
Texture2D<float4> pointer : register(t1);
#ifdef FULL_CHROMA
Texture2D<float4> previousRgb : register(t2);
RWTexture2D<float4> outputRgb : register(u0);
#else
Texture2D<float> previousY : register(t2);
Texture2D<float2> previousUv : register(t3);
RWTexture2D<float> outputY : register(u0);
RWTexture2D<float2> outputUv : register(u1);
#endif
RWByteAddressBuffer dirtyBlocks : register(u2);

cbuffer Parameters : register(b0) {
    int2 sourceSize;
    int2 outputSize;
    int2 cursorOrigin;
    int2 cursorSize;
    uint cursorMode;
    uint enableRoi;
};

groupshared float3 ldsRgb[16][17];
groupshared uint blockChanged;

float3 readSource(int2 p)
{
    p = clamp(p, int2(0, 0), sourceSize - 1);
    float3 bg = desktop.Load(int3(p, 0)).rgb;
    int2 q = p - cursorOrigin;
    if (cursorMode == 0 || any(q < 0) || any(q >= cursorSize)) return bg;
    float4 fg = pointer.Load(int3(q, 0));
    if (cursorMode == 1) return saturate(fg.rgb + bg * (1.0 - fg.a));
    if (cursorMode == 2) return lerp(bg, fg.rgb, fg.a);
    if (cursorMode == 3) {
        float3 masked = fg.r >= 0.5 ? bg : float3(0, 0, 0);
        return fg.g >= 0.5 ? 1.0 - masked : masked;
    }
    if (fg.a < 0.5) return fg.rgb;
    return float3(uint3(round(bg * 255.0)) ^ uint3(round(fg.rgb * 255.0))) / 255.0;
}

float3 sampleRgb(int2 p)
{
    p = clamp(p, int2(0, 0), outputSize - 1);
    if (all(outputSize == sourceSize)) return readSource(p);
    float2 uv = (float2(p) + 0.5) * float2(sourceSize) / float2(outputSize) - 0.5;
    int2 lo = int2(floor(uv));
    float2 f = frac(uv);
    return lerp(lerp(readSource(lo), readSource(lo + int2(1, 0)), f.x),
        lerp(readSource(lo + int2(0, 1)), readSource(lo + int2(1, 1)), f.x), f.y);
}

#ifdef FULL_CHROMA
// Keep full-resolution RGB for native HEVC or paired subframe packing.
[numthreads(16, 16, 1)]
void convert(uint3 group : SV_GroupID, uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex)
{
    if (index == 0) blockChanged = 0;
    GroupMemoryBarrierWithGroupSync();
    if (all(int2(id.xy) < outputSize)) {
        float3 rgb = sampleRgb(int2(id.xy));
        outputRgb[id.xy] = float4(rgb, 1);
        if (enableRoi && any(abs(previousRgb.Load(int3(id.xy, 0)).rgb - rgb) > 0.5 / 255.0))
            InterlockedOr(blockChanged, 1);
    }
#else
float luma(float3 rgb)
{
    return dot(rgb, float3(0.2126, 0.7152, 0.0722));
}

bool writeY(int2 p, float3 rgb)
{
    float y = round(16.0 + 219.0 * luma(rgb));
    outputY[p] = y / 255.0;
    return enableRoi && abs(y - previousY.Load(int3(p, 0)) * 255.0) > 0.5;
}

[numthreads(8, 8, 1)]
void convert(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    int2 tile = int2(group.xy) * 16;
    int2 offset = int2(thread.xy) * 2;
    int2 p = tile + offset;
    int x = offset.x + 1;
    int y = offset.y;
    ldsRgb[y][x] = sampleRgb(p);
    ldsRgb[y][x + 1] = sampleRgb(p + int2(1, 0));
    ldsRgb[y + 1][x] = sampleRgb(p + int2(0, 1));
    ldsRgb[y + 1][x + 1] = sampleRgb(p + int2(1, 1));
    if (x == 1) {
        ldsRgb[y][0] = sampleRgb(p + int2(-1, 0));
        ldsRgb[y + 1][0] = sampleRgb(p + int2(-1, 1));
    }
    if (index == 0) blockChanged = 0;
    GroupMemoryBarrierWithGroupSync();

    if (all(p < outputSize)) {
        bool changed = writeY(p, ldsRgb[y][x]);
        changed = writeY(p + int2(1, 0), ldsRgb[y][x + 1]) || changed;
        changed = writeY(p + int2(0, 1), ldsRgb[y + 1][x]) || changed;
        changed = writeY(p + int2(1, 1), ldsRgb[y + 1][x + 1]) || changed;

        float3 rgb = (ldsRgb[y][x - 1] + 2.0 * ldsRgb[y][x] + ldsRgb[y][x + 1]
            + ldsRgb[y + 1][x - 1] + 2.0 * ldsRgb[y + 1][x] + ldsRgb[y + 1][x + 1]) * 0.125;
        float y709 = luma(rgb);
        float2 uv = round(128.0 + (rgb.br - y709) * float2(112.0 / 0.9278, 112.0 / 0.7874));
        outputUv[p / 2] = uv / 255.0;
        if (enableRoi && (changed || any(abs(uv - previousUv.Load(int3(p / 2, 0)) * 255.0) > 0.5)))
            InterlockedOr(blockChanged, 1);
    }
#endif
    GroupMemoryBarrierWithGroupSync();
    if (index == 0 && blockChanged) {
        uint block = group.y * uint((outputSize.x + 15) / 16) + group.x;
        dirtyBlocks.InterlockedOr((block / 32) * 4, 1u << (block % 32));
    }
}
)hlsl";
};
}
