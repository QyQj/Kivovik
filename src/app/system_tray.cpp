#include <windows.h>
#include <shellapi.h>
#include <QGuiApplication>
#include <QIcon>
#include <QImage>
#include <QPainter>
#include <QTimer>
#include <QWindow>

import std;
import kivovik.app;

namespace {
constexpr wchar_t trayWindowClass[] = L"Kivovik.Tray";
constexpr UINT restoreWindowMessage = WM_APP + 58;
}

void restoreExistingInstance()
{
    const auto tray = FindWindowW(trayWindowClass, nullptr);
    if (!tray) return;
    DWORD processId = 0;
    if (GetWindowThreadProcessId(tray, &processId)) AllowSetForegroundWindow(processId);
    PostMessageW(tray, restoreWindowMessage, 0, 0);
}

class SystemTray final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY availableChanged)
    Q_PROPERTY(bool exiting READ exiting NOTIFY exitingChanged)
public:
    explicit SystemTray(QObject* parent) : QObject(parent)
    {
        WNDCLASSW type{};
        type.hInstance = GetModuleHandleW(nullptr);
        type.lpfnWndProc = dispatch;
        type.lpszClassName = trayWindowClass;
        if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
        icon.cbSize = sizeof(icon);
        icon.hWnd = CreateWindowExW(WS_EX_TOOLWINDOW, type.lpszClassName, L"", WS_POPUP,
                                    0, 0, 0, 0, nullptr, nullptr, type.hInstance, this);
        if (!icon.hWnd) return;
        ChangeWindowMessageFilterEx(icon.hWnd, restoreWindowMessage, MSGFLT_ALLOW, nullptr);
        taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
        if (taskbarCreated) ChangeWindowMessageFilterEx(icon.hWnd, taskbarCreated, MSGFLT_ALLOW, nullptr);
        icon.uID = 1;
        icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        icon.uCallbackMessage = callback;
        connect(&retry, &QTimer::timeout, this, [this] { refresh(); });
        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { remove(); });
        updateStatus(false, false);
    }

    ~SystemTray() override
    {
        remove();
        if (icon.hWnd) DestroyWindow(icon.hWnd);
        if (icon.hIcon) DestroyIcon(icon.hIcon);
    }

    bool available() const { return registered; }
    bool exiting() const { return quitting; }

    Q_INVOKABLE void updateStatus(bool active, bool hosting)
    {
        connected = active;
        const auto previous = std::exchange(icon.hIcon, statusIcon(active, hosting));
        wcscpy_s(icon.szTip, !active ? L"Kivovik · 回映 · 未连接" :
                 hosting ? L"Kivovik · 正在共享桌面" : L"Kivovik · 正在控制远端");
        refresh();
        if (previous) DestroyIcon(previous);
    }

    Q_INVOKABLE void quit()
    {
        if (std::exchange(quitting, true)) return;
        emit exitingChanged();
        // Only the explicit Disconnect command may end a service-owned session.
        QCoreApplication::quit();
    }

signals:
    void availableChanged();
    void exitingChanged();
    void restoreRequested();
    void disconnectRequested();

private:
    static constexpr UINT callback = WM_APP + 57;
    UINT taskbarCreated = 0;
    NOTIFYICONDATAW icon{};
    QTimer retry;
    bool registered = false;
    bool quitting = false;
    bool connected = false;

    static HICON statusIcon(bool active, bool hosting)
    {
        const int side = std::max(16, GetSystemMetrics(SM_CXSMICON));
        QImage image(side, side, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        QGuiApplication::windowIcon().paint(&painter, image.rect());
        painter.scale(side / 16.0, side / 16.0);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(QColor(12, 38, 63), 1));
        painter.setBrush(active ? (hosting ? QColor(252, 185, 45) : QColor(83, 227, 147))
                                : QColor(189, 197, 206));
        painter.drawEllipse(QPointF(12, 12), 3.3, 3.3);
        painter.end();
        return image.toHICON();
    }

    void remove()
    {
        retry.stop();
        if (std::exchange(registered, false)) Shell_NotifyIconW(NIM_DELETE, &icon);
    }

    void refresh()
    {
        if (quitting || !icon.hWnd) return;
        const bool ok = Shell_NotifyIconW(NIM_MODIFY, &icon) || Shell_NotifyIconW(NIM_ADD, &icon);
        if (ok) retry.stop();
        else retry.start(3000);
        if (std::exchange(registered, ok) != ok) emit availableChanged();
    }

    void menu()
    {
        const auto popup = CreatePopupMenu();
        if (!popup) return;
        AppendMenuW(popup, MF_STRING, 1, L"打开主窗口");
        AppendMenuW(popup, MF_STRING | (connected ? MF_ENABLED : MF_GRAYED), 2, L"断开连接");
        AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(popup, MF_STRING, 3, L"退出 Kivovik");
        POINT point{};
        GetCursorPos(&point);
        SetForegroundWindow(icon.hWnd);
        const auto command = TrackPopupMenuEx(popup, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                              point.x, point.y, icon.hWnd, nullptr);
        DestroyMenu(popup);
        PostMessageW(icon.hWnd, WM_NULL, 0, 0);
        if (command == 1) emit restoreRequested();
        if (command == 2 && connected) emit disconnectRequested();
        if (command == 3) quit();
    }

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM w, LPARAM l)
    {
        if (msg == WM_NCCREATE)
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
        auto* self = reinterpret_cast<SystemTray*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self) {
            if (self->taskbarCreated && msg == self->taskbarCreated) self->refresh();
            if (msg == WM_ENDSESSION && w) {
                self->quit();
                return 0;
            }
            if (msg == restoreWindowMessage) {
                if (!self->quitting) emit self->restoreRequested();
                return 0;
            }
            if (msg == callback) {
                if (l == WM_LBUTTONUP || l == NIN_KEYSELECT) emit self->restoreRequested();
                if (l == WM_RBUTTONUP) self->menu();
                return 0;
            }
        }
        return DefWindowProcW(hwnd, msg, w, l);
    }
};

QObject* createSystemTray(QObject* parent) { return new SystemTray(parent); }

#include "system_tray.moc"
