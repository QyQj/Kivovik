module;
#include <QHostAddress>
#include <QNetworkProxy>
#include <QSslSocket>
#include <QSslConfiguration>
#include <QThread>

module kivovik.session:file_channel;

import :file_stream;
import :file_progress;
import :file_exchange;
import :listener;
import kivovik.files;
import std;

namespace kivovik::files {
class Channel {
    std::unique_ptr<QThread> thread;

public:
    Listener listener;
    std::shared_ptr<Progress> progress;
    FileRequest request;
    QByteArray id, token;
    std::chrono::steady_clock::time_point deadline{}, nextSample{};
    bool reported = false;

    Channel() { listener.setProxy(QNetworkProxy(QNetworkProxy::NoProxy)); }
    ~Channel() { close(); }

    void close()
    {
        listener.close();
        if (progress) progress->cancel();
        if (thread) {
            thread->wait();
            thread.reset();
        }
        progress.reset();
        id.clear();
        token.clear();
        request = {};
    }

    bool busy() const { return progress && !progress->cancelled && progress->snapshot().busy(); }

    void prepare(FileRequest task, const QByteArray& transferId)
    {
        close();
        request = std::move(task);
        id = transferId;
        progress = std::make_shared<Progress>(request.operation);
        deadline = std::chrono::steady_clock::now() + 10s;
        nextSample = {};
        reported = false;
    }

    void cancel()
    {
        listener.close();
        if (!progress) return;
        progress->cancel();
        if (!thread) progress->finish(FileState::cancelled);
    }

    void run(QSslSocket* control, quint16 port, qintptr descriptor = -1)
    {
        deadline = {};
        thread.reset(QThread::create([job = progress, task = std::move(request),
                                      secret = token, port, descriptor, address = control->peerAddress(),
                                      config = control->sslConfiguration(), cert = control->peerCertificate()] {
            try {
                FileStream stream(*job);
                stream.connect(config, cert, address, port, descriptor, secret);
                job->checkpoint();
                if (descriptor == -1) clientExchange(stream, task);
                else hostExchange(stream, task);
                job->finish(FileState::complete);
            } catch (const std::exception& failure) {
                job->finish(FileState::failed, QString::fromUtf8(failure.what()).toStdWString());
            }
        }));
        thread->start();
    }
};
}
