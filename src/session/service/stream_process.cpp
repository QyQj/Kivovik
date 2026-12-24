module;
#include <windows.h>
#include <QCoreApplication>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QSslSocket>
#include <QTimer>

module kivovik.session:stream_process;

import kivovik.host_ipc;
import std;

namespace kivovik::session_detail {
using namespace std::chrono_literals;

// The TLS socket stays in the service. Only already authenticated control
// records go through this local channel. Media never passes through it.
class StreamProcess : public QObject {
public:
    explicit StreamProcess(QSslSocket* control)
        : socket(control), link(host::newTicket(), true)
    {
        server.setSocketOptions(QLocalServer::UserAccessOption);
        server.setMaxPendingConnections(1);
        if (!server.listen("Kivovik.Stream." + QString::fromStdWString(link.ticket())))
            throw std::runtime_error("无法创建串流控制通道。");
        connect(&server, &QLocalServer::newConnection, this, [this] { accept(); });
        connect(&process, &QProcess::finished, this, [this] { failed(); });
        connect(&process, &QProcess::errorOccurred, this, [this] { failed(); });
        connect(socket, &QSslSocket::bytesWritten, this, [this] { readStream(); });
        connect(socket, &QSslSocket::encryptedBytesWritten, this, [this] { readStream(); });
    }

    ~StreamProcess() override
    {
        link.state().closing = true;
        link.state().display.release = true;
        disconnect(&process, nullptr, this, nullptr);
        if (channel) {
            disconnect(channel, nullptr, this, nullptr);
            channel->abort();
        }
        if (process.state() != QProcess::NotRunning && !process.waitForFinished(800)) {
            process.kill();
            process.waitForFinished(500);
        }
    }

    void start(const QJsonObject& description, std::function<void()> ended)
    {
        onEnd = std::move(ended);
        init = QJsonDocument(description).toJson(QJsonDocument::Compact) + '\n';
        process.setStandardInputFile(QProcess::nullDevice());
        process.setStandardOutputFile(QProcess::nullDevice());
        process.setStandardErrorFile(QProcess::nullDevice());
        process.start(QCoreApplication::applicationDirPath() + "/KivovikStream.exe",
                      {"--session", QString::fromStdWString(link.ticket())});
        if (!process.waitForStarted(3000)) throw std::runtime_error("无法启动串流进程。");
        link.state().stream = host::ProcessId(process.processId());
        started = GetTickCount64();
    }

    host::Connection& state() const { return link.state(); }

    void update()
    {
        const auto tick = state().brokerTick.load();
        const auto now = GetTickCount64();
        if (!tick && !brokerStarted && now >= nextStart) {
            brokerStarted = host::startBroker(link.ticket());
            nextStart = now + 150;
        }
        if (((!channel || !tick) && now - started > 12000) || (tick && now - tick > 5000)) failed();
    }

    void readControl()
    {
        if (channel) pump(*socket, *channel, 0);
    }

private:
    QSslSocket* socket;
    host::ConnectionLink link;
    QLocalServer server;
    QProcess process;
    QLocalSocket* channel{};
    QByteArray init;
    std::function<void()> onEnd;
    bool brokerStarted{};
    ULONGLONG started{}, nextStart{};

    void failed()
    {
        if (auto action = std::exchange(onEnd, {}))
            QTimer::singleShot(0, this, std::move(action));
    }

    void accept()
    {
        auto* local = server.nextPendingConnection();
        ULONG pid{};
        if (!local || !GetNamedPipeClientProcessId(reinterpret_cast<HANDLE>(local->socketDescriptor()), &pid)
            || !pid || pid != state().stream.load() || channel) {
            if (local) local->deleteLater();
            return;
        }
        channel = local;
        local->setParent(this);
        server.close();
        connect(local, &QLocalSocket::readyRead, this, [this] { readStream(); });
        connect(local, &QLocalSocket::bytesWritten, this, [this] { readControl(); });
        connect(local, &QLocalSocket::disconnected, this, [this] { readStream(); failed(); });
        local->setReadBufferSize(512 * 1024);
        socket->setReadBufferSize(256 * 1024);
        if (local->write(init) != init.size()) return failed();
        init.clear();
        readControl();
    }

    void readStream()
    {
        if (channel) pump(*channel, *socket, socket->encryptedBytesToWrite());
    }

    void pump(QIODevice& source, QIODevice& target, qint64 pending)
    {
        const auto limit = 256 * 1024 - target.bytesToWrite() - pending;
        if (limit <= 0 || !source.bytesAvailable()) return;
        const auto bytes = source.read(std::min(source.bytesAvailable(), limit));
        if (bytes.isEmpty() || target.write(bytes) != bytes.size()) failed();
    }
};
}
