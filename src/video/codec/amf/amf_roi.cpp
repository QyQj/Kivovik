module;
#include <windows.h>
#include <d3d11.h>
#include <core/Factory.h>
#include <QLoggingCategory>

module kivovik.video:amf_roi;

import kivovik.video;
import :amf_output;
import std;

namespace kivovik::native_amf {
class AmfRoiMap {
public:
    std::uint16_t blockSize() const noexcept { return blockSize_; }

    void allocate(amf::AMFContext& source, const EncoderConfig& config, std::uint16_t side)
    {
        columns_ = (config.width + side - 1) / side;
        rows_ = (config.height + side - 1) / side;
        auto context = amf::AMFContext1Ptr(&source);
        if (!context) return;
        for (auto& slot : slots_) {
            const auto status = context->AllocSurfaceEx(amf::AMF_MEMORY_HOST, amf::AMF_SURFACE_GRAY32, columns_, rows_,
                static_cast<amf::AMF_SURFACE_USAGE>(amf::AMF_SURFACE_USAGE_DEFAULT | amf::AMF_SURFACE_USAGE_LINEAR),
                amf::AMF_MEMORY_CPU_DEFAULT, &slot);
            if (status != AMF_OK) {
                slots_ = {};
                qWarning("AMF ROI surface allocation failed (%d)", int(status));
                return;
            }
        }
        blockSize_ = side;
    }

    bool attach(amf::AMFSurface& surface, const wchar_t* property, std::span<const RoiBlockClass> blocks)
    {
        if (!blockSize_ || blocks.size() != std::size_t(columns_ * rows_)
            || std::ranges::all_of(blocks, [first = blocks.front()](auto block) { return block == first; })) return false;
        auto& slot = slots_[nextSlot_];
        // AMF may migrate the map to device memory before returning the packet.
        if (slot->GetMemoryType() != amf::AMF_MEMORY_HOST) {
            checkAmf(slot->Convert(amf::AMF_MEMORY_HOST), L"Restore host ROI map");
        }
        auto* plane = slot->GetPlaneAt(0);
        if (!plane || !plane->GetNative() || plane->GetHPitch() < columns_ * int(sizeof(std::uint32_t)))
            throw std::runtime_error("AMF ROI has no writable host plane");
        auto* base = static_cast<std::byte*>(plane->GetNative());
        for (int row = 0; row < rows_; ++row) {
            auto* weights = reinterpret_cast<std::uint32_t*>(base + row * plane->GetHPitch());
            for (int col = 0; col < columns_; ++col) {
                const auto block = blocks[row * columns_ + col];
                weights[col] = block == RoiBlockClass::MotionCompress ? 0u
                    : block == RoiBlockClass::StaticRefine ? 10u : 2u;
            }
        }
        checkAmf(surface.SetProperty(property, slot.GetPtr()), property);
        nextSlot_ = (nextSlot_ + 1) % slots_.size();
        return true;
    }

private:
    int columns_ = 0, rows_ = 0;
    std::uint16_t blockSize_ = 0;
    std::array<amf::AMFSurfacePtr, 3> slots_;
    std::size_t nextSlot_ = 0;
};
}
