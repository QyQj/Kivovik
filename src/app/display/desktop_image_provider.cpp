module;
#include <QQuickImageProvider>

module kivovik.desktop_images;

import std;

namespace kivovik {

QQuickTextureFactory* makeDesktopTexture(DisplayFrame frame);

namespace {
class DesktopImageProvider : public QQuickImageProvider {
public:
    explicit DesktopImageProvider(const DesktopImages& images)
        : QQuickImageProvider(QQuickImageProvider::Texture), images(images) {}

    QQuickTextureFactory* requestTexture(const QString&, QSize* size, const QSize&) override
    {
        auto current = images.current();
        if (!current) return nullptr;
        if (size) *size = QSize(current->width, current->height);
        if (current->d3d11RgbaTexture) return makeDesktopTexture(std::move(current));
        auto* owner = new DisplayFrame(std::move(current));
        const QImage image(reinterpret_cast<const uchar*>((*owner)->pixels.get()), (*owner)->width, (*owner)->height,
                           QImage::Format_RGB32, [](void* data) { delete static_cast<DisplayFrame*>(data); }, owner);
        return QQuickTextureFactory::textureFactoryForImage(image);
    }

private:
    const DesktopImages& images;
};
}

QQmlImageProviderBase* createDesktopImageProvider(const DesktopImages& images)
{
    return new DesktopImageProvider(images);
}
}
