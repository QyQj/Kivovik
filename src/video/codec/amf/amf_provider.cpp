module;
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <core/Factory.h>
#include <wrl/client.h>
#include <QLoggingCategory>

module kivovik.video;

import :native_amf;
import :amf_hevc;
import :amf_av1;
import std;

namespace kivovik {
namespace {
amf::AMFFactory* loadAmf()
{
    // Keep the DLL loaded for the lifetime of its factory and components.
    static auto* factory = []() -> amf::AMFFactory* {
        const auto runtime = LoadLibraryExW(AMF_DLL_NAME, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!runtime) return nullptr;
        const auto query = reinterpret_cast<AMFQueryVersion_Fn>(GetProcAddress(runtime, AMF_QUERY_VERSION_FUNCTION_NAME));
        const auto init = reinterpret_cast<AMFInit_Fn>(GetProcAddress(runtime, AMF_INIT_FUNCTION_NAME));
        amf_uint64 version = 0;
        amf::AMFFactory* result = nullptr;
        if (query && init && query(&version) == AMF_OK
            && init(std::min(version, amf_uint64(AMF_FULL_VERSION)), &result) == AMF_OK) return result;
        FreeLibrary(runtime);
        return nullptr;
    }();
    return factory;
}

class AmdAmfProvider final : public EncoderProvider {
public:
    std::string_view name() const noexcept override { return "AMD AMF"; }
    std::uint32_t vendorId() const noexcept override { return 0x1002; }
    bool isHardware() const noexcept override { return true; }
    bool supports(VideoCodec codec) const noexcept override { return usesVideoPipeline(codec); }

    std::unique_ptr<VideoEncoderBackend> create(const EncoderConfig& config) override
    {
        auto* device = static_cast<ID3D11Device*>(config.nativeD3d11Device);
        if (!device || config.nativeHevc444 || config.adapterVendorId != vendorId() || !supports(config.codec)) return {};
        Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC desc{};
        if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter))
            || FAILED(adapter->GetDesc(&desc)) || desc.VendorId != vendorId()) return {};
        auto* factory = loadAmf();
        if (!factory) return {};

        std::scoped_lock lock(mutex_);
        if (device_.Get() != device) {
            amf::AMFContext* native = nullptr;
            if (factory->CreateContext(&native) != AMF_OK) return {};
            auto context = std::shared_ptr<amf::AMFContext>(native, [](amf::AMFContext* context) {
                context->Terminate();
                context->Release();
            });
            if (context->InitDX11(device) != AMF_OK) return {};
            device_ = device;
            context_ = std::move(context);
        }
        try {
            if (config.codec == VideoCodec::av1) return makeAmfAv1Encoder(*factory, context_, config);
            if (config.codec == VideoCodec::hevc) return makeAmfHevcEncoder(*factory, context_, config);
            return makeAmfH264Encoder(*factory, context_, config);
        } catch (const std::runtime_error& error) {
            qWarning("AMF codec %u unavailable: %s", unsigned(config.codec), error.what());
            return {};
        }
    }

private:
    std::mutex mutex_;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    std::shared_ptr<amf::AMFContext> context_;
};
}

std::unique_ptr<EncoderProvider> makeAmdAmfProvider() { return std::make_unique<AmdAmfProvider>(); }
}
