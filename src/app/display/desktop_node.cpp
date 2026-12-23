module;
#include <d3d11.h>
#include <wrl/client.h>
#include <QImage>
#include <QQuickWindow>
#include <QSGImageNode>
#include <QSGTexture>

module kivovik.desktop_item;

import std;
import kivovik.video;

namespace kivovik {

class DesktopNode final : public QSGNode {
    using Frame = std::shared_ptr<const DecodedVideoFrame>;
    struct NativeView {
        std::weak_ptr<void> slot;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> native;
        std::unique_ptr<QSGTexture> texture;
    };
    Frame displayed;
    std::list<NativeView> views;
    std::unique_ptr<QSGTexture> uploaded;
    QSGImageNode* image = nullptr;

    QSGTexture* wrap(QQuickWindow* window, const DecodedVideoFrame& frame)
    {
        const auto& slot = frame.d3d11RgbaTexture;
        auto* native = static_cast<ID3D11Texture2D*>(slot.get());
        for (const auto& view : views)
            if (view.native.Get() == native && !view.slot.expired()) return view.texture.get();

        Microsoft::WRL::ComPtr<ID3D11Device> owner;
        native->GetDevice(&owner);
        if (owner.Get() != sceneDevice(window)) return nullptr;
        auto* texture = QNativeInterface::QSGD3D11Texture::fromNative(native, window, {frame.width, frame.height});
        if (!texture) return nullptr;

        // Qt borrows the COM texture. Only the displayed frame may pin a decoder pool slot.
        views.push_back({slot, native, std::unique_ptr<QSGTexture>(texture)});
        return texture;
    }

public:
    ~DesktopNode() override { delete image; }

    bool present(QQuickWindow* window, const Frame& frame)
    {
        if (displayed != frame) {
            std::unique_ptr<QSGTexture> nextUpload;
            QSGTexture* texture = nullptr;
            if (frame->d3d11RgbaTexture) {
                texture = wrap(window, *frame);
            } else if (frame->pixels) {
                const QImage pixels(reinterpret_cast<const uchar*>(frame->pixels.get()),
                                    frame->width, frame->height, QImage::Format_RGB32);
                nextUpload.reset(window->createTextureFromImage(pixels, QQuickWindow::TextureIsOpaque));
                texture = nextUpload.get();
            }
            if (!texture) return false;
            if (!image) {
                image = window->createImageNode();
                image->setFiltering(QSGTexture::Linear);
            }
            image->setTexture(texture);
            if (!image->parent()) appendChildNode(image);
            uploaded = std::move(nextUpload);
            displayed = frame;
            std::erase_if(views, [](const NativeView& view) { return view.slot.expired(); });
        }
        image->setRect(0, 0, frame->width, frame->height);
        return true;
    }
};

QSGNode* updateDesktopNode(QSGNode* previous, QQuickWindow* window,
                           const std::shared_ptr<const DecodedVideoFrame>& frame)
{
    auto* node = static_cast<DesktopNode*>(previous);
    if (frame) {
        if (!node) node = new DesktopNode;
        if (node->present(window, frame)) return node;
    }
    delete node;
    return nullptr;
}
}
