module;
#include <QGuiApplication>
#include <QPointer>
#include <QScreen>
#include <QWindow>

export module kivovik.window_mode;

namespace kivovik {
export class WindowMode {
    QRect bounds;
    QPointer<QScreen> screen;
    bool maximized = false;

    static QScreen* display(QWindow* window)
    {
        if (!window) return nullptr;
        if (auto* current = window->screen()) return current;
        return QGuiApplication::primaryScreen();
    }

public:
    static void fitToDesktop(QWindow* window, QSize sourcePixels, int titleHeight)
    {
        auto* current = display(window);
        if (!current) return;
        const auto work = current->availableGeometry();
        const auto frame = window->frameMargins();
        const QSize borders(frame.left() + frame.right(), frame.top() + frame.bottom());
        const QSize title(0, titleHeight);
        const auto minimum = window->minimumSize() - title;
        const auto limit = (work.size() * 0.9 - borders - title).expandedTo(minimum);

        // The source is in physical pixels. Qt window geometry uses logical pixels.
        auto picture = sourcePixels / window->devicePixelRatio();
        if (picture.width() < minimum.width() || picture.height() < minimum.height())
            picture.scale(minimum, Qt::KeepAspectRatioByExpanding);
        if (picture.width() > limit.width() || picture.height() > limit.height())
            picture.scale(limit, Qt::KeepAspectRatio);

        QRect outer(QPoint(), picture.expandedTo(minimum) + title + borders);
        outer.moveCenter(work.center());
        window->setGeometry(outer.marginsRemoved(frame));
    }

    void toggle(QWindow* window)
    {
        if (!window) return;
        if (window->visibility() != QWindow::FullScreen) {
            screen = display(window);
            if (!screen) return;
            maximized = window->visibility() == QWindow::Maximized;
            bounds = maximized ? QRect{} : window->geometry();
            window->showFullScreen();
            return;
        }
        if (screen && screen != window->screen()) window->setScreen(screen);
        window->showNormal();
        auto* current = display(window);
        if (!current) return;
        const auto work = current->availableGeometry();
        auto rect = bounds.isValid() ? bounds : window->geometry();
        if (!screen || !rect.intersects(work)) {
            rect.setSize(rect.size().boundedTo(work.size()));
            rect.moveCenter(work.center());
        }
        window->setGeometry(rect);
        if (maximized) window->showMaximized();
    }
};
}
