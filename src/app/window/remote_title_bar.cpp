module;
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QVariant>

module kivovik.remote_title_bar;

namespace kivovik {

class RemoteTitleBarEvents final : public QObject {
public:
    RemoteTitleBarEvents(QQuickWindow* window, QQuickItem* dragRegion, QQuickItem* maximizeButton)
        : QObject(window), window(window), dragRegion(dragRegion), maximizeButton(maximizeButton)
    {
        connect(window, &QWindow::visibleChanged, this, [this](bool visible) {
            if (visible) attach();
            else detach();
        });
        if (window->isVisible()) attach();
    }

    ~RemoteTitleBarEvents() override { detach(); }

private:
    QQuickWindow* window;
    QPointer<QQuickItem> dragRegion;
    QPointer<QQuickItem> maximizeButton;
    HWND handle = nullptr;
    bool hovering = false;

    void attach()
    {
        handle = reinterpret_cast<HWND>(window->winId());
        if (!SetWindowSubclass(handle, dispatch, 1, reinterpret_cast<DWORD_PTR>(this))) {
            handle = nullptr;
            qWarning("Cannot attach remote title bar to the Windows window.");
        }
    }

    void detach()
    {
        if (!handle) return;
        RemoveWindowSubclass(handle, dispatch, 1);
        handle = nullptr;
        updateHover(false);
    }

    void updateHover(bool inside)
    {
        if (hovering == inside) return;
        hovering = inside;
        if (maximizeButton) maximizeButton->setProperty("nativeHovered", inside);
        if (inside) {
            TRACKMOUSEEVENT tracking{sizeof(TRACKMOUSEEVENT), TME_NONCLIENT | TME_LEAVE, handle, 0};
            TrackMouseEvent(&tracking);
        }
    }

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT message, WPARAM hit, LPARAM position,
                                     UINT_PTR, DWORD_PTR data)
    {
        auto& bar = *reinterpret_cast<RemoteTitleBarEvents*>(data);
        switch (message) {
        case WM_NCDESTROY:
            bar.detach();
            break;
        case WM_NCMOUSELEAVE:
            bar.updateHover(false);
            break;
        case WM_NCMOUSEMOVE:
            bar.updateHover(hit == HTMAXBUTTON);
            break;
        case WM_NCRBUTTONDOWN:
            if (hit == HTCAPTION) return 0;
            break;
        case WM_NCRBUTTONUP:
            if (hit == HTCAPTION) {
                const auto menu = GetSystemMenu(hwnd, FALSE);
                if (!menu) break;
                const auto command = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                    GET_X_LPARAM(position), GET_Y_LPARAM(position), hwnd, nullptr);
                if (command) PostMessageW(hwnd, WM_SYSCOMMAND, command, 0);
                return 0;
            }
            break;
        case WM_NCHITTEST:
        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK: {
            if (bar.window->visibility() == QWindow::FullScreen) break;
            if (!bar.dragRegion || !bar.maximizeButton || bar.window->property("controlCenterVisible").toBool())
                break;
            POINT point{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
            if (!ScreenToClient(hwnd, &point)) break;
            if (message == WM_NCHITTEST) {
                const auto scene = QPointF(point.x, point.y) / bar.window->devicePixelRatio();
                if (bar.maximizeButton->contains(bar.maximizeButton->mapFromScene(scene)))
                    return HTMAXBUTTON;
                if (bar.dragRegion->contains(bar.dragRegion->mapFromScene(scene)))
                    return HTCAPTION;
            } else if (hit == HTMAXBUTTON) {
                // Windows handles Snap on hover. Qt grabs the mouse and handles release.
                bar.updateHover(false);
                return SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(point.x, point.y));
            }
            break;
        }
        }
        return DefSubclassProc(hwnd, message, hit, position);
    }
};

void installRemoteTitleBar(QQuickWindow* window, QQuickItem* dragRegion, QQuickItem* maximizeButton)
{
    new RemoteTitleBarEvents(window, dragRegion, maximizeButton);
}

}
