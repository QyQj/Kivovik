module;
#include <QNetworkDatagram>
#include <QNetworkProxy>
#include <QUdpSocket>

module kivovik.tests;

import std;
import kivovik.audio_transport;
import kivovik.audio;
import kivovik.transport;

namespace kivovik::tests {
void checkAudioNetwork()
{
    using namespace std::chrono_literals;
    using namespace kivovik::stream;
    QUdpSocket relay;
    relay.setProxy(QNetworkProxy::NoProxy);
    const QHostAddress address = QHostAddress::LocalHost;
    require(relay.bind(address, 0), "Bind loopback audio relay");
    const UdpPeer peer{"127.0.0.1", relay.localPort()};
    const std::array<std::byte, 64> secret{std::byte{9}};
    auto prefilled = std::make_shared<std::atomic<bool>>();
    audio::Devices devices;
    devices.capture = [](std::stop_token stop, const auto& consume) {
        for (unsigned i = 0; !stop.stop_requested(); ++i) {
            consume(audio::Frame{i * 240});
            std::this_thread::sleep_for(5ms);
        }
        return audio::DeviceStats{};
    };
    devices.render = [prefilled](std::stop_token stop, const auto& supply) {
        audio::Frame frame;
        while (!stop.stop_requested()) {
            if (*prefilled && !supply(frame)) break;
            std::this_thread::sleep_for(5ms);
        }
        return audio::DeviceStats{};
    };
    audio::Channel host(peer.address), controller(peer.address);
    host.start(true, peer, secret, devices, audio::Quality::high, true);
    host.setParity(2);
    controller.start(false, peer, secret, devices, audio::Quality::high, true);
    unsigned dropped = 0;
    bool reported = false;
    const auto deadline = TransportClock::now() + 4s;
    while (TransportClock::now() < deadline) {
        if (!relay.hasPendingDatagrams()) relay.waitForReadyRead(5);
        while (relay.hasPendingDatagrams()) {
            const auto packet = relay.receiveDatagram();
            const auto data = packet.data();
            const auto header = readPacketHeader(std::as_bytes(std::span(data)));
            require(header && header->flags == encryptedFlag, "Encrypt data, RS and feedback");
            const bool forward = packet.senderPort() == host.port();
            if (forward && header->type != PacketType::Feedback) {
                require(header->shardStride == 160 && header->fecK == 4 && header->fecM == 2,
                        "Send high-quality Opus with two parity shards");
                if (header->frameId == 960 && header->shardIndex < 2) {
                    ++dropped;
                    continue;
                }
                if (header->frameId >= 3 * 960) *prefilled = true;
            }
            if (reported && !forward) continue; // Drop only the return path.
            require(relay.writeDatagram(data, address, forward ? controller.port() : host.port()) == data.size(),
                    "Forward the encrypted audio datagram");
        }
        const auto stats = host.metrics();
        if (!reported && stats.received.recovered >= 2) {
            require(dropped == 2 && stats.received.doubleLoss && stats.received.parityBytes
                    && stats.received.dataBytes && stats.feedbackBytes && stats.feedbackBytes % 180 == 0
                    && stats.deliveredBps > 0,
                    "Observe RS recovery in authenticated cumulative feedback");
            reported = true;
        }
        if (reported && host.state() == audio::LinkState::timeout) break;
    }
    require(reported && host.state() == audio::LinkState::timeout && host.metrics().deliveredBps == 0,
            "Expire stale delivery and stop after a feedback outage");
    std::cout << "Audio UDP relay: two dropped high-quality data packets restored, feedback outage timed out.\n";
}
}
