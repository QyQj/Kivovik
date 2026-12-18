module;
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <vpl/mfxdispatcher.h>
#include <vpl/mfxvideo.h>
#include <QScopeGuard>

module kivovik.video:vpl_session;
import std;

namespace kivovik {
using Microsoft::WRL::ComPtr;

void checkVpl(mfxStatus status, const char* operation)
{
    if (status != MFX_ERR_NONE)
        throw std::runtime_error(std::format("oneVPL {} failed ({})", operation, int(status)));
}

void requireProperty(mfxConfig filter, const char* property, mfxU32 number)
{
    mfxVariant value{};
    value.Version.Version = MFX_VARIANT_VERSION;
    value.Type = MFX_VARIANT_TYPE_U32;
    value.Data.U32 = number;
    checkVpl(MFXSetConfigFilterProperty(filter, reinterpret_cast<const mfxU8*>(property), value), property);
}

UINT adapterIndex(ID3D11Device& device)
{
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory> factory;
    DXGI_ADAPTER_DESC source{};
    if (FAILED(device.QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter))
        || FAILED(adapter->GetDesc(&source)) || FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
        throw std::runtime_error("Cannot identify the Intel capture adapter");
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapters(i, adapter.ReleaseAndGetAddressOf())); ++i) {
        DXGI_ADAPTER_DESC desc{};
        if (SUCCEEDED(adapter->GetDesc(&desc)) && desc.AdapterLuid.HighPart == source.AdapterLuid.HighPart
            && desc.AdapterLuid.LowPart == source.AdapterLuid.LowPart) return i;
    }
    throw std::runtime_error("Intel capture adapter disappeared");
}

class VplSession {
public:
    explicit VplSession(ID3D11Device& device)
    {
        if (!loader_) throw std::runtime_error("Cannot load oneVPL");
        auto cleanup = qScopeGuard([&] { close(); });
        const auto filter = MFXCreateConfig(loader_);
        if (!filter) throw std::runtime_error("Cannot create oneVPL filter");

        // This filter combination enables the dispatcher's low-latency path.
        // Enumerating every installed runtime for each DRS size would stall capture.
        static char intelRuntime[] = "mfx-gen";
        mfxVariant name{};
        name.Version.Version = MFX_VARIANT_VERSION;
        name.Type = MFX_VARIANT_TYPE_PTR;
        name.Data.Ptr = intelRuntime;
        checkVpl(MFXSetConfigFilterProperty(filter,
            reinterpret_cast<const mfxU8*>("mfxImplDescription.ImplName"), name), "select Intel runtime");
        requireProperty(filter, "mfxImplDescription.Impl", MFX_IMPL_TYPE_HARDWARE);
        requireProperty(filter, "mfxImplDescription.VendorID", 0x8086);
        requireProperty(filter, "mfxImplDescription.AccelerationMode", MFX_ACCEL_MODE_VIA_D3D11);
        requireProperty(filter, "mfxImplDescription.ApiVersion.Version", 2u << 16);
        requireProperty(filter, "DXGIAdapterIndex", adapterIndex(device));
        checkVpl(MFXCreateSession(loader_, 0, &session_), "create hardware session");
        checkVpl(MFXVideoCORE_SetHandle(session_, MFX_HANDLE_D3D11_DEVICE, &device), "share D3D11 device");
        cleanup.dismiss();
    }

    VplSession(const VplSession&) = delete;
    VplSession& operator=(const VplSession&) = delete;
    ~VplSession() { close(); }
    mfxSession get() const noexcept { return session_; }

private:
    void close()
    {
        if (session_) MFXClose(session_);
        MFXUnload(loader_);
    }

    mfxLoader loader_ = MFXLoad();
    mfxSession session_{};
};
}
