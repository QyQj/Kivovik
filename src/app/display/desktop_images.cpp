module;
#include <d3d11_4.h>
#include <wrl/client.h>
#include <QQuickWindow>
#include <QSGTexture>
#include <QQuickImageProvider>

module kivovik.desktop_images;

import std;

namespace kivovik {

using Microsoft::WRL::ComPtr;

void DesktopImages::setFrame(DisplayFrame value) { frame.store(std::move(value)); }

DisplayFrame DesktopImages::current() const { return frame.load(); }

QSize DesktopImages::size() const
{
    const auto current = frame.load();
    return current ? QSize(current->width, current->height) : QSize{};
}

ID3D11Device* sceneDevice(QQuickWindow* window)
{
    auto* renderer = window->rendererInterface();
    if (renderer->graphicsApi() != QSGRendererInterface::Direct3D11) return nullptr;
    return static_cast<ID3D11Device*>(renderer->getResource(window, QSGRendererInterface::DeviceResource));
}

namespace {
class DesktopTexture : public QQuickTextureFactory {
public:
    explicit DesktopTexture(DisplayFrame frame) : frame(std::move(frame)) {}
    QSize textureSize() const override { return {frame->width, frame->height}; }
    int textureByteCount() const override { return frame->width * frame->height * 4; }

    QSGTexture* createTexture(QQuickWindow* window) const override
    {
        auto* rgba = static_cast<ID3D11Texture2D*>(frame->d3d11RgbaTexture.get());
        ComPtr<ID3D11Device> device;
        rgba->GetDevice(&device);
        if (device.Get() != sceneDevice(window)) return nullptr;
        auto* texture = QNativeInterface::QSGD3D11Texture::fromNative(rgba, window, textureSize());
        // The scene graph wrapper borrows the texture and can outlive this factory.
        if (texture) QObject::connect(texture, &QObject::destroyed, [owner = frame->d3d11RgbaTexture] {});
        return texture;
    }

private:
    DisplayFrame frame;
};
}
QQuickTextureFactory* makeDesktopTexture(DisplayFrame frame)
{
    return new DesktopTexture(std::move(frame));
}
}
