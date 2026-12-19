module;
#include <QHostAddress>
#include <QTcpServer>

module kivovik.tests;

import std;
import kivovik.session;

namespace kivovik::tests {
using namespace std::chrono_literals;

std::uint16_t freePort()
{
    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost, 0), "Reserve a loopback port");
    return server.serverPort();
}

void connectAndAuthorize(Session& controller, Session& host, std::uint16_t port, bool firstPair)
{
    controller.connect({"127.0.0.1", port}, host.deviceId());
    if (firstPair) {
        waitFor(controller, host, [&] {
            return controller.status().state == SessionState::pairing && host.status().state == SessionState::pairing;
        }, "Schannel mutual authentication and short code exchange");
        require(controller.status().pairingCode.size() == 8
                && controller.status().pairingCode == host.status().pairingCode, "Matching pairing codes");
        controller.confirmPairing(true);
        host.confirmPairing(true);
    }
    waitFor(controller, host, [&] { return host.status().state == SessionState::authorizing; },
            "New inbound direction requires authorization");
    require(controller.status().state != SessionState::controlling, "No control before approval");
    host.sendDesktopFrame({});
    require(!host.needsDesktopFrame() && !controller.takeDesktopFrame(), "No desktop frame before authorization");
    require(!controller.status().audioAllowed && !controller.status().audioRequested
            && !host.status().audioActive && !host.status().audioReservedBps, "No audio before remote control approval");
    require(!controller.startFiles({}), "Pairing alone cannot open a file channel before remote control approval");
    require(!host.status().clipboardSession && !controller.status().clipboardSession
            && !controller.sendClipboard(1, {ClipboardFormat::text, "unauthorized"}),
            "No clipboard access before remote control approval");
    host.authorize(true);
    waitFor(controller, host, [&] {
        return controller.status().state == SessionState::controlling && host.status().state == SessionState::hosting;
    }, "Start the authorized TLS session");
}

void capture(Session& controller, Session& host)
{
    controller.acquireInput();
    waitFor(controller, host, [&] { return controller.status().capture == CaptureState::captured; },
            "Host confirms input capture");
}
}
