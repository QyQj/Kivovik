module;
#include <d3d11.h>
#include <wrl/client.h>
#include <QQuickGraphicsDevice>
#include <QQuickWindow>

module kivovik.file_window_device;

import std;

namespace kivovik {
struct FileWindowDevice::Impl {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
};

bool FileWindowDevice::canPrepare()
{
    return QQuickWindow::graphicsApi() == QSGRendererInterface::Direct3D11
        && !qEnvironmentVariableIsSet("QSG_RHI_PREFER_SOFTWARE_RENDERER")
        && !qEnvironmentVariableIsSet("QT_D3D_ADAPTER_INDEX")
        && !qEnvironmentVariableIsSet("QSG_RHI_DEBUG_LAYER");
}

FileWindowDevice::FileWindowDevice() : impl(std::make_unique<Impl>())
{
    // Only the file window's renderer uses this context. Device creation can
    // otherwise stall every Qt Quick window on the first show.
    const auto hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
        impl->device.GetAddressOf(), nullptr, impl->context.GetAddressOf());
    if (FAILED(hr)) qWarning("File window will use Qt graphics initialization (0x%08lx).", hr);
}

FileWindowDevice::FileWindowDevice(FileWindowDevice&&) noexcept = default;
FileWindowDevice::~FileWindowDevice() = default;

void FileWindowDevice::install(QQuickWindow* window) const
{
    if (impl->device && impl->context)
        window->setGraphicsDevice(QQuickGraphicsDevice::fromDeviceAndContext(impl->device.Get(), impl->context.Get()));
}
}
