module;
#include <QHostAddress>
#include <QNetworkProxy>
#include <QSslSocket>
#include <QSslConfiguration>
#include <QThreadPool>

module kivovik.session:file_channel;

import :file_stream;
import :file_progress;
import :file_exchange;
import :listener;
import kivovik.files;
import std;

namespace kivovik::files {
class Channel {
    bool workerStarted = false;

public:
    Listener listener;
    std::shared_ptr<Progress> progress;
    FileRequest request;
    QByteArray id, token;
    std::chrono::steady_clock::time_point deadline{}, nextSample{};
    bool reported = false;
    bool uploadReceipt = false;

    Channel() { listener.setProxy(QNetworkProxy(QNetworkProxy::NoProxy)); }
    ~Channel() { close(); }

    void close()
    {
        listener.close();
        if (progress) progress->cancel();
        workerStarted = false;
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
        uploadReceipt = false;
    }

    void cancel()
    {
        listener.close();
        if (!progress) return;
        progress->cancel();
        if (!workerStarted) progress->finish(FileState::cancelled);
    }

    void reject(std::wstring reason, int retained)
    {
        listener.close();
        progress->reject(std::move(reason), retained);
        if (!workerStarted) progress->finish(FileState::failed);
    }

    void run(QSslSocket* control, quint16 port, qintptr descriptor = -1)
    {
        deadline = {};
        // Each generation owns its socket and progress until its last blocking I/O returns.
        workerStarted = true;
        auto exchange = [job = progress, task = std::move(request), secret = token, port, descriptor,
                         receipt = uploadReceipt, address = control->peerAddress(),
                         config = control->sslConfiguration(), cert = control->peerCertificate()]() mutable {
            try {
                FileStream stream(*job);
                stream.connect(config, cert, address, port, descriptor, secret);
                job->checkpoint();
                if (descriptor == -1) clientExchange(stream, task);
                else hostExchange(stream, task);
                job->finish(FileState::complete);
            } catch (const std::exception& failure) {
                auto error = QString::fromUtf8(failure.what()).toStdWString();
                if (receipt && descriptor == -1) job->awaitReceipt(error);
                job->finish(FileState::failed, std::move(error));
            }
        };
        QThreadPool::globalInstance()->start(std::move(exchange));
    }
};
}
