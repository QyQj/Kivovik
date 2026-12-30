#include <windows.h>
#include <shellapi.h>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QVersionNumber>
#include <QIcon>
#include <QImage>
#include <QPainter>
#include <QScopeGuard>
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

    Q_INVOKABLE void quit() { exitApplication(ExitReason::user); }

signals:
    void availableChanged();
    void exitingChanged();
    void restoreRequested();
    void disconnectRequested();
    void maintenanceRequested();

private:
    enum class ExitReason { user, maintenance, logoff };

    void exitApplication(ExitReason reason)
    {
        if (std::exchange(quitting, true)) return;
        if (reason == ExitReason::user) emit disconnectRequested();
        if (reason == ExitReason::maintenance) emit maintenanceRequested();
        emit exitingChanged();
        if (checking) {
            // MessageBox runs its own loop. Decline an open update prompt before exiting Qt.
            const auto dialog = GetWindow(icon.hWnd, GW_ENABLEDPOPUP);
            if (dialog && dialog != icon.hWnd && GetWindow(dialog, GW_OWNER) == icon.hWnd) {
                if (const auto no = GetDlgItem(dialog, IDNO))
                    PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(IDNO, BN_CLICKED), reinterpret_cast<LPARAM>(no));
                else
                    PostMessageW(dialog, WM_CLOSE, 0, 0);
            }
        }
        QCoreApplication::quit();
    }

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

    QNetworkAccessManager* updates = nullptr;
    bool checking = false;
    static constexpr qint64 maxReleaseBytes = 256 * 1024;

    void checkForUpdate()
    {
        if (checking || quitting) return;
        if (!updates) updates = new QNetworkAccessManager(this);
        QNetworkRequest request(QUrl(QStringLiteral("https://api.github.com/repos/QyQj/Kivovik/releases/latest")));
        request.setRawHeader("User-Agent", "Kivovik/" + QCoreApplication::applicationVersion().toUtf8());
        request.setTransferTimeout(15000);
        checking = true;
        auto* reply = updates->get(request);
        reply->setReadBufferSize(maxReleaseBytes + 1);
        connect(reply, &QNetworkReply::readyRead, this, [reply] {
            if (reply->bytesAvailable() > maxReleaseBytes) reply->abort();
        });
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            const auto done = qScopeGuard([this] { checking = false; });
            reply->deleteLater();
            if (quitting) return;
            QJsonObject release;
            if (reply->error() == QNetworkReply::NoError && reply->bytesAvailable() <= maxReleaseBytes)
                release = QJsonDocument::fromJson(reply->readAll()).object();
            const auto tag = release.value("tag_name").toString();
            const auto latest = QVersionNumber::fromString(tag.mid(1));
            const auto current = QCoreApplication::applicationVersion();
            QString message;
            if (release.value("draft").toBool(true)
                || release.value("prerelease").toBool(true) || latest.segmentCount() != 3
                || tag != QStringLiteral("v") + latest.toString()) {
                message = QStringLiteral("无法获取最新版本。是否在浏览器中打开 GitHub 发布页？");
            } else if (latest < QVersionNumber::fromString(current) || latest.toString() == current) {
                // A stable tag supersedes a preview with the same numeric version.
                const auto status = QStringLiteral("当前版本 %1 已是最新版本。").arg(current);
                MessageBoxW(icon.hWnd, status.toStdWString().c_str(), L"Kivovik · 检查更新", MB_OK | MB_ICONINFORMATION);
                return;
            } else {
                message = QStringLiteral("当前版本 %1，发现新版本 %2。是否在浏览器中打开 GitHub 发布页下载？"
                                         "\n\n升级会自动退出已安装的 Kivovik 并暂停服务，请先断开远程连接。").arg(current, tag);
            }
            if (MessageBoxW(icon.hWnd, message.toStdWString().c_str(), L"Kivovik · 检查更新",
                            MB_YESNO | MB_ICONQUESTION) == IDYES
                && !quitting && !QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/QyQj/Kivovik/releases/latest"))))
                MessageBoxW(icon.hWnd, L"无法打开浏览器，请访问 github.com/QyQj/Kivovik/releases。", L"Kivovik", MB_ICONERROR);
        });
    }

    void menu()
    {
        const auto popup = CreatePopupMenu();
        if (!popup) return;
        AppendMenuW(popup, MF_STRING, 1, L"打开主窗口");
        AppendMenuW(popup, MF_STRING | (connected ? MF_ENABLED : MF_GRAYED), 2, L"断开连接");
        AppendMenuW(popup, MF_STRING | (checking ? MF_GRAYED : MF_ENABLED), 4,
                    checking ? L"正在检查更新…" : L"检查更新");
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
        if (command == 4) checkForUpdate();
    }

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM w, LPARAM l)
    {
        if (msg == WM_NCCREATE)
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
        auto* self = reinterpret_cast<SystemTray*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self) {
            if (self->taskbarCreated && msg == self->taskbarCreated) self->refresh();
            if (msg == WM_ENDSESSION && w) {
                self->exitApplication(l & ENDSESSION_CLOSEAPP ? ExitReason::maintenance : ExitReason::logoff);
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
