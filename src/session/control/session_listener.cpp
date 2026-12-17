module;
#include <QTcpServer>

module kivovik.session:listener;

import std;

namespace kivovik {

class Listener : public QTcpServer {
public:
    std::function<void(qintptr)> acceptConnection;
private:
    void incomingConnection(qintptr descriptor) override { acceptConnection(descriptor); }
};
}
