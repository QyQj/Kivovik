module;
#include <d3d11_4.h>
#include "shaders/compareTiles.inc"
#include "shaders/packLuma.inc"
#include "shaders/packChroma.inc"
#include "shaders/combineChroma.inc"
#include "shaders/combineFull.inc"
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

ComPtr<ID3D11ComputeShader> makeShader(ID3D11Device& device, std::span<const BYTE> code)
{
    ComPtr<ID3D11ComputeShader> shader;
    checkChroma(device.CreateComputeShader(code.data(), code.size(), nullptr, &shader),
                "Create the AVC444v2 shader");
    return shader;
}

void dispatch(ID3D11DeviceContext& context, ID3D11ComputeShader* shader, UINT groupsX, UINT groupsY,
              std::span<ID3D11ShaderResourceView* const> inputs, std::span<ID3D11UnorderedAccessView* const> outputs)
{
    constexpr ID3D11ShaderResourceView* noInputs[5]{};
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
        : device(device), shader(makeShader(device, compareTiles)),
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
        : luma(makeShader(device, packLuma)), chroma(makeShader(device, packChroma))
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
    Impl(ID3D11Device& device, bool regional)
        : regional(regional), device(&device),
          shader(regional ? makeShader(device, combineChroma) : makeShader(device, combineFull))
    {
        device.GetImmediateContext(&context);
    }

    void prepare(int width, int height, std::span<const std::byte> maps, bool main, bool aux,
                 ComPtr<ID3D11UnorderedAccessView>& nextHistory, ComPtr<ID3D11ShaderResourceView>& tiles)
    {
        if (!validVideoSize(width, height)) throw KeyFrameRequired("Invalid 4:4:4 dimensions");
        if (!regional) {
            if (!maps.empty() || !main || !aux) throw KeyFrameRequired("Expected a complete 4:4:4 pair");
            return;
        }
        if (maps.empty() && (!main || !aux)) throw KeyFrameRequired("Incomplete 4:4:4 refresh");
        if (!maps.empty()) {
            const auto blocks = ((width + 15) / 16) * ((height + 15) / 16);
            const auto mapBytes = 2 * sizeof(std::uint32_t) * ((blocks + 31) / 32);
            if (maps.size() != mapBytes || (!main && !aux)) throw KeyFrameRequired("Invalid 4:4:4 tile maps");
        }
        if (width == size.width && height == size.height) {
            nextHistory = history;
        } else {
            if (!maps.empty()) throw KeyFrameRequired("Missing complete 4:4:4 desktop");
            // One private uint4 per 2x2 cell. Never modify an RGBA texture already submitted to Qt.
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = width * height * 4;
            desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
            ComPtr<ID3D11Buffer> storage;
            checkChroma(device->CreateBuffer(&desc, nullptr, &storage), "Allocate 4:4:4 history");
            D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
            view.Format = DXGI_FORMAT_R32_TYPELESS;
            view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            view.Buffer.NumElements = desc.ByteWidth / 4;
            view.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
            checkChroma(device->CreateUnorderedAccessView(storage.Get(), &view, &nextHistory), "Bind 4:4:4 history");
        }
        std::vector<std::uint32_t> update(1 + maps.size() / 4);
        update[0] = maps.empty() ? 0u : (main ? 1u : 0u) | (aux ? 2u : 0u);
        if (!maps.empty()) std::memcpy(update.data() + 1, maps.data(), maps.size());
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<UINT>(update.size() * 4);
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA data{update.data()};
        ComPtr<ID3D11Buffer> buffer;
        checkChroma(device->CreateBuffer(&desc, &data, &buffer), "Upload 4:4:4 tile maps");
        D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R32_UINT;
        srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        srv.Buffer.NumElements = static_cast<UINT>(update.size());
        checkChroma(device->CreateShaderResourceView(buffer.Get(), &srv, &tiles), "Read 4:4:4 tile maps");
    }

    bool regional;
    DisplayResolution size;
    ComPtr<ID3D11UnorderedAccessView> history;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11ComputeShader> shader;
    ComPtr<ID3D11DeviceContext> context;
};

Chroma444Compositor::Chroma444Compositor(ID3D11Device& device, bool regional)
    : impl(std::make_unique<Impl>(device, regional)) {}
Chroma444Compositor::~Chroma444Compositor() = default;

std::shared_ptr<void> Chroma444Compositor::combine(ID3D11Texture2D& main, UINT mainSlice, ID3D11Texture2D& aux, UINT auxSlice,
                                                  int width, int height, std::span<const std::byte> maps,
                                                  bool hasMain, bool hasAux)
{
    ComPtr<ID3D11UnorderedAccessView> history;
    ComPtr<ID3D11ShaderResourceView> tiles;
    impl->prepare(width, height, maps, hasMain, hasAux, history, tiles);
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
    ID3D11ShaderResourceView* inputs[]{views[0].Get(), views[1].Get(), views[2].Get(), views[3].Get(), tiles.Get()};
    ID3D11UnorderedAccessView* outputs[]{target.Get(), history.Get()};
    dispatch(*impl->context.Get(), impl->shader.Get(), (desc.Width + 15) / 16, (desc.Height + 15) / 16, inputs, outputs);
    if (impl->regional) {
        impl->history = std::move(history);
        impl->size = {width, height};
    }
    return std::shared_ptr<void>(rgba.Detach(), [](ID3D11Texture2D* texture) { texture->Release(); });
}
}
