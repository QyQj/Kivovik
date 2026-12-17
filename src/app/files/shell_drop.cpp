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

namespace kivovik {
class ShellDrop final : public QObject {
    QPointer<QQuickItem> target;
    std::function<void(QStringList)> dropped;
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
        // Only the visible file window accepts classic Explorer file drops across integrity levels.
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
        if (!target->contains(target->mapFromScene(pos))) return;
        const auto count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
        if (count == 0 || count > 50000) return;
        QStringList paths;
        unsigned chars = 0;
        for (unsigned i = 0; i < count; ++i) {
            const auto size = DragQueryFileW(drop, i, nullptr, 0);
            if (size < 3 || size > 32767 || (chars += size) > 8 * 1024 * 1024) return;
            std::wstring path(size + 1, 0);
            if (DragQueryFileW(drop, i, path.data(), size + 1) != size) return;
            paths.append(QString::fromWCharArray(path.data(), size));
        }
        dropped(paths);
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
    ShellDrop(QQuickWindow* window, QQuickItem* pane, std::function<void(QStringList)> action)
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

void enableShellDrop(QQuickWindow* window, QQuickItem* pane, std::function<void(QStringList)> action)
{
    new ShellDrop(window, pane, std::move(action));
}
}
