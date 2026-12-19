module;
#include <d3d11_4.h>
#include "shaders/packAyuv.inc"
#include "shaders/unpackAyuv.inc"
#include "shaders/unpackPlanes.inc"
#include <wrl/client.h>
#include <QScopeGuard>

module kivovik.video:gpu_chroma444;

import :ffmpeg;
import std;

namespace kivovik {
using Microsoft::WRL::ComPtr;

class GpuChroma444 {
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11Multithread> threads_;
    ComPtr<ID3D11ComputeShader> pack_, unpack_, planar_;
    ComPtr<ID3D11Texture2D> ayuv_;
    std::array<std::shared_ptr<void>, 3> outputs_;
    UINT width_ = 0, height_ = 0;

    ID3D11ComputeShader* shader(ComPtr<ID3D11ComputeShader>& slot, std::span<const BYTE> code)
    {
        if (!slot)
            check(device_->CreateComputeShader(code.data(), code.size(), nullptr, &slot), "Create 4:4:4 shader");
        return slot.Get();
    }

    void convert(ID3D11ComputeShader* shader, ID3D11ShaderResourceView* input, UINT slot,
                 ID3D11Texture2D& output, UINT width, UINT height)
    {
        D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        view.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11UnorderedAccessView> target;
        check(device_->CreateUnorderedAccessView(&output, &view, &target), "Create 4:4:4 target");
        threads_->Enter();
        const auto leave = qScopeGuard([&] { threads_->Leave(); });
        context_->CSSetShader(shader, nullptr, 0);
        context_->CSSetShaderResources(slot, 1, &input);
        context_->CSSetUnorderedAccessViews(0, 1, target.GetAddressOf(), nullptr);
        context_->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
        ID3D11UnorderedAccessView* empty = nullptr;
        input = nullptr;
        context_->CSSetUnorderedAccessViews(0, 1, &empty, nullptr);
        context_->CSSetShaderResources(slot, 1, &input);
        context_->CSSetShader(nullptr, nullptr, 0);
    }

    ComPtr<ID3D11Texture2D> texture(DXGI_FORMAT format, UINT flags)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width_;
        desc.Height = height_;
        desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Format = format;
        desc.BindFlags = flags;
        ComPtr<ID3D11Texture2D> value;
        check(device_->CreateTexture2D(&desc, nullptr, &value), "Allocate 4:4:4 GPU texture");
        return value;
    }

    std::shared_ptr<void> render(ID3D11ComputeShader* shader, ID3D11ShaderResourceView* input, UINT slot)
    {
        // Qt can still own the previous window submissions on the render thread.
        for (auto& output : outputs_) {
            if (output.use_count() > 1) continue;
            if (!output) {
                auto rgba = texture(DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
                output = std::shared_ptr<void>(rgba.Detach(), [](ID3D11Texture2D* v) { v->Release(); });
            }
            convert(shader, input, slot, *static_cast<ID3D11Texture2D*>(output.get()), width_, height_);
            return output;
        }
        return {};
    }

    void resize(UINT width, UINT height)
    {
        if (width_ == width && height_ == height) return;
        width_ = width;
        height_ = height;
        outputs_ = {};
        ayuv_.Reset();
    }

public:
    explicit GpuChroma444(ID3D11Device& device) : device_(&device)
    {
        device.GetImmediateContext(&context_);
        check(context_.As(&threads_), "Get 4:4:4 device lock");
    }

    void packAyuv(ID3D11Texture2D& bgra, ID3D11Texture2D& destination)
    {
        D3D11_TEXTURE2D_DESC desc{};
        destination.GetDesc(&desc);
        if (desc.Format != DXGI_FORMAT_AYUV && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)
            throw std::runtime_error("Expected four packed 8-bit channels");
        ComPtr<ID3D11ShaderResourceView> view;
        check(device_->CreateShaderResourceView(&bgra, nullptr, &view), "Read GPU BGRA");
        convert(shader(pack_, ::packAyuv), view.Get(), 0, destination, desc.Width, desc.Height);
    }

    std::shared_ptr<void> presentAyuv(ID3D11Texture2D& image, UINT slice, UINT width, UINT height)
    {
        D3D11_TEXTURE2D_DESC desc{};
        image.GetDesc(&desc);
        ComPtr<ID3D11Device> owner;
        image.GetDevice(&owner);
        if (owner.Get() != device_.Get() || desc.Format != DXGI_FORMAT_AYUV || slice >= desc.ArraySize
            || desc.Width < width || desc.Height < height) throw std::runtime_error("Invalid QSV 4:4:4 texture");
        resize(width, height);
        // Decoder arrays may lack shader binding. Copy the visible slice on the same device.
        if (!ayuv_) ayuv_ = texture(DXGI_FORMAT_AYUV, D3D11_BIND_SHADER_RESOURCE);
        const D3D11_BOX area{0, 0, 0, width, height, 1};
        threads_->Enter();
        context_->CopySubresourceRegion(ayuv_.Get(), 0, 0, 0, 0, &image, slice * desc.MipLevels, &area);
        threads_->Leave();
        return presentVuyx(*ayuv_.Get(), width, height);
    }

    std::shared_ptr<void> presentVuyx(ID3D11Texture2D& packed, UINT width, UINT height)
    {
        resize(width, height);
        D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srv.Texture2D.MipLevels = 1;
        ComPtr<ID3D11ShaderResourceView> view;
        check(device_->CreateShaderResourceView(&packed, &srv, &view), "Read GPU AYUV");
        return render(shader(unpack_, ::unpackAyuv), view.Get(), 0);
    }

    std::shared_ptr<void> presentPlanes(ID3D11Buffer& buffer, UINT width, UINT height)
    {
        resize(width, height);
        D3D11_BUFFER_DESC desc{};
        buffer.GetDesc(&desc);
        if (desc.ByteWidth % (3 * height) || desc.ByteWidth / (3 * height) < width)
            throw std::runtime_error("Invalid 4:4:4 plane stride");
        D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R8_UNORM;
        srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        srv.Buffer.NumElements = desc.ByteWidth;
        ComPtr<ID3D11ShaderResourceView> view;
        check(device_->CreateShaderResourceView(&buffer, &srv, &view), "Read GPU YUV444P");
        return render(shader(planar_, ::unpackPlanes), view.Get(), 1);
    }
};
}
