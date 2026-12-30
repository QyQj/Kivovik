module;
#include <QJsonObject>
#include <QSslSocket>

module kivovik.session;

import :state;
import :stream_process;
import :listener;
import std;

namespace kivovik {
using namespace std::chrono_literals;

bool Session::prepareUpgrade()
{
    auto& s = *impl;
    if (!s.incoming || !s.view.listenEnabled || s.view.state != SessionState::hosting || !s.peerUpgradeWait
        || !s.secureControl() || s.inDesktop() || s.inStream() || (!s.stream && s.view.traceId.empty())) return false;
    if (s.stream) {
        // A tray disconnect or permission change can arrive between the last panel poll and SCM stop.
        s.nextPermissionCheck = {};
        s.updateHost();
        if (s.stream->ending()) return false;
    }
    s.listener.close();
    s.view.listenEnabled = false;
    if (s.stream) s.stream->requestUpgrade();
    else s.beginUpgrade();
    return true;
}

void session_detail::Context::beginUpgrade()
{
    if (!transport || !peerUpgradeWait || !incoming || phase != Phase::input || view.traceId.empty())
        return endByUser(L"正在退出。");
    deadline = Clock::now() + closeTimeout;
    closeInput();
    remoteCaptured = false;
    releaseHeldInput();
    awaitingUpgradeAck = true;
    sendControl({{"type", "hostUpgrading"}, {"trace", QString::fromStdString(view.traceId)}});
    // The installer is about to stop the event loop. Allow the peer a short receipt window.
    const auto until = std::min(deadline, Clock::now() + 300ms);
    while (transport) {
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(until - Clock::now());
        if (remaining <= 0ms || !transport->waitForReadyRead(int(remaining.count()))) break;
    }
    if (transport) finish(L"被控端正在升级。", true);
}
}
