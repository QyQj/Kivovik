module;
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <QPointer>
#include <QQuickWindow>
#include <QQuickItem>
#include <QStringList>

module kivovik.shell_drop;

import std;
import kivovik.clipboard_files;

namespace kivovik {
class ShellDrop final : public QObject {
    QPointer<QQuickItem> target;
    std::function<void(QStringList, double, double)> dropped;
    static constexpr UINT copyGlobalData = 0x0049;
    HWND handle = nullptr;

    void detach()
    {
        if (!handle) return;
        DragAcceptFiles(handle, FALSE);
        ChangeWindowMessageFilterEx(handle, WM_DROPFILES, MSGFLT_RESET, nullptr);
        ChangeWindowMessageFilterEx(handle, copyGlobalData, MSGFLT_RESET, nullptr);
        RemoveWindowSubclass(handle, dispatch, 2);
        handle = nullptr;
    }

    void attach(QQuickWindow* window)
    {
        if (handle) return;
        const auto hwnd = reinterpret_cast<HWND>(window->winId());
        if (!SetWindowSubclass(hwnd, dispatch, 2, reinterpret_cast<DWORD_PTR>(this))) return;
        handle = hwnd;
        // Only visible transfer targets accept classic Explorer file drops across integrity levels.
        ChangeWindowMessageFilterEx(hwnd, copyGlobalData, MSGFLT_ALLOW, nullptr);
        ChangeWindowMessageFilterEx(hwnd, WM_DROPFILES, MSGFLT_ALLOW, nullptr);
        DragAcceptFiles(hwnd, TRUE);
    }

    void receive(HDROP drop)
    {
        POINT point{};
        if (!target || !target->isVisible() || !target->isEnabled() || !target->window()
            || !DragQueryPoint(drop, &point)) return;
        const auto pos = QPointF(point.x, point.y) / target->window()->devicePixelRatio();
        const auto local = target->mapFromScene(pos);
        if (!target->contains(local) || target->width() <= 0 || target->height() <= 0) return;
        QStringList paths;
        for (const auto& path : filePaths(drop)) paths.append(QString::fromStdWString(path));
        if (!paths.empty()) dropped(paths, local.x(), local.y());
    }

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data)
    {
        auto& self = *reinterpret_cast<ShellDrop*>(data);
        if (msg == WM_NCDESTROY) self.detach();
        if (msg == WM_DROPFILES) {
            const auto drop = reinterpret_cast<HDROP>(w);
            self.receive(drop);
            DragFinish(drop);
            return 0;
        }
        return DefSubclassProc(hwnd, msg, w, l);
    }

public:
    ShellDrop(QQuickWindow* window, QQuickItem* pane, std::function<void(QStringList, double, double)> action)
        : QObject(window), target(pane), dropped(std::move(action))
    {
        connect(window, &QWindow::visibleChanged, this, [this, window](bool visible) {
            if (visible) attach(window);
            else detach();
        });
        if (window->isVisible()) attach(window);
    }

    ~ShellDrop() override { detach(); }
};

void enableShellDrop(QQuickWindow* window, QQuickItem* pane, std::function<void(QStringList, double, double)> action)
{
    if (window && pane) new ShellDrop(window, pane, std::move(action));
}
}
