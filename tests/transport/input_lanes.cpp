module;
#include <QHostAddress>
#include <QNetworkProxy>
#include <QUdpSocket>
#include <QNetworkDatagram>

module kivovik.tests;

import std;
import kivovik.session;
import kivovik.transport;

namespace kivovik::tests {
using namespace std::chrono_literals;

namespace {
using InputClock = std::chrono::steady_clock;

void checkLostDiscreteCopy(const InputMasterKey& keys)
{
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::pair<InputEvent, InputClock::time_point>> deliveries;
    InputLink controller, host;
    const auto from = controller.open("127.0.0.1", "127.0.0.1", keys, false);
    const auto to = host.open("127.0.0.1", "127.0.0.1", keys, true);
    QUdpSocket relay;
    relay.setProxy(QNetworkProxy::NoProxy);
    require(from && to && relay.bind(QHostAddress::LocalHost, 0), "Bind discrete loss relay");
    controller.setPeerPort(relay.localPort());
    host.setPeerPort(relay.localPort());
    host.setReceiveHandler([&](InputEvent event) {
        std::lock_guard lock(mutex);
        deliveries.emplace_back(event, InputClock::now());
        changed.notify_one();
    });
    const auto channels = stream::deriveSessionKeys(std::as_bytes(std::span(keys)));
    stream::PacketProtection inspect(channels.inputH2C, channels.inputC2H);
    constexpr std::array edges{InputKind::keyDown, InputKind::keyUp, InputKind::buttonDown,
                               InputKind::buttonUp, InputKind::wheel};
    std::chrono::microseconds worst{};
    std::size_t extraUdpBytes = 0;
    for (int i = 0; i < edges.size(); ++i) {
        const auto started = InputClock::now();
        require(controller.send({edges[i], i + 1}), "Submit discrete event to loss relay");
        std::array<std::byte, 1024> first{}, second{};
        int copies = 0;
        while (copies < 2 && InputClock::now() < started + 15ms) {
            if (!relay.hasPendingDatagrams() && !relay.waitForReadyRead(10)) continue;
            const auto datagram = relay.receiveDatagram();
            if (datagram.senderPort() != from) continue; // Withhold every ACK throughout this test.
            const auto bytes = datagram.data();
            const auto wire = std::as_bytes(std::span(bytes.constData(), static_cast<std::size_t>(bytes.size())));
            const auto plain = inspect.open(wire, copies == 0 ? first : second);
            require(plain && plain->payload.size() == 40, "Authenticate each copy independently");
            if (++copies == 1) continue;
            require(first == second, "Preserve the KCP sequence number, timestamp and event in both copies");
            require(relay.writeDatagram(bytes, QHostAddress::LocalHost, to) == bytes.size(), "Forward second copy");
            extraUdpBytes += bytes.size();
        }
        std::unique_lock lock(mutex);
        require(copies == 2 && changed.wait_until(lock, started + 15ms, [&] { return deliveries.size() >= i + 1; }),
                "Receive after losing the first copy, before the KCP minimum RTO");
        const auto& [event, arrival] = deliveries.back();
        require(deliveries.size() == i + 1 && event.kind == edges[i] && event.x == i + 1 && arrival < started + 15ms,
                "Deliver each edge once and in order without a round trip");
        worst = std::max(worst, std::chrono::duration_cast<std::chrono::microseconds>(arrival - started));
    }
    std::cout << "Discrete input loss: dropped " << edges.size() << " first copies, 0 ACKs forwarded, max "
              << worst.count() << " us, " << extraUdpBytes / edges.size() << " extra UDP payload bytes/event.\n";
}

void checkBlockedInputThread(const InputMasterKey& keys)
{
    std::promise<void> workerEntered, batchQueued;
    auto entered = workerEntered.get_future();
    auto queued = batchQueued.get_future();
    bool closedFromHandler = false;
    std::vector<std::pair<InputEvent, InputClock::time_point>> arrivals;
    InputLink controller, host;
    const auto from = controller.open("127.0.0.1", "127.0.0.1", keys, false);
    const auto to = host.open("127.0.0.1", "127.0.0.1", keys, true);
    require(from && to, "Open blocked-session loopback");
    controller.setPeerPort(to);
    host.setPeerPort(from);
    // Hold the sender worker until a known backlog exists; the main thread never services either link.
    controller.setReceiveHandler([&](InputEvent) {
        workerEntered.set_value();
        queued.wait_for(1s);
    });
    host.setReceiveHandler([&](InputEvent event) {
        arrivals.emplace_back(event, InputClock::now());
        if (arrivals.size() == 6) {
            host.close();
            closedFromHandler = true;
        }
    });
    InputClock::time_point submitted;
    bool sent = false;
    const auto blocked = InputClock::now();
    std::jthread producer([&] {
        std::this_thread::sleep_for(10ms);
        if (!host.send({InputKind::wheel, 120}) || entered.wait_for(1s) != std::future_status::ready) return;
        submitted = InputClock::now();
        sent = true;
        for (int i = 0; i < 100; ++i) sent &= controller.send({InputKind::absoluteMove, i, i, 1});
        sent &= controller.send({InputKind::absoluteMove, 100, 100, 2});
        sent &= controller.send({InputKind::relativeMove, -2, 3, 2});
        sent &= controller.send({InputKind::relativeMove, -2, 3, 2});
        sent &= controller.send({InputKind::keyDown, 30});
        sent &= controller.send({InputKind::keyUp, 30});
        batchQueued.set_value();
    });
    std::this_thread::sleep_for(150ms);
    const auto resumed = InputClock::now();
    producer.join();
    controller.close();
    host.close();
    require(closedFromHandler, "Close inside the input callback and join later from the owner thread");
    require(sent && arrivals.size() == 6, "Deliver two absolute coordinates, both relative reports and both key edges");
    std::vector<InputEvent> mouse, keyboardEdges;
    auto latest = submitted;
    for (auto [event, arrival] : arrivals) {
        require(arrival >= blocked && arrival < resumed, "Deliver while the session thread is asleep");
        latest = std::max(latest, arrival);
        if (event.kind == InputKind::keyDown || event.kind == InputKind::keyUp) keyboardEdges.push_back(event);
        else mouse.push_back(event);
    }
    require(mouse.size() == 4 && mouse[0].kind == InputKind::absoluteMove && mouse[0].modeGeneration == 1
            && mouse[0].x == 99 && mouse[0].y == 99 && mouse[1].kind == InputKind::absoluteMove
            && mouse[1].modeGeneration == 2 && mouse[1].x == 100 && mouse[1].y == 100
            && mouse[2].kind == InputKind::relativeMove && mouse[3].kind == InputKind::relativeMove
            && mouse[2].x == -2 && mouse[3].x == -2 && mouse[2].y == 3 && mouse[3].y == 3,
            "Coalesce only adjacent absolute reports of the same generation");
    require(keyboardEdges.size() == 2 && keyboardEdges[0].kind == InputKind::keyDown
            && keyboardEdges[1].kind == InputKind::keyUp && latest - submitted < 30ms,
            "Deliver ordered keys and coordinates promptly during the 150 ms block");
    std::cout << "Blocked input loopback: main slept 150 ms, 100 absolute moves coalesced to (99,99), "
              << arrivals.size() << " events delivered within "
              << std::chrono::duration_cast<std::chrono::microseconds>(latest - submitted).count() << " us.\n";
}

void checkDesktopDrag(const InputMasterKey& keys)
{
    std::vector<InputEvent> events;
    std::promise<void> released;
    std::promise<void> tail;
    InputLink controller, host;
    const auto from = controller.open("127.0.0.1", "127.0.0.1", keys, false);
    const auto to = host.open("127.0.0.1", "127.0.0.1", keys, true);
    require(from && to, "Open desktop drag loopback");
    controller.setPeerPort(to);
    host.setPeerPort(from);
    host.setReceiveHandler([&](InputEvent event) {
        events.push_back(event);
        if (event.kind == InputKind::buttonUp) released.set_value();
        if (event.kind == InputKind::absoluteMove && event.x == 999) tail.set_value();
    });
    require(controller.send({InputKind::absoluteMove, 10, 20, 1})
            && controller.send({InputKind::buttonDown, 1, 0, 1}), "Press at the initial position");
    const auto start = InputClock::now();
    for (int i = 0; i < 100; ++i) {
        std::this_thread::sleep_until(start + i * 1ms);
        require(controller.send({InputKind::absoluteMove, 100 + i, 200 + i, 1}), "Drag at 1000 Hz");
    }
    const auto elapsed = InputClock::now() - start;
    require(controller.send({InputKind::absoluteMove, 500, 600, 1})
            && controller.send({InputKind::buttonUp, 1, 0, 1})
            && released.get_future().wait_for(1s) == std::future_status::ready, "Release at the final position");
    require(controller.send({InputKind::absoluteMove, 999, 888, 1})
            && tail.get_future().wait_for(1s) == std::future_status::ready, "Flush a lone trailing position");
    controller.close();
    host.close();
    require(events.size() >= 5 && events[0].kind == InputKind::absoluteMove && events[0].x == 10
            && events[1].kind == InputKind::buttonDown && events.back().x == 999
            && events[events.size() - 2].kind == InputKind::buttonUp,
            "Keep desktop movement on the correct side of both button edges");
    const auto landing = events[events.size() - 3];
    require(landing.kind == InputKind::absoluteMove && landing.x == 500 && landing.y == 600,
            "Apply the exact release position before button up");
    require(events.size() - 5 <= elapsed / 4ms + 1, "Limit continuous desktop movement to 250 Hz");
    std::cout << "Desktop drag: " << events.size() - 5 << " intermediate positions for 100 reports.\n";
}

void checkNonHolRelativeMouse(const InputMasterKey& keys)
{
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<InputEvent> deliveries;
    InputLink controller, host;
    const auto from = controller.open("127.0.0.1", "127.0.0.1", keys, false);
    const auto to = host.open("127.0.0.1", "127.0.0.1", keys, true);
    QUdpSocket relay;
    relay.setProxy(QNetworkProxy::NoProxy);
    require(from && to && relay.bind(QHostAddress::LocalHost, 0), "Bind non-HOL relative mouse relay");
    controller.setPeerPort(relay.localPort());
    host.setPeerPort(relay.localPort());
    host.setReceiveHandler([&](InputEvent event) {
        std::lock_guard lock(mutex);
        deliveries.push_back(event);
        changed.notify_one();
    });

    const auto started = InputClock::now();
    require(controller.send({InputKind::relativeMove, 10, -5, 3})
            && controller.send({InputKind::relativeMove, 15, 2, 3})
            && controller.send({InputKind::relativeMove, 7, -1, 3}),
            "Queue three consecutive relative moves");
    QByteArray droppedSecond;
    int seen = 0;
    while (seen < 3 && InputClock::now() < started + 50ms) {
        if (!relay.hasPendingDatagrams() && !relay.waitForReadyRead(10)) continue;
        const auto datagram = relay.receiveDatagram();
        if (datagram.senderPort() != from) continue;
        ++seen;
        if (seen == 1) continue;
        if (seen == 2) {
            droppedSecond = datagram.data();
            continue;
        }
        require(relay.writeDatagram(datagram.data(), QHostAddress::LocalHost, to) == datagram.data().size(),
                "Forward third cumulative relative move after dropping first two");
    }
    {
        std::unique_lock lock(mutex);
        require(seen == 3 && changed.wait_for(lock, 20ms, [&] { return deliveries.size() == 1; }),
                "Deliver accumulated delta on the third packet without waiting for KCP retransmission");
        require(deliveries[0].kind == InputKind::relativeMove && deliveries[0].x == 32
                && deliveries[0].y == -4 && deliveries[0].modeGeneration == 3,
                "Preserve exact total counts across dropped relative packets");
    }
    require(relay.writeDatagram(droppedSecond, QHostAddress::LocalHost, to) == droppedSecond.size(),
            "Inject stale out-of-order relative packet");
    std::this_thread::sleep_for(5ms);
    {
        std::lock_guard lock(mutex);
        require(deliveries.size() == 1, "Ignore stale out-of-order relative move packet");
    }

    // Drain any prior tail repeat, then send a final move whose primary datagram is dropped.
    const auto drainUntil = InputClock::now() + 20ms;
    while (InputClock::now() < drainUntil) {
        if (!relay.hasPendingDatagrams() && !relay.waitForReadyRead(5)) continue;
        relay.receiveDatagram();
    }
    const auto tailStarted = InputClock::now();
    require(controller.send({InputKind::relativeMove, 5, 5, 3}), "Queue final relative move before pause");
    int tailSeen = 0;
    while (tailSeen < 2 && InputClock::now() < tailStarted + 50ms) {
        if (!relay.hasPendingDatagrams() && !relay.waitForReadyRead(10)) continue;
        const auto datagram = relay.receiveDatagram();
        if (datagram.senderPort() != from) continue;
        if (++tailSeen == 1) continue; // Drop the primary datagram, forward only the 10 ms tail repeat.
        require(relay.writeDatagram(datagram.data(), QHostAddress::LocalHost, to) == datagram.data().size(),
                "Forward tail repeat for stopped relative move");
    }
    {
        std::unique_lock lock(mutex);
        require(tailSeen == 2 && changed.wait_for(lock, 20ms, [&] { return deliveries.size() == 2; }),
                "Recover final relative move via single tail repeat without further motion");
        require(deliveries[1].kind == InputKind::relativeMove && deliveries[1].x == 5
                && deliveries[1].y == 5 && deliveries[1].modeGeneration == 3,
                "Deliver exact final relative delta from tail repeat");
    }
    controller.setPeerPort(to);
    host.setPeerPort(from);
    constexpr int limit = 8 * maxRelativeMoveCounts;
    require(controller.send({InputKind::relativeMove, limit, -limit, 4})
            && controller.send({InputKind::relativeMove, 0, -limit - 1, 4})
            && controller.send({InputKind::relativeMove, -3, 6, 4}),
            "Send a bounded jump, an excessive jump, then a normal move");
    {
        std::unique_lock lock(mutex);
        require(changed.wait_for(lock, 100ms, [&] { return deliveries.size() >= 11; })
                && deliveries.size() == 11 && deliveries.back().x == -3 && deliveries.back().y == 6,
                "Drop excessive motion and resynchronize the next cumulative report");
        for (std::size_t i = 2; i < 10; ++i)
            require(deliveries[i].x == maxRelativeMoveCounts && deliveries[i].y == -maxRelativeMoveCounts,
                    "A valid boundary delta uses at most eight input events");
    }
    std::cout << "Non-HOL relative mouse: recovered 2 dropped packets via cumulative delta and 10 ms tail repeat.\n";
}
}

void checkInputLanes()
{
    InputMasterKey keys{};
    for (unsigned i = 0; i < keys.size(); ++i) keys[i] = static_cast<std::uint8_t>(i + 1);
    checkLostDiscreteCopy(keys);
    checkBlockedInputThread(keys);
    checkDesktopDrag(keys);
    checkNonHolRelativeMouse(keys);
    InputLink controller, host;
    const auto from = controller.open("127.0.0.1", "127.0.0.1", keys, false);
    const auto to = host.open("127.0.0.1", "127.0.0.1", keys, true);
    QUdpSocket relay;
    relay.setProxy(QNetworkProxy::NoProxy);
    require(from && to && relay.bind(QHostAddress::LocalHost, 0), "Open loopback input relay");
    controller.setPeerPort(relay.localPort());
    host.setPeerPort(relay.localPort());
    const auto channels = stream::deriveSessionKeys(std::as_bytes(std::span(keys)));
    stream::PacketProtection inspect(channels.inputH2C, channels.inputC2H);
    std::vector<InputKind> delivered;
    bool dropped = false;
    bool holdMouse = true;
    QByteArray oldClick;
    int packets = 0;
    const auto pump = [&] {
        require(controller.service([](InputEvent) {}) && host.service([&](InputEvent e) { delivered.push_back(e.kind); }),
                "Service independent input lanes");
        while (relay.hasPendingDatagrams()) {
            const auto datagram = relay.receiveDatagram();
            ++packets;
            const bool fromController = datagram.senderPort() == from;
            if (fromController) {
                const auto bytes = datagram.data();
                const auto wire = std::as_bytes(std::span(bytes.constData(), static_cast<std::size_t>(bytes.size())));
                std::array<std::byte, 1024> payload;
                const auto plain = inspect.open(wire, payload);
                require(plain && plain->payload.size() >= 24, "Authenticate the KCP datagram");
                if (holdMouse && plain->payload.front() == std::byte{0}) {
                    oldClick = bytes;
                    dropped = true;
                    continue;
                }
            }
            relay.writeDatagram(datagram.data(), QHostAddress::LocalHost, fromController ? to : from);
        }
    };
    const auto until = [&](auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (!ready() && std::chrono::steady_clock::now() < deadline) {
            pump();
            std::this_thread::sleep_for(1ms);
        }
        require(ready(), "Deliver input before the loopback deadline");
    };
    require(controller.send({InputKind::buttonDown, 1}), "Queue mouse press");
    until([&] { return dropped; });
    require(controller.send({InputKind::keyDown, 30}) && controller.send({InputKind::keyUp, 30}), "Queue keyboard edges");
    until([&] { return delivered.size() >= 2; });
    require(delivered == std::vector{InputKind::keyDown, InputKind::keyUp}, "Mouse loss must not delay key release");
    holdMouse = false;
    require(controller.send({InputKind::buttonUp, 1}), "Queue mouse release after loss");
    until([&] { return delivered.size() >= 4; });
    require(delivered[2] == InputKind::buttonDown && delivered[3] == InputKind::buttonUp, "Repair mouse edges in order");
    const auto settle = std::chrono::steady_clock::now() + 250ms;
    while (std::chrono::steady_clock::now() < settle) { pump(); std::this_thread::sleep_for(2ms); }
    const auto before = packets;
    const auto idle = std::chrono::steady_clock::now() + 3300ms;
    while (std::chrono::steady_clock::now() < idle) { pump(); std::this_thread::sleep_for(2ms); }
    require(packets == before, "No input heartbeat or reconnect traffic while idle");
    host.close();
    keys.front() ^= 1;
    const auto nextPort = host.open("127.0.0.1", "127.0.0.1", keys, true);
    require(nextPort != 0, "Open a fresh capture");
    host.setPeerPort(relay.localPort());
    require(relay.writeDatagram(oldClick, QHostAddress::LocalHost, nextPort) == oldClick.size(), "Replay a previous capture");
    for (int i = 0; i < 10; ++i) {
        require(host.service([](InputEvent) { throw std::runtime_error("Old capture replayed a click"); }), "Service new capture");
        std::this_thread::sleep_for(1ms);
    }
}
}
