module;
#include <winsock2.h>
#include <QScopeGuard>
#include <QSslSocket>
#include <QTcpServer>

module kivovik.session:listener;

import std;

namespace kivovik {

class Listener : public QTcpServer {
public:
    using AdoptSocket = std::move_only_function<bool(QSslSocket&)>;
    std::function<void(AdoptSocket)> acceptConnection;

private:
    void incomingConnection(qintptr descriptor) override
    {
        auto unclaimed = qScopeGuard([descriptor] { closesocket(SOCKET(descriptor)); });
        acceptConnection([descriptor, close = std::move(unclaimed)](QSslSocket& socket) mutable {
            const bool adopted = socket.setSocketDescriptor(descriptor);
            // Qt's native TCP engine closes the socket itself if nonblocking setup fails.
            if (adopted || socket.error() == QAbstractSocket::UnsupportedSocketOperationError) close.dismiss();
            return adopted;
        });
    }
};
}
