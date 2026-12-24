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
    std::future<std::wstring> destination;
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
        destination = {};
        id.clear();
        token.clear();
        request = {};
    }

    bool busy() const { return progress && progress->snapshot().busy(); }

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
        destination = {};
        progress->cancel();
        if (!workerStarted) progress->finish(FileState::cancelled);
    }

    void reject(std::wstring reason, int retained)
    {
        listener.close();
        progress->reject(std::move(reason), retained);
        if (!workerStarted) progress->finish(FileState::failed);
    }

    void run(QSslSocket* control, QHostAddress address, QSslCertificate peer, quint16 port,
             Listener::AdoptSocket adopt = {})
    {
        deadline = {};
        // Each generation owns its socket and progress until its last blocking I/O returns.
        workerStarted = true;
        auto exchange = [adopt = std::move(adopt), job = progress,
                         task = std::move(request), secret = token, port,
                         receipt = uploadReceipt, address = std::move(address),
                         config = control->sslConfiguration(), cert = std::move(peer)]() mutable {
            const bool controller = !adopt;
            try {
                FileStream stream(*job);
                stream.connect(config, cert, address, port, secret, std::move(adopt));
                job->checkpoint();
                if (controller) clientExchange(stream, task);
                else hostExchange(stream, task);
                job->finish(FileState::complete);
            } catch (const std::exception& failure) {
                auto error = QString::fromUtf8(failure.what()).toStdWString();
                if (receipt && controller) job->awaitReceipt(error);
                job->finish(FileState::failed, std::move(error));
            }
        };
        QThreadPool::globalInstance()->start(std::move(exchange));
    }
};
}
