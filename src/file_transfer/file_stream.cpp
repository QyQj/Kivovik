module;
#include <QHostAddress>
#include <QNetworkProxy>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QtEndian>

module kivovik.session:file_stream;

import :file_progress;
import :file_paths;
import std;

namespace kivovik::files {
constexpr unsigned chunkBytes = 64 * 1024;
constexpr unsigned maxEntries = 50000;
constexpr auto maxTransfer = 1ull << 50;

class FileStream {
    QSslSocket socket;
    bool controller = false;

    void requireIo(bool ok, const char* error)
    {
        if (ok) return;
        if (controller && socket.state() != QAbstractSocket::ConnectedState) progress.awaitRejection();
        throw std::runtime_error(error);
    }

    void drain(qint64 limit)
    {
        int idle = 0;
        while (socket.bytesToWrite() + socket.encryptedBytesToWrite() > limit) {
            progress.checkpoint();
            if (socket.waitForBytesWritten(100)) idle = 0;
            else {
                requireIo(socket.state() == QAbstractSocket::ConnectedState, "文件通道已断开。");
                check(++idle < 150, "文件通道发送超时。");
            }
        }
    }

public:
    Progress& progress;

    explicit FileStream(Progress& value) : progress(value) {}

    void connect(const QSslConfiguration& config, const QSslCertificate& peer,
                 const QHostAddress& address, quint16 port, qintptr descriptor, const QByteArray& token)
    {
        socket.setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
        socket.setReadBufferSize(chunkBytes * 4);
        socket.setSslConfiguration(config);
        QObject::connect(&socket, &QSslSocket::sslErrors, &socket, [this, peer](const QList<QSslError>& errors) {
            if (socket.peerCertificate() == peer && std::ranges::all_of(errors, [](const auto& e) {
                    return e.error() == QSslError::SelfSignedCertificate || e.error() == QSslError::CertificateUntrusted
                        || e.error() == QSslError::UnableToGetLocalIssuerCertificate
                        || e.error() == QSslError::UnableToVerifyFirstCertificate || e.error() == QSslError::HostNameMismatch;
                })) socket.ignoreSslErrors(errors);
        });
        controller = descriptor == -1;
        if (!controller) {
            check(socket.setSocketDescriptor(descriptor) && socket.peerAddress() == address, "文件连接来源不符。");
            socket.startServerEncryption();
        } else socket.connectToHostEncrypted(address.toString(), port);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
        while (!socket.isEncrypted() && !progress.cancelled && std::chrono::steady_clock::now() < deadline) {
            if (socket.waitForEncrypted(100) || socket.state() == QAbstractSocket::UnconnectedState) break;
        }
        check(socket.isEncrypted() && !peer.isNull() && socket.peerCertificate() == peer, "文件通道设备认证失败。");
        socket.setSocketOption(QAbstractSocket::LowDelayOption, 1);
        if (!controller) check(read(token.size()) == token, "文件任务与当前会话不符。");
        else write(token);
    }

    void write(const QByteArray& bytes)
    {
        progress.checkpoint();
        drain(chunkBytes * 3);
        requireIo(socket.write(bytes) == bytes.size(), "文件通道写入失败。");
    }

    QByteArray read(qsizetype size)
    {
        drain(0);
        QByteArray bytes(size, Qt::Uninitialized);
        qsizetype count = 0;
        int idle = 0;
        while (count < size) {
            progress.checkpoint();
            if (!socket.bytesAvailable() && !socket.waitForReadyRead(100)) {
                requireIo(socket.state() == QAbstractSocket::ConnectedState, "文件通道已断开。");
                check(++idle < 150, "文件通道接收超时。");
                continue;
            }
            const auto n = socket.read(bytes.data() + count, size - count);
            requireIo(n > 0, "文件通道读取失败。");
            count += n;
            idle = 0;
        }
        return bytes;
    }

    void put(quint64 value)
    {
        const auto wire = qToBigEndian(value);
        write(QByteArray::fromRawData(reinterpret_cast<const char*>(&wire), sizeof(wire)));
    }
    quint64 number(quint64 maximum)
    {
        const auto n = qFromBigEndian<quint64>(read(sizeof(quint64)).constData());
        check(n <= maximum, "文件数据长度超出允许范围。");
        return n;
    }

    void text(const QString& value)
    {
        auto bytes = value.toUtf8();
        check(bytes.size() <= 65536, "路径过长。");
        put(bytes.size());
        if (!bytes.isEmpty()) write(bytes);
    }

    QString text()
    {
        const auto bytes = read(number(65536));
        const auto value = QString::fromUtf8(bytes);
        check(value.toUtf8() == bytes, "无效的文件名编码。");
        return value;
    }

    void flush() { drain(0); }
};
}
