module;
#include <QSize>

export module kivovik.desktop_images;

extern "C++" {
struct ID3D11Device;
class QQuickWindow;
class QQmlImageProviderBase;
}

import std;
import kivovik.video;

namespace kivovik {

export using DisplayFrame = std::shared_ptr<const DecodedVideoFrame>;

export class DesktopImages {
public:
    void setFrame(DisplayFrame value);
    QSize size() const;
    DisplayFrame current() const;

private:
    std::atomic<DisplayFrame> frame;
};

export ID3D11Device* sceneDevice(QQuickWindow* window);
export QQmlImageProviderBase* createDesktopImageProvider(const DesktopImages& images);
}
