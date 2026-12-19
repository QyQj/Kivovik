#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QPointer>
#include <QThreadPool>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QVariant>

import std;
import kivovik.app;
import kivovik.session;
import kivovik.shell_drop;
import kivovik.file_window_device;

using namespace kivovik;

class FilePanel final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList local MEMBER local NOTIFY localChanged)
    Q_PROPERTY(QVariantList remote MEMBER remote NOTIFY remoteChanged)
    Q_PROPERTY(QString localPath MEMBER localPath NOTIFY localChanged)
    Q_PROPERTY(QString remotePath MEMBER remotePath NOTIFY remoteChanged)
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

    bool busy() const { return timer.isActive() || readingLocal; }
    QString currentError() const { return error.isEmpty() ? localError : error; }
    Q_INVOKABLE QString localName(const QUrl& url) const { return url.toLocalFile(); }

    Q_INVOKABLE void openWindow(QQuickWindow* window)
    {
        if (opening || view.state != SessionState::controlling) return;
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
        next.limitMbps = unsigned(limitMbps);
        start(std::move(next));
    }

    Q_INVOKABLE void reset()
    {
        ++serial;
        timer.stop();
        noticeTimer.stop();
        directNotice.clear();
        remotePath.clear();
        remote.clear();
        request = {};
        firstRemoteListing = true;
        task.clear();
        error.clear();
        emit remoteChanged();
        emit taskChanged();
    }

    Q_INVOKABLE void listLocal(QString path)
    {
        if (busy()) return;
        if (path.isEmpty()) path = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
        readingLocal = true;
        emit taskChanged();
        localWorker.start([this, path = QDir::cleanPath(path)] {
            QVariantList entries;
            QString failure;
            try {
                for (const auto& file : listLocalFiles(path.toStdWString()))
                    entries.append(entry(QString::fromStdWString(file.name), file.directory, file.size));
            } catch (const std::exception& e) {
                failure = QString::fromUtf8(e.what());
            }
            QMetaObject::invokeMethod(this, [this, path, entries = std::move(entries), failure]() mutable {
                readingLocal = false;
                localError = failure;
                if (failure.isEmpty()) {
                    if (localPath != path) discardRetry();
                    localPath = path;
                    local = std::move(entries);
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
               .openDesktop = firstRemoteListing && path.isEmpty()});
    }

    Q_INVOKABLE void transfer(bool upload, const QStringList& names, int limit, bool external = false)
    {
        if (busy() || names.isEmpty()) return;
        FileRequest next{upload ? FileOperation::upload : FileOperation::download,
                         remotePath.toStdWString(), localPath.toStdWString(), {}, unsigned(limit)};
        for (const auto& name : names) {
            const auto path = upload && !external ? QDir(localPath).filePath(name) : name;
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
    QTimer timer, noticeTimer;
    QString directNotice;
    int limitMbps = 8;
    QThreadPool localWorker;
    // The engine destroys its windows before their bridge and the device it owns.
    std::optional<FileWindowDevice> graphics;
    bool opening = false;
    bool readingLocal = false;
    bool polling = false;
    unsigned serial = 0;
    bool firstRemoteListing = true;
    QString localPath, remotePath, localError, error;
    QVariantList local, remote;
    QVariantMap task;
    FileRequest request;

    static void present(QQuickWindow* window)
    {
        if (!window->isVisible() || window->visibility() == QWindow::Minimized) window->showNormal();
        window->raise();
        window->requestActivate();
    }

    static QVariantMap entry(QString name, bool folder, qint64 size)
    {
        return {{"name", name}, {"folder", folder}, {"size", folder ? QString{} : QLocale().formattedDataSize(size)}};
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
            directNotice = accepted ? tr("正在连接文件通道…") : tr("无法开始传输，请检查剪贴板和目标目录。");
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
            if (complete && value.entries) {
                firstRemoteListing = false;
                const auto path = QString::fromStdWString(value.remoteDirectory);
                if (remotePath != path) discardRetry();
                remotePath = path;
                remote.clear();
                for (const auto& item : *value.entries)
                    remote.append(entry(QString::fromStdWString(item.name), item.directory, item.size));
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
            if (complete && value.operation == FileOperation::download && !localPath.isEmpty()) listLocal(localPath);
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
