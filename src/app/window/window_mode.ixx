module;
#include <QPointer>
#include <QScreen>
#include <QWindow>

export module kivovik.window_mode;

namespace kivovik {
export class WindowMode {
    QRect bounds;
    QPointer<QScreen> screen;
    bool maximized = false;

public:
    void toggle(QWindow* window)
    {
        if (window->visibility() != QWindow::FullScreen) {
            screen = window->screen();
            maximized = window->visibility() == QWindow::Maximized;
            bounds = maximized ? QRect{} : window->geometry();
            window->showFullScreen();
            return;
        }
        if (screen && screen != window->screen()) window->setScreen(screen);
        window->showNormal();
        const auto work = window->screen()->availableGeometry();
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
