#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QPointer>
#include <QThreadPool>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>
#include <QVariant>

import std;
import kivovik.app;
import kivovik.session;
import kivovik.shell_drop;
import kivovik.drag_out;
import kivovik.file_window_device;
import kivovik.file_pane_data;

using namespace kivovik;

class FilePanel final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList local READ local NOTIFY localChanged)
    Q_PROPERTY(QVariantList remote READ remote NOTIFY remoteChanged)
    Q_PROPERTY(QString localPath READ localPath NOTIFY localChanged)
    Q_PROPERTY(QString remotePath READ remotePath NOTIFY remoteChanged)
    Q_PROPERTY(QVariantMap localLocations READ localLocations NOTIFY localChanged)
    Q_PROPERTY(QVariantMap remoteLocations READ remoteLocations NOTIFY remoteChanged)
    Q_PROPERTY(QVariantMap task MEMBER task NOTIFY taskChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY taskChanged)
    Q_PROPERTY(bool opening MEMBER opening NOTIFY openingChanged)
    Q_PROPERTY(QString error READ currentError NOTIFY taskChanged)
    Q_PROPERTY(int limitMbps MEMBER limitMbps)
    Q_PROPERTY(QString directNotice MEMBER directNotice NOTIFY taskChanged)

public:
    FilePanel(SessionService& service, const SessionStatus& view, QObject* parent)
        : QObject(parent), service(service), view(view)
    {
        noticeTimer.setSingleShot(true);
        connect(&noticeTimer, &QTimer::timeout, this, [this] {
            directNotice.clear();
            emit taskChanged();
        });
        connect(&timer, &QTimer::timeout, this, [this] {
            if (polling) return;
            polling = true;
            this->service.post([this, epoch = serial](Session& current) {
                auto value = current.fileProgress();
                QMetaObject::invokeMethod(this, [this, value = std::move(value), epoch] {
                    polling = false;
                    if (epoch == serial) display(value);
                }, Qt::QueuedConnection);
            });
        });
    }

    ~FilePanel() override { localWorker.waitForDone(); }

    const QVariantList& local() const { return localPane.entries; }
    const QVariantList& remote() const { return remotePane.entries; }
    const QString& localPath() const { return localPane.path; }
    const QString& remotePath() const { return remotePane.path; }
    const QVariantMap& localLocations() const { return localPane.locations; }
    const QVariantMap& remoteLocations() const { return remotePane.locations; }
    bool busy() const { return timer.isActive() || readingLocal; }
    QString currentError() const { return error.isEmpty() ? localError : error; }
    Q_INVOKABLE QString localName(const QUrl& url) const { return url.toLocalFile(); }

    Q_INVOKABLE void openWindow(QQuickWindow* window)
    {
        if (!window || opening || view.state != SessionState::controlling) return;
        if (graphics || !FileWindowDevice::canPrepare()) {
            present(window);
            return;
        }
        opening = true;
        emit openingChanged();
        localWorker.start([this, target = QPointer<QQuickWindow>(window), trace = view.traceId] {
            FileWindowDevice prepared;
            QMetaObject::invokeMethod(this, [this, target, trace, prepared = std::move(prepared)]() mutable {
                if (target) {
                    graphics.emplace(std::move(prepared));
                    graphics->install(target);
                    if (view.state == SessionState::controlling && trace == view.traceId)
                        present(target);
                }
                opening = false;
                emit openingChanged();
            }, Qt::QueuedConnection);
        });
    }

    Q_INVOKABLE void observeDrop(QQuickWindow* window, QQuickItem* target)
    {
        enableShellDrop(window, target, [this](QStringList paths, double, double) {
            if (!busy()) emit externalFiles(paths);
        });
    }

    Q_INVOKABLE void observeDesktopDrop(QQuickWindow* window, QQuickItem* target)
    {
        enableShellDrop(window, target, [this](QStringList paths, double x, double y) {
            if (!busy()) emit desktopFiles(paths, x, y);
        });
    }

    Q_INVOKABLE void previewDrag(const QString& path, int count, int x, int y)
    {
        FileDrag preview;
        if (count > 0 && !busy()) {
            preview.x = x;
            preview.y = y;
            preview.count = unsigned(count);
            preview.firstName = QFileInfo(path).fileName().toStdWString();
        }
        service.post([session = view.clipboardSession, preview = std::move(preview)](Session& current) mutable {
            current.previewFileDrag(session, std::move(preview));
        });
    }

    Q_INVOKABLE bool beginDragOut(int x, int y) { return !busy() && dragOut.begin(x, y); }
    Q_INVOKABLE void finishDragOut(bool drop) { dragOut.finish(drop && !busy()); }

    Q_INVOKABLE void dropFiles(const QStringList& paths, int x, int y)
    {
        FileRequest next{.operation = FileOperation::upload, .target = FileTarget::drop, .dropX = x, .dropY = y};
        for (const auto& path : paths) next.names.push_back(path.toStdWString());
        direct(std::move(next));
    }

    void direct(FileRequest next)
    {
        if (view.state != SessionState::controlling || view.recovery != RecoveryStage::none) return;
        if (!view.directFiles || busy()) {
            directNotice = busy() ? tr("有文件任务正在进行，请稍后重试。") : tr("请更新被控端或使用文件传输窗口。");
            noticeTimer.start(5000);
            emit taskChanged();
            return;
        }
        if (next.operation == FileOperation::download && next.localDirectory.empty()) {
            directNotice = next.target == FileTarget::drop
                ? tr("获取放置目录失败或超时，请拖到本机桌面或资源管理器的可写目录。")
                : tr("获取粘贴目录失败或超时，请在本机桌面或资源管理器的可写目录中重试。");
            noticeTimer.start(5000);
            emit taskChanged();
            return;
        }
        next.limitMbps = unsigned(limitMbps);
        start(std::move(next));
    }

    Q_INVOKABLE void reset()
    {
        dragOut.cancel();
        ++serial;
        timer.stop();
        noticeTimer.stop();
        directNotice.clear();
        ++localEpoch;
        readingLocal = false;
        localPane = {};
        remotePane = {};
        localError.clear();
        request = {};
        task.clear();
        error.clear();
        emit localChanged();
        emit remoteChanged();
        emit taskChanged();
    }

    Q_INVOKABLE void listLocal(QString path)
    {
        if (busy()) return;
        readingLocal = true;
        emit taskChanged();
        const bool desktop = !localPane.loaded && path.isEmpty();
        const bool refresh = localPane.refreshLocations(path);
        localWorker.start([this, path = path.isEmpty() ? path : QDir::cleanPath(path), desktop, refresh,
                           locations = localPane.locations, epoch = localEpoch] {
            FilePaneData pane;
            QString failure;
            try {
                pane = FilePaneData(listLocalFiles(path.toStdWString(), desktop, refresh), locations);
            } catch (const std::exception& e) {
                failure = QString::fromUtf8(e.what());
            }
            QMetaObject::invokeMethod(this, [this, epoch, pane = std::move(pane), failure]() mutable {
                if (epoch != localEpoch) return;
                readingLocal = false;
                localError = failure;
                if (failure.isEmpty()) {
                    if (localPane.path != pane.path) discardRetry();
                    localPane = std::move(pane);
                    emit localChanged();
                }
                emit taskChanged();
            }, Qt::QueuedConnection);
        });
    }

    Q_INVOKABLE void listRemote(QString path)
    {
        if (timer.isActive()) return;
        start({.operation = FileOperation::list, .remoteDirectory = path.toStdWString(),
               .openDesktop = !remotePane.loaded && path.isEmpty(),
               .includeLocations = remotePane.refreshLocations(path)});
    }

    Q_INVOKABLE void transfer(bool upload, const QStringList& names, int limit, bool external = false)
    {
        if (busy() || names.isEmpty()) return;
        FileRequest next{upload ? FileOperation::upload : FileOperation::download,
                         remotePath().toStdWString(), localPath().toStdWString(), {}, unsigned(limit)};
        for (const auto& name : names) {
            const auto path = upload && !external ? QDir(localPath()).filePath(name) : name;
            next.names.push_back(path.toStdWString());
        }
        start(std::move(next));
    }

    Q_INVOKABLE void pause(bool paused) { service.post([paused](Session& s) { s.pauseFiles(paused); }); }
    Q_INVOKABLE void cancel() { service.post([](Session& s) { s.cancelFiles(); }); }
    Q_INVOKABLE void retry(int limit)
    {
        if (busy() || !task.value("retry").toBool() || request.names.empty()) return;
        request.limitMbps = unsigned(limit);
        start(request);
    }

signals:
    void openingChanged();
    void localChanged();
    void remoteChanged();
    void taskChanged();
    void externalFiles(QStringList paths);
    void desktopFiles(QStringList paths, double x, double y);
    void uploaded();

private:
    SessionService& service;
    const SessionStatus& view;
    DragOut dragOut{service, view, [this](FileRequest request) { direct(std::move(request)); }};
    QTimer timer, noticeTimer;
    QString directNotice;
    int limitMbps = 8;
    QThreadPool localWorker;
    // The engine destroys its windows before their bridge and the device it owns.
    std::optional<FileWindowDevice> graphics;
    bool opening = false;
    bool readingLocal = false;
    bool polling = false;
    unsigned serial = 0, localEpoch = 0;
    FilePaneData localPane, remotePane;
    QString localError, error;
    QVariantMap task;
    FileRequest request;

    static void present(QQuickWindow* window)
    {
        if (!window->isVisible() || window->visibility() == QWindow::Minimized) window->showNormal();
        window->raise();
        window->requestActivate();
    }

    void discardRetry()
    {
        if (task.value("retry").toBool()) {
            task.clear();
            request = {};
        }
    }

    void start(FileRequest next)
    {
        bool accepted = false;
        service.call([&, trace = view.traceId](Session& s) {
            if (trace == s.status().traceId) accepted = s.startFiles(next);
        });
        if (next.target != FileTarget::directory) {
            directNotice = accepted ? tr("正在连接文件通道…")
                : next.target == FileTarget::drop ? tr("无法开始传输，请检查放置位置并重新拖动。")
                : tr("无法开始传输，请检查剪贴板和目标目录。");
            if (accepted) noticeTimer.stop();
            else noticeTimer.start(5000);
        }
        if (!accepted) {
            error = tr("无法启动传输，请检查远控连接或稍后重试。");
        } else {
            if (next.operation != FileOperation::list) {
                request = std::move(next);
                task.clear();
            }
            ++serial;
            error.clear();
            timer.start(160);
        }
        emit taskChanged();
    }

    void display(const FileProgress& value)
    {
        if (!value.busy()) timer.stop();
        const bool complete = value.state == FileState::complete;
        error = QString::fromStdWString(value.error);
        if (value.operation == FileOperation::list) {
            if (complete && value.listing) {
                FilePaneData pane(*value.listing, remotePane.locations);
                if (remotePane.path != pane.path) discardRetry();
                remotePane = std::move(pane);
                emit remoteChanged();
            }
        } else {
            auto name = QString::fromStdWString(value.name);
            if (name.isEmpty() && !request.names.empty()) name = QFileInfo(QString::fromStdWString(request.names[0])).fileName();
            const bool paused = value.state == FileState::paused;
            const auto rate = value.bytesPerSecond;
            const auto remaining = rate ? qint64((value.total - value.done) / rate) : 0;
            const QString state = complete ? tr("已完成") : paused ? tr("已暂停")
                : value.state == FileState::cancelled ? tr("已取消") : value.state == FileState::failed ? tr("失败")
                : value.state == FileState::connecting ? tr("正在连接") : tr("传输中");
            task = {{"name", name}, {"operation", value.operation == FileOperation::upload ? tr("上传") : tr("下载")},
                    {"paused", paused}, {"running", value.busy()}, {"retry", !complete && !value.busy() && request.target == FileTarget::directory},
                    {"retained", value.retainedKnown ? int(value.retained) : -1},
                    {"percent", complete ? 1.0 : value.total ? double(value.done) / value.total : 0.0},
                    {"size", QLocale().formattedDataSize(value.total)}, {"speed", QLocale().formattedDataSize(rate)},
                    {"remaining", rate ? tr("剩余 %1 秒").arg(remaining) : tr("估算中")}, {"state", state}};
            if (request.target != FileTarget::directory) {
                const auto percent = int(100 * task.value("percent").toDouble());
                directNotice = error.isEmpty() ? tr("%1%2 %3% · %4").arg(task.value("operation").toString(), state)
                    .arg(percent).arg(name) : error;
                if (!value.busy()) noticeTimer.start(6000);
            }
            if (complete && value.operation == FileOperation::download && !localPath().isEmpty()) listLocal(localPath());
            if (complete && value.operation == FileOperation::upload) emit uploaded();
        }
        emit taskChanged();
    }
};

void startDirectTransfer(QObject* panel, FileRequest request)
{
    static_cast<FilePanel*>(panel)->direct(std::move(request));
}

QObject* createFilePanel(SessionService& session, const SessionStatus& view, QObject* parent)
{
    return new FilePanel(session, view, parent);
}

#include "file_panel.moc"
