module;
#include <QPixmap>
#include <QRasterWindow>

export module kivovik.drag_image;

import std;
import kivovik.files;

namespace kivovik {
export class DragImage final : public QRasterWindow {
public:
    DragImage();
    void follow(const FileDrag& drag, int screenX, int screenY, bool allowed);

private:
    void paintEvent(QPaintEvent*) override;
    QString fileName;
    QString label;
    QPixmap icon;
    bool copy = false;
};
}
