module;
#include <d3d11_4.h>
#include <winrt/base.h>

module kivovik.video:preprocess_readback;
import std;
import :capture_gpu;
import :surface_pool;

namespace kivovik {
// Each attempt owns the immediate context only for Map, never across a retry.
template<class TryMap>
HRESULT mapReadback(TryMap tryMap, unsigned& busy)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
    for (;;) {
        const auto status = tryMap();
        if (status != DXGI_ERROR_WAS_STILL_DRAWING) return status;
        ++busy;
        if (busy > 1 && std::chrono::steady_clock::now() >= deadline) return status;
        if (busy <= 8) std::this_thread::yield();
        else std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

class PreprocessReadback {
    using Clock = std::chrono::steady_clock;
public:
    PreprocessReadback(CaptureGpu& gpu, DisplayResolution size, bool regional = false)
        : size_(size), words_(((size.width + 15) / 16 * ((size.height + 15) / 16) + 31) / 32)
    {
        for (unsigned idx = 0; idx != 2; ++idx) {
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = std::max<UINT>(2048, (regional ? 2 * words_ : words_ + 1) * sizeof(std::uint32_t));
            desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
            auto& slot = slots_[idx];
            winrt::check_hresult(gpu.device().CreateBuffer(&desc, nullptr, slot.accum.put()));
            D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
            view.Format = DXGI_FORMAT_R32_TYPELESS;
            view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            view.Buffer.NumElements = desc.ByteWidth / sizeof(std::uint32_t);
            view.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
            winrt::check_hresult(gpu.device().CreateUnorderedAccessView(slot.accum.get(), &view, slot.uav.put()));
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            desc.BindFlags = desc.MiscFlags = 0;
            winrt::check_hresult(gpu.device().CreateBuffer(&desc, nullptr, slot.dirtyStaging.put()));
        }
    }

    ID3D11UnorderedAccessView* dirtyUav(unsigned idx) const { return slots_[idx].uav.get(); }

    void stageDirty(CaptureGpu& gpu, unsigned idx)
    {
        const auto& slot = slots_[idx];
        gpu.context().CopyResource(slot.dirtyStaging.get(), slot.accum.get());
    }

    std::optional<std::size_t> readDirty(CaptureGpu& gpu, unsigned idx, std::vector<std::uint32_t>& words,
        Clock::duration& lockWait, unsigned& busy, bool regional = false)
    {
        words.resize(regional ? 2 * words_ : words_);
        if (!copyRows(gpu, *slots_[idx].dirtyStaging.get(), std::as_writable_bytes(std::span(words)),
                words.size() * sizeof(std::uint32_t), 1, busy, &lockWait)) {
            words.clear();
            return std::nullopt;
        }
        if (regional) {
            std::size_t count = 0;
            for (unsigned i = 0; i < words_; ++i) count += std::popcount(words[i] | words[words_ + i]);
            return count;
        }
        // The GPU ORs bits across overwrites. Count each distinct block once.
        return std::transform_reduce(words.begin(), words.end(), std::size_t{}, std::plus{},
            [](auto word) { return std::popcount(word); });
    }

    void allocateNv12(CaptureGpu& gpu, unsigned idx, const PreprocessedSurface& surface)
    {
        auto& texture = slots_[idx].nv12Staging;
        if (!texture) {
            D3D11_TEXTURE2D_DESC desc{};
            surface.nv12->GetDesc(&desc);
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            winrt::check_hresult(gpu.device().CreateTexture2D(&desc, nullptr, texture.put()));
        }
    }

    void stageNv12(CaptureGpu& gpu, unsigned idx, const PreprocessedSurface& surface)
    {
        gpu.context().CopyResource(slots_[idx].nv12Staging.get(), surface.nv12.get());
    }

    void readNv12(CaptureGpu& gpu, unsigned idx, std::vector<std::byte>& pixels)
    {
        const auto rows = size_.height * 3 / 2;
        pixels.resize(static_cast<std::size_t>(size_.width) * rows);
        unsigned busy = 0;
        if (!copyRows(gpu, *slots_[idx].nv12Staging.get(), pixels, size_.width, rows, busy))
            throw std::runtime_error("D3D11 Map NV12 readback timed out (0x887a000a)");
    }

private:
    struct Slot {
        winrt::com_ptr<ID3D11Buffer> accum;
        winrt::com_ptr<ID3D11UnorderedAccessView> uav;
        winrt::com_ptr<ID3D11Buffer> dirtyStaging;
        winrt::com_ptr<ID3D11Texture2D> nv12Staging;
    };

    static bool copyRows(CaptureGpu& gpu, ID3D11Resource& staging, std::span<std::byte> dst,
        std::size_t rowBytes, int rows, unsigned& busy, Clock::duration* lockWait = nullptr)
    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const auto status = mapReadback([&] {
            const auto lockStart = Clock::now();
            std::scoped_lock lock(gpu);
            if (lockWait) *lockWait += Clock::now() - lockStart;
            return gpu.context().Map(&staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
        }, busy);
        if (status == DXGI_ERROR_WAS_STILL_DRAWING) return false;
        if (FAILED(status))
            throw std::runtime_error(std::format("D3D11 Map {} readback HRESULT 0x{:08x}",
                rows == 1 ? "dirty bitmap" : "NV12", static_cast<unsigned>(status)));
        // This staging slot stays private to the reader until Unmap. The large CPU copy
        // can run while the capture thread submits commands to other resources.
        const auto* from = static_cast<const std::byte*>(mapped.pData);
        for (int row = 0; row < rows; ++row)
            std::memcpy(dst.data() + row * rowBytes, from + row * mapped.RowPitch, rowBytes);
        const auto lockStart = Clock::now();
        std::scoped_lock lock(gpu);
        if (lockWait) *lockWait += Clock::now() - lockStart;
        gpu.context().Unmap(&staging, 0);
        return true;
    }

    DisplayResolution size_;
    UINT words_;
    std::array<Slot, 2> slots_;
};
}
