module;
#include <QSize>

export module kivovik.desktop_item;

extern "C++" {
struct ID3D11Device;
class QQuickItem;
class QQuickWindow;
class QSGNode;
}

import std;
import kivovik.video;

namespace kivovik {

export class DesktopItem {
public:
    DesktopItem();
    ~DesktopItem();
    QQuickItem* item() const;
    void setFrame(std::shared_ptr<const DecodedVideoFrame> value);
    const std::shared_ptr<const DecodedVideoFrame>& current() const;
    QSize frameSize() const;
    std::function<void()> textureError;

private:
    class View;
    std::unique_ptr<View> view;
};

export ID3D11Device* sceneDevice(QQuickWindow* window);
QSGNode* updateDesktopNode(QSGNode* previous, QQuickWindow* window,
                           const std::shared_ptr<const DecodedVideoFrame>& frame);
}
