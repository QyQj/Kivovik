module;
#include <windows.h>
#include <shellapi.h>
#include <QGuiApplication>
#include <QPainter>
#include <QPalette>
#include <QScreen>
#include <QSurfaceFormat>

module kivovik.drag_image;

import std;

namespace kivovik {
DragImage::DragImage()
{
    setFlags(Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint
             | Qt::WindowDoesNotAcceptFocus | Qt::WindowTransparentForInput);
    QSurfaceFormat surface;
    surface.setAlphaBufferSize(8);
    setFormat(surface);
}

void DragImage::follow(const FileDrag& drag, int screenX, int screenY, bool allowed)
{
    const auto name = QString::fromStdWString(drag.firstName);
    if (fileName != name) {
        fileName = name;
        SHFILEINFOW info{};
        // Only ask for the registered icon. The source path does not exist on this machine.
        if (SHGetFileInfoW(drag.firstName.c_str(), FILE_ATTRIBUTE_NORMAL, &info, sizeof(info),
                           SHGFI_ICON | SHGFI_LARGEICON | SHGFI_USEFILEATTRIBUTES)) {
            icon = QPixmap::fromImage(QImage::fromHICON(info.hIcon));
            DestroyIcon(info.hIcon);
        } else icon = {};
    }
    const auto text = drag.count > 1 ? tr("%1 等 %2 项").arg(name).arg(drag.count) : name;
    if (label != text || copy != allowed) {
        label = text;
        copy = allowed;
        const QFontMetrics metrics(QGuiApplication::font());
        resize(std::clamp(metrics.horizontalAdvance(label) + 68, 170, 306), 2 * metrics.height() + 18);
        update();
    }
    const POINT point{screenX, screenY};
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    const auto hwnd = reinterpret_cast<HWND>(winId());
    const auto dpi = GetDpiForWindow(hwnd);
    const auto offset = MulDiv(16, dpi, 96);
    const auto w = MulDiv(width(), dpi, 96), h = MulDiv(height(), dpi, 96);
    const int x = screenX + offset + w <= monitor.rcMonitor.right ? screenX + offset : screenX - offset - w;
    const int y = screenY + offset + h <= monitor.rcMonitor.bottom ? screenY + offset : screenY - offset - h;
    SetWindowPos(hwnd, HWND_TOPMOST, x, y, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE);
    if (!isVisible()) show();
}

void DragImage::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(QRect(QPoint(), size()), Qt::transparent);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    const auto palette = QGuiApplication::palette();
    auto background = palette.window().color();
    background.setAlpha(238);
    painter.setBrush(background);
    painter.setPen(palette.mid().color());
    painter.drawRoundedRect(QRectF(0.5, 0.5, width() - 1, height() - 1), 7, 7);
    painter.drawPixmap(10, (height() - 32) / 2, 32, 32, icon);
    const auto row = painter.fontMetrics().height();
    painter.setPen(palette.windowText().color());
    painter.drawText(QRect(52, 7, width() - 62, row), Qt::AlignVCenter,
                     painter.fontMetrics().elidedText(label, Qt::ElideMiddle, width() - 62));
    painter.setPen(copy ? palette.highlight().color() : palette.placeholderText().color());
    painter.drawText(QRect(52, 9 + row, width() - 62, row), Qt::AlignVCenter,
                     copy ? tr("＋ 复制到此处") : tr("⊘ 无法放置"));
}
}
