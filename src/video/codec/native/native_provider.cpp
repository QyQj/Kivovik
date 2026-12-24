module;
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <QLoggingCategory>

module kivovik.video;
import :encoder_backend;
import std;

namespace kivovik {
namespace {
class NativeProvider final : public EncoderProvider {
public:
    explicit NativeProvider(std::uint32_t vendor) : vendor_(vendor) {}
    std::string_view name() const noexcept override { return vendor_ == 0x10de ? "NVIDIA NVENC" : "Intel oneVPL"; }
    std::uint32_t vendorId() const noexcept override { return vendor_; }
    bool isHardware() const noexcept override { return true; }
    bool supports(VideoCodec codec) const noexcept override { return usesVideoPipeline(codec); }

    std::unique_ptr<VideoEncoderBackend> create(const EncoderConfig& config) override
    {
        auto* device = static_cast<ID3D11Device*>(config.nativeD3d11Device);
        if (!device || config.adapterVendorId != vendor_ || !supports(config.codec)
            || !validVideoSize(config.width, config.height)
            || config.bitrateBps < minEncoderBitrate || config.bitrateBps > maxVideoBitrate
            || config.frameRate < minDesktopFrameRate || config.frameRate > maxDesktopFrameRate
            || (config.native444 && (config.pairedChroma || config.codec == VideoCodec::h264
                || (config.codec == VideoCodec::av1 && vendor_ != 0x8086)))) return {};

        Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC desc{};
        if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter))
            || FAILED(adapter->GetDesc(&desc)) || desc.VendorId != vendor_) return {};
        try {
            return vendor_ == 0x10de ? makeNvencEncoder(config) : makeVplEncoder(config);
        } catch (const std::runtime_error& error) {
            qWarning("%s codec %u unavailable: %s", name().data(), unsigned(config.codec), error.what());
            return {};
        }
    }

private:
    std::uint32_t vendor_;
};
}

std::unique_ptr<EncoderProvider> makeNativeProvider(std::uint32_t vendor)
{
    return std::make_unique<NativeProvider>(vendor);
}
}
