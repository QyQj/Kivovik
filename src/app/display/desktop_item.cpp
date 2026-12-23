module;
#include <d3d11.h>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSGNode>

module kivovik.desktop_item;

import std;
import kivovik.video;

namespace kivovik {

ID3D11Device* sceneDevice(QQuickWindow* window)
{
    auto* renderer = window->rendererInterface();
    if (renderer->graphicsApi() != QSGRendererInterface::Direct3D11) return nullptr;
    return static_cast<ID3D11Device*>(renderer->getResource(window, QSGRendererInterface::DeviceResource));
}

class DesktopItem::View final : public QQuickItem {
public:
    explicit View(DesktopItem& owner) : owner(owner) { setFlag(ItemHasContents); }

    void present(std::shared_ptr<const DecodedVideoFrame> next)
    {
        const auto previous = owner.frameSize();
        frame = std::move(next);
        const auto size = owner.frameSize();
        if (size != previous) setImplicitSize(size.width(), size.height());
        update();
    }

    std::shared_ptr<const DecodedVideoFrame> frame;

protected:
    QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) override
    {
        // Qt blocks the GUI thread during sync. The node retains the frame until the next sync.
        auto* node = updateDesktopNode(oldNode, window(), frame);
        if (!node && frame) {
            QMetaObject::invokeMethod(this, [this, failed = frame] {
                if (frame == failed && owner.textureError) owner.textureError();
            }, Qt::QueuedConnection);
        }
        return node;
    }

private:
    DesktopItem& owner;
};

DesktopItem::DesktopItem() : view(std::make_unique<View>(*this)) {}
DesktopItem::~DesktopItem() = default;
QQuickItem* DesktopItem::item() const { return view.get(); }
void DesktopItem::setFrame(std::shared_ptr<const DecodedVideoFrame> value) { view->present(std::move(value)); }
const std::shared_ptr<const DecodedVideoFrame>& DesktopItem::current() const { return view->frame; }

QSize DesktopItem::frameSize() const
{
    return view->frame ? QSize(view->frame->width, view->frame->height) : QSize(0, 0);
}
}
