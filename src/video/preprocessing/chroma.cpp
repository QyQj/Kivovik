module;
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

module kivovik.video;

import std;
import :d3d11_encoder;

namespace kivovik {
namespace {
using Microsoft::WRL::ComPtr;

void checkChroma(HRESULT result, std::string_view operation)
{
    if (FAILED(result))
        throw std::runtime_error(std::format("{} (0x{:08X})", operation, static_cast<std::uint32_t>(result)));
}

constexpr int desktopChangeTile = 64;

constexpr char packSource[] = R"(
Texture2D<float4> desktop : register(t0);
RWTexture2D<float> mainLuma : register(u0);
RWTexture2D<float> auxLuma : register(u1);
RWTexture2D<float2> mainPlane : register(u0);
RWTexture2D<float2> auxPlane : register(u1);
float3 yuv(uint2 p)
{
    uint w, h;
    desktop.GetDimensions(w, h);
    float3 rgb = desktop.Load(int3(clamp(int2(p), int2(0, 0), int2(w - 1, h - 1)), 0)).rgb;
    float y = dot(rgb, float3(0.2126, 0.7152, 0.0722));
    return round(float3(16.0 + y * 219.0, 128.0 + (rgb.b - y) * (112.0 / 0.9278),
                       128.0 + (rgb.r - y) * (112.0 / 0.7874))) / 255.0;
}

[numthreads(8, 8, 1)]
void luma(uint3 id : SV_DispatchThreadID)
{
    uint w, h;
    mainLuma.GetDimensions(w, h);
    if (id.x >= w || id.y >= h) return;
    uint2 p = id.xy;
    mainLuma[p] = yuv(p).x;
    float2 uv = yuv(uint2((p.x % (w / 2)) * 2 + 1, p.y)).yz;
    auxLuma[p] = p.x < w / 2 ? uv.x : uv.y;
}

[numthreads(8, 8, 1)]
void chroma(uint3 id : SV_DispatchThreadID)
{
    uint w, h;
    mainPlane.GetDimensions(w, h);
    if (id.x >= w || id.y >= h) return;
    uint2 p = id.xy * 2;
    mainPlane[id.xy] = (yuv(p).yz + yuv(p + uint2(1, 0)).yz
        + yuv(p + uint2(0, 1)).yz + yuv(p + uint2(1, 1)).yz) * 0.25;
    uint2 q = uint2(id.x % (w / 2) * 4, p.y + 1);
    float2 a = yuv(q).yz, b = yuv(q + uint2(2, 0)).yz;
    auxPlane[id.xy] = id.x < w / 2 ? float2(a.x, b.x) : float2(a.y, b.y);
}
)";

constexpr char compareSource[] = R"(
Texture2D<float4> desktop : register(t0);
RWTexture2D<uint> previous : register(u0);
RWTexture2D<uint> changed : register(u1);
groupshared uint tileMask;

[numthreads(16, 16, 1)]
void compare(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    if (index == 0) tileMask = 0;
    GroupMemoryBarrierWithGroupSync();

    uint w, h;
    previous.GetDimensions(w, h);
    uint2 start = group.xy * 64;
    uint mask = 0;
    for (uint y = thread.y; y < 64; y += 16) {
        for (uint x = thread.x; x < 64; x += 16) {
            uint2 p = start + uint2(x, y);
            if (any(p >= uint2(w, h))) continue;
            uint3 rgb = uint3(round(desktop.Load(int3(p, 0)).rgb * 255));
            uint color = rgb.x | (rgb.y << 8) | (rgb.z << 16);
            if (previous[p] == color) continue;
            previous[p] = color;
            mask |= 1u << (4 * (y / 16) + x / 16);
        }
    }
    if (mask) InterlockedOr(tileMask, mask);
    GroupMemoryBarrierWithGroupSync();
    if (index == 0) changed[group.xy] = tileMask;
}
)";

constexpr char combineSource[] = R"(
Texture2DArray<float> mainY : register(t0);
Texture2DArray<float2> mainUV : register(t1);
Texture2DArray<float> auxY : register(t2);
Texture2DArray<float2> auxUV : register(t3);
RWTexture2D<float4> image : register(u0);

float2 otherChroma(uint2 p, uint w)
{
    if (p.x & 1)
        return float2(auxY.Load(int4(p.x / 2, p.y, 0, 0)), auxY.Load(int4(p.x / 2 + w / 2, p.y, 0, 0)));
    float2 u = auxUV.Load(int4(p.x / 4, p.y / 2, 0, 0));
    float2 v = auxUV.Load(int4(p.x / 4 + w / 4, p.y / 2, 0, 0));
    return (p.x & 2) ? float2(u.y, v.y) : float2(u.x, v.x);
}

[numthreads(8, 8, 1)]
void combine(uint3 id : SV_DispatchThreadID)
{
    uint w, h;
    image.GetDimensions(w, h);
    uint2 p = id.xy;
    if (p.x >= w || p.y >= h) return;
    uint codedWidth = (w + 15) & ~15;
    float2 uv;
    if ((p.x | p.y) & 1) {
        uv = otherChroma(p, codedWidth);
    } else {
        float2 average = mainUV.Load(int4(p / 2, 0, 0));
        uv = saturate(4 * average - otherChroma(p + uint2(1, 0), codedWidth)
            - otherChroma(p + uint2(0, 1), codedWidth) - otherChroma(p + uint2(1, 1), codedWidth));
    }
    float y = (mainY.Load(int4(p, 0, 0)) * 255 - 16) / 219;
    uv = (uv * 255 - 128) / 224;
    float r = y + uv.y * 1.5748, b = y + uv.x * 1.8556;
    float g = (y - 0.2126 * r - 0.0722 * b) / 0.7152;
    image[p] = float4(saturate(float3(r, g, b)), 1);
}
)";

ComPtr<ID3D11ComputeShader> makeShader(ID3D11Device& device, std::string_view source, const char* entry)
{
    ComPtr<ID3DBlob> code, error;
    const auto result = D3DCompile(source.data(), source.size(), "Kivovik video", nullptr, nullptr, entry, "cs_5_0",
                                   D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &error);
    if (FAILED(result) && error) throw std::runtime_error(static_cast<const char*>(error->GetBufferPointer()));
    checkChroma(result, "Compile the AVC444v2 shader");
    ComPtr<ID3D11ComputeShader> shader;
    checkChroma(device.CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader),
                "Create the AVC444v2 shader");
    return shader;
}

void dispatch(ID3D11DeviceContext& context, ID3D11ComputeShader* shader, UINT groupsX, UINT groupsY,
              std::span<ID3D11ShaderResourceView* const> inputs, std::span<ID3D11UnorderedAccessView* const> outputs)
{
    constexpr ID3D11ShaderResourceView* noInputs[4]{};
    constexpr ID3D11UnorderedAccessView* noOutputs[2]{};
    // Qt and Media Foundation use this immediate context too.
    ComPtr<ID3D11Multithread> lock;
    checkChroma(context.QueryInterface(IID_PPV_ARGS(&lock)), "Get the AVC444v2 context lock");
    lock->Enter();
    context.CSSetShader(shader, nullptr, 0);
    context.CSSetShaderResources(0, static_cast<UINT>(inputs.size()), inputs.data());
    context.CSSetUnorderedAccessViews(0, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
    context.Dispatch(groupsX, groupsY, 1);
    context.CSSetUnorderedAccessViews(0, static_cast<UINT>(outputs.size()), noOutputs, nullptr);
    context.CSSetShaderResources(0, static_cast<UINT>(inputs.size()), noInputs);
    context.CSSetShader(nullptr, nullptr, 0);
    lock->Leave();
}
}

bool canWriteNv12Planes(ID3D11Device& device)
{
    ComPtr<ID3D11Device3> planes;
    if (FAILED(device.QueryInterface(IID_PPV_ARGS(&planes)))) return false;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = 64;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_NV12;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(device.CreateTexture2D(&desc, nullptr, &texture))) return false;
    for (UINT plane : {0u, 1u}) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC1 view{};
        view.Format = plane ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8_UNORM;
        view.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        view.Texture2D.PlaneSlice = plane;
        ComPtr<ID3D11UnorderedAccessView1> output;
        if (FAILED(planes->CreateUnorderedAccessView1(texture.Get(), &view, &output))) return false;
    }
    return true;
}

struct DesktopChanges::Impl {
    Impl(ID3D11Device& device, int width, int height)
        : device(device), shader(makeShader(device, compareSource, "compare")),
          columns((width + desktopChangeTile - 1) / desktopChangeTile),
          rows((height + desktopChangeTile - 1) / desktopChangeTile), masks(std::size_t(columns) * rows)
    {
        device.GetImmediateContext(&context);
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R32_UINT;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        ComPtr<ID3D11Texture2D> previous;
        checkChroma(device.CreateTexture2D(&desc, nullptr, &previous), "Allocate the desktop comparison texture");
        checkChroma(device.CreateUnorderedAccessView(previous.Get(), nullptr, &baseline), "Write the desktop comparison texture");
        constexpr UINT uninitialized[]{UINT_MAX, UINT_MAX, UINT_MAX, UINT_MAX};
        context->ClearUnorderedAccessViewUint(baseline.Get(), uninitialized);

        desc.Width = columns;
        desc.Height = rows;
        checkChroma(device.CreateTexture2D(&desc, nullptr, &changed), "Allocate desktop change masks");
        checkChroma(device.CreateUnorderedAccessView(changed.Get(), nullptr, &bounds), "Write desktop change masks");
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        checkChroma(device.CreateTexture2D(&desc, nullptr, &staging), "Read desktop change masks");
    }

    ID3D11Device& device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11ComputeShader> shader;
    ComPtr<ID3D11Texture2D> changed, staging;
    ComPtr<ID3D11UnorderedAccessView> baseline, bounds;
    int columns, rows;
    std::vector<std::uint32_t> masks;
};

DesktopChanges::DesktopChanges(ID3D11Device& device, int width, int height)
    : impl(std::make_unique<Impl>(device, width, height)) {}
DesktopChanges::~DesktopChanges() = default;

void DesktopChanges::submit(ID3D11Texture2D& texture)
{
    ComPtr<ID3D11ShaderResourceView> desktop;
    checkChroma(impl->device.CreateShaderResourceView(&texture, nullptr, &desktop), "Read the captured desktop for comparison");
    ID3D11ShaderResourceView* inputs[]{desktop.Get()};
    ID3D11UnorderedAccessView* outputs[]{impl->baseline.Get(), impl->bounds.Get()};
    auto& context = *impl->context.Get();
    dispatch(context, impl->shader.Get(), impl->columns, impl->rows, inputs, outputs);
    context.CopyResource(impl->staging.Get(), impl->changed.Get());
}

std::span<const std::uint32_t> DesktopChanges::readMasks()
{
    auto& context = *impl->context.Get();
    D3D11_MAPPED_SUBRESOURCE mapped{};
    checkChroma(context.Map(impl->staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Map desktop change masks");
    const auto* row = static_cast<const std::byte*>(mapped.pData);
    for (int y = 0; y < impl->rows; ++y, row += mapped.RowPitch)
        std::copy_n(reinterpret_cast<const std::uint32_t*>(row), impl->columns, impl->masks.begin() + y * impl->columns);
    context.Unmap(impl->staging.Get(), 0);
    return impl->masks;
}

struct Chroma444Packer::Impl {
    explicit Impl(ID3D11Device& device)
        : luma(makeShader(device, packSource, "luma")), chroma(makeShader(device, packSource, "chroma"))
    {
        checkChroma(device.QueryInterface(IID_PPV_ARGS(&planes)), "Get the planar D3D11 device");
        device.GetImmediateContext(&context);
    }

    void pack(ID3D11Texture2D& source, const EncoderSurfaces& output);

    ComPtr<ID3D11ComputeShader> luma, chroma;
    ComPtr<ID3D11Device3> planes;
    ComPtr<ID3D11DeviceContext> context;
};

Chroma444Packer::Chroma444Packer(ID3D11Device& device) : impl(std::make_unique<Impl>(device)) {}
Chroma444Packer::~Chroma444Packer() = default;

void Chroma444Packer::pack(ID3D11Texture2D& source, const EncoderSurfaces& output)
{
    impl->pack(source, output);
}

void Chroma444Packer::Impl::pack(ID3D11Texture2D& source, const EncoderSurfaces& output)
{
    ComPtr<ID3D11ShaderResourceView> desktop;
    checkChroma(planes->CreateShaderResourceView(&source, nullptr, &desktop), "Read the WGC texture directly");
    D3D11_TEXTURE2D_DESC size{};
    output[0]->GetDesc(&size);
    ID3D11ShaderResourceView* inputs[]{desktop.Get()};
    for (UINT plane : {0u, 1u}) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC1 desc{};
        desc.Format = plane ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8_UNORM;
        desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        desc.Texture2D.PlaneSlice = plane;
        ComPtr<ID3D11UnorderedAccessView1> main, aux;
        checkChroma(planes->CreateUnorderedAccessView1(output[0].get(), &desc, &main), "Write the main NV12 plane directly");
        if (output[1])
            checkChroma(planes->CreateUnorderedAccessView1(output[1].get(), &desc, &aux), "Write the auxiliary NV12 plane directly");
        ID3D11UnorderedAccessView* outputs[]{main.Get(), aux.Get()};
        auto* shader = plane ? chroma.Get() : luma.Get();
        dispatch(*context.Get(), shader, ((size.Width >> plane) + 7) / 8, ((size.Height >> plane) + 7) / 8, inputs, outputs);
    }
}

struct Chroma444Compositor::Impl {
    explicit Impl(ID3D11Device& device) : device(&device), shader(makeShader(device, combineSource, "combine"))
    {
        device.GetImmediateContext(&context);
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11ComputeShader> shader;
    ComPtr<ID3D11DeviceContext> context;
};

Chroma444Compositor::Chroma444Compositor(ID3D11Device& device) : impl(std::make_unique<Impl>(device)) {}
Chroma444Compositor::~Chroma444Compositor() = default;

std::shared_ptr<void> Chroma444Compositor::combine(ID3D11Texture2D& main, UINT mainSlice, ID3D11Texture2D& aux, UINT auxSlice,
                                                  int width, int height)
{
    std::array<ComPtr<ID3D11ShaderResourceView>, 4> views;
    for (int part = 0; part < 2; ++part) {
        auto& texture = part ? aux : main;
        const auto slice = part ? auxSlice : mainSlice;
        D3D11_TEXTURE2D_DESC source{};
        texture.GetDesc(&source);
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        view.Texture2DArray.MipLevels = 1;
        view.Texture2DArray.MostDetailedMip = slice % source.MipLevels;
        view.Texture2DArray.FirstArraySlice = slice / source.MipLevels;
        view.Texture2DArray.ArraySize = 1;
        view.Format = DXGI_FORMAT_R8_UNORM;
        checkChroma(impl->device->CreateShaderResourceView(&texture, &view, &views[2 * part]), "Read the decoder luma plane directly");
        view.Format = DXGI_FORMAT_R8G8_UNORM;
        checkChroma(impl->device->CreateShaderResourceView(&texture, &view, &views[2 * part + 1]), "Read the decoder chroma plane directly");
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> rgba;
    checkChroma(impl->device->CreateTexture2D(&desc, nullptr, &rgba), "Create the AVC444v2 display texture");
    ComPtr<ID3D11UnorderedAccessView> target;
    checkChroma(impl->device->CreateUnorderedAccessView(rgba.Get(), nullptr, &target), "Write the AVC444v2 display texture");
    ID3D11ShaderResourceView* inputs[]{views[0].Get(), views[1].Get(), views[2].Get(), views[3].Get()};
    ID3D11UnorderedAccessView* outputs[]{target.Get()};
    dispatch(*impl->context.Get(), impl->shader.Get(), (desc.Width + 7) / 8, (desc.Height + 7) / 8, inputs, outputs);
    return std::shared_ptr<void>(rgba.Detach(), [](ID3D11Texture2D* texture) { texture->Release(); });
}
}
