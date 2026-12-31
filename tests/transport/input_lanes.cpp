module;
#include <QHostAddress>
#include <QNetworkProxy>
#include <QUdpSocket>
#include <QNetworkDatagram>

module kivovik.tests;

import std;
import kivovik.game_mouse_turn;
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

void checkAsyncPlayback(const InputMasterKey& keys)
{
    std::promise<void> entered, resume, replied, released;
    auto gate = resume.get_future();
    std::vector<InputKind> seen;
    InputLink controller, host;
    const auto from = controller.open("127.0.0.1", "127.0.0.1", keys, false);
    const auto to = host.open("127.0.0.1", "127.0.0.1", keys, true);
    require(from && to, "Open asynchronous playback loopback");
    controller.setPeerPort(to, false, true);
    host.setPeerPort(from, false, true);
    controller.setReceiveHandler([&](InputEvent) { replied.set_value(); });
    host.setReceiveHandler([&](InputEvent event) {
        seen.push_back(event.kind);
        if (event.kind == InputKind::buttonDown) {
            entered.set_value();
            gate.wait_for(2s);
        }
        if (event.kind == InputKind::buttonUp) released.set_value();
    });
    constexpr auto right = std::to_underlying(MouseButton::right);
    require(controller.send({InputKind::buttonDown, right}) && entered.get_future().wait_for(1s) == std::future_status::ready,
            "Block the first host playback callback");
    const bool responsive = controller.send({InputKind::relativeMove, -9, 7})
        && controller.send({InputKind::buttonUp, right}) && host.send({InputKind::wheel, 120})
        && replied.get_future().wait_for(500ms) == std::future_status::ready;
    resume.set_value();
    require(responsive, "Keep servicing the host socket while Windows playback is blocked");
    require(released.get_future().wait_for(1s) == std::future_status::ready, "Drain pending mouse events");
    host.close();
    require(seen == std::vector{InputKind::buttonDown, InputKind::relativeMove, InputKind::buttonUp},
            "Keep the movement between the button edges");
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

void checkDesktopBacklog(const InputMasterKey& keys)
{
    std::promise<void> entered, resume, released;
    auto queued = resume.get_future();
    std::vector<InputEvent> events;
    InputLink controller, host;
    const auto from = controller.open("127.0.0.1", "127.0.0.1", keys, false);
    const auto to = host.open("127.0.0.1", "127.0.0.1", keys, true);
    require(from && to, "Open stalled drag loopback");
    controller.setPeerPort(to, true);
    host.setPeerPort(from);
    host.setReceiveHandler([&](InputEvent event) {
        events.push_back(event);
        if (event.kind == InputKind::buttonDown) {
            entered.set_value();
            queued.wait_for(1s);
        }
        if (event.kind == InputKind::buttonUp) released.set_value();
    });
    require(controller.send({InputKind::buttonDown, 1, 0, 1})
            && entered.get_future().wait_for(1s) == std::future_status::ready, "Pause receiver during drag");
    // A 1 ms sleep can wake a whole Windows timer tick late, bunching the reports.
    const auto start = InputClock::now();
    for (int i = 0; i < 32; ++i) {
        while (InputClock::now() < start + i * 1ms) std::this_thread::yield();
        require(controller.send({InputKind::absoluteMove, 100 + i, 500, 1}), "Drag while receiver is stalled");
    }
    require(controller.send({InputKind::buttonUp, 1, 0, 1}), "End stalled drag");
    std::this_thread::sleep_for(5ms);
    const auto resumed = InputClock::now();
    resume.set_value();
    require(released.get_future().wait_for(1s) == std::future_status::ready, "Receive release after stall");
    const auto delay = std::chrono::duration_cast<std::chrono::microseconds>(InputClock::now() - resumed);
    require(controller.takeMaxQueueWaitUs() >= 0 && controller.takeMaxQueueWaitUs() == -1,
            "Read and reset the peak sender queue wait");
    host.close();
    controller.close();
    require(events.size() >= 2, "Receive both button edges");
    std::cout << "Stalled left drag: " << events.size() - 2 << " positions, first x " << events[1].x
              << ", release after resume " << delay.count() << " us.\n";
    require(events.size() == 3 && events[1].x == 131 && events[1].kind == InputKind::absoluteMove,
            "Skip obsolete drag positions but preserve the landing point");
}

void queueRawReversal(InputLink& controller)
{
    GameMouseTurn gui;
    bool sent = true;
    std::jthread capture([&, turn = gui]() mutable {
        const auto edge = [&](InputKind kind) {
            sent &= controller.send({kind, std::to_underlying(MouseButton::right), 0, 2});
        };
        const auto move = [&](const RawMouseSample& raw) {
            sent &= controller.send({InputKind::relativeMove, raw.dx, raw.dy, 2}, raw);
        };
        turn.rawReport(true, false, {InputClock::now(), 0, 0, 20}, edge, move);
        turn.rawReport(false, false, {InputClock::now(), 30, 0, 21}, edge, move);
        turn.rawReport(false, false, {InputClock::now(), -30, 0, 22}, edge, move);
        turn.rawReport(false, true, {InputClock::now(), 0, 0, 23}, edge, move);
        turn.rawReport(false, false, {InputClock::now(), 3, 1, 24}, edge, move);
    });
    capture.join();
    require(sent && !gui.guiButton(MouseMode::game, true, {}, 20, InputClock::now())
            && !gui.guiButton(MouseMode::game, false, {}, 23, InputClock::now()),
            "Queue the entire turn without replaying delayed GUI edges");
}

void checkMotionLoss(const InputMasterKey& keys, bool cursorTurnFences)
{
    std::vector<InputEvent> events;
    std::vector<MousePacket> sent, received;
    InputLink controller, host;
    const auto from = controller.open("127.0.0.1", "127.0.0.1", keys, false,
                                      [&](const MousePacket& packet) { sent.push_back(packet); });
    const auto to = host.open("127.0.0.1", "127.0.0.1", keys, true,
                              [&](const MousePacket& packet) { received.push_back(packet); });
    QUdpSocket relay;
    relay.setProxy(QNetworkProxy::NoProxy);
    require(from && to && relay.bind(QHostAddress::LocalHost, 0), "Open desktop loss relay");
    controller.setPeerPort(relay.localPort(), true, cursorTurnFences);
    host.setPeerPort(relay.localPort(), false, cursorTurnFences);
    const auto channels = stream::deriveSessionKeys(std::as_bytes(std::span(keys)));
    stream::PacketProtection inspect(channels.inputH2C, channels.inputC2H);
    const auto packet = [&](int channel, int sequence) {
        const auto deadline = InputClock::now() + 200ms;
        while (InputClock::now() < deadline) {
            if (!relay.hasPendingDatagrams() && !relay.waitForReadyRead(10)) continue;
            const auto datagram = relay.receiveDatagram();
            if (datagram.senderPort() != from) continue;
            const auto bytes = datagram.data();
            const auto wire = std::as_bytes(std::span(bytes.constData(), static_cast<std::size_t>(bytes.size())));
            std::array<std::byte, 1024> payload;
            const auto plain = inspect.open(wire, payload);
            require(plain && plain->payload.size() >= 24, "Inspect desktop datagram");
            // The test uses single-byte sequence numbers. KCP encodes SN little-endian at offset 12.
            if (std::to_integer<int>(payload[0]) == channel
                && std::to_integer<int>(payload[channel == 0 ? 12 : 7]) == sequence) return bytes;
        }
        throw std::runtime_error("Missing desktop datagram");
    };
    const auto forward = [&](const QByteArray& bytes) {
        require(relay.writeDatagram(bytes, QHostAddress::LocalHost, to) == bytes.size(), "Forward desktop datagram");
    };
    const auto drain = [&] {
        require(host.service([&](InputEvent event) { events.push_back(event); }), "Read delivered positions");
    };
    require(controller.send({InputKind::absoluteMove, 10, 20, 1}), "Send a position to withhold");
    const auto old = packet(3, 1);
    require(controller.send({InputKind::absoluteMove, 50, 60, 1}), "Send a newer position");
    forward(packet(3, 2));
    std::this_thread::sleep_for(10ms);
    drain();
    std::cout << "Desktop loss: " << events.size() << " positions before the missing packet returned.\n";
    require(events.size() == 1 && events[0].x == 50, "Do not wait for a missing desktop position");
    forward(old);
    std::this_thread::sleep_for(10ms);
    drain();
    require(events.size() == 1, "Ignore late desktop positions");

    require(controller.send({InputKind::absoluteMove, 70, 80, 1})
            && controller.send({InputKind::buttonDown, 1, 0, 1})
            && controller.send({InputKind::absoluteMove, 90, 100, 1}), "Queue click and drag");
    const auto down = packet(0, 0); // Drop the position at press.
    forward(packet(3, 4));
    std::this_thread::sleep_for(5ms);
    drain();
    require(events.size() == 1, "Hold drag position until its press arrives");
    forward(down);
    const auto awaitCount = [&](std::size_t expected) {
        const auto end = InputClock::now() + 200ms;
        while (events.size() < expected && InputClock::now() < end) {
            std::this_thread::sleep_for(1ms);
            drain();
        }
        require(events.size() == expected, "Receive motion and button events once in order");
    };
    awaitCount(4);
    require(events[1].x == 70 && events[2].kind == InputKind::buttonDown && events[3].x == 90,
            "Repair the press position before applying the held drag");
    require(controller.send({InputKind::absoluteMove, 110, 120, 1})
            && controller.send({InputKind::buttonUp, 1, 0, 1})
            && controller.send({InputKind::absoluteMove, 130, 140, 1}), "Queue release and hover");
    const auto landing = packet(3, 5);
    const auto up = packet(0, 1);
    forward(packet(3, 6));
    forward(up);
    forward(landing);
    awaitCount(7);
    require(events[4].x == 110 && events[5].kind == InputKind::buttonUp && events[6].x == 130,
            "Repair the landing point and discard the late drag");
    require(controller.send({InputKind::absoluteMove, 150, 160, 1})
            && controller.send({InputKind::wheel, 120, 0, 1}), "Queue wheel with a new position");
    packet(0, 2); // Lose both the position and the first reliable copy.
    forward(packet(0, 2));
    awaitCount(9);
    require(events[7].x == 150 && events[8].kind == InputKind::wheel, "Deliver wheel at the exact position");
    require(controller.send({InputKind::absoluteMove, 170, 180, 1}), "Send a final hover");
    packet(3, 8);
    forward(packet(3, 8));
    awaitCount(10);
    require(events[9].x == 170, "Recover a missing final hover without further movement");

    events.clear();
    constexpr auto right = std::to_underlying(MouseButton::right);
    if (!cursorTurnFences) {
        require(controller.send({InputKind::relativeMove, 5, 1, 2})
                && controller.send({InputKind::buttonDown, right, 0, 2})
                && controller.send({InputKind::relativeMove, -2, 1, 2}), "Use legacy relative motion");
        packet(2, 1);
        const auto edge = packet(0, 3);
        require(edge.size() == stream::packetOverheadBytes + 40, "Keep the legacy KCP button payload");
        forward(packet(2, 2));
        awaitCount(1);
        require(events.front().kind == InputKind::relativeMove && events.front().x == 3 && events.front().y == 2,
                "Unnegotiated relative motion stays cumulative without waiting for buttons");
        return;
    }

    // In game mode, cross both right-button edges in the same generation.
    const RawMouseSample sample{InputClock::now(), 18, -6, 11};
    require(controller.send({InputKind::relativeMove, 0, 0, 2}, {sample.captured - 1ms, 1, 0, 10})
            && controller.send({InputKind::relativeMove, 9, -3, 2}, sample)
            && controller.send({InputKind::buttonDown, right, 0, 2})
            && controller.send({InputKind::relativeMove, -12, 4, 2})
            && controller.send({InputKind::relativeMove, 7, -5, 2})
            && controller.send({InputKind::buttonUp, right, 0, 2})
            && controller.send({InputKind::relativeMove, -4, 2, 2}), "Queue a quick right turn and reversal");
    const auto before = packet(2, 1);
    packet(0, 3); // Lose the first press copy. Delay the second until after the turn.
    const auto press = packet(0, 3);
    const auto turn = packet(2, 2);
    const auto tail = packet(2, 3);
    const auto release = packet(0, 4);
    const auto after = packet(2, 4);
    forward(turn);
    std::this_thread::sleep_for(10ms);
    drain();
    require(events.empty(), "Hold the turn until the reliable press arrives");
    forward(press);
    forward(before);
    forward(after);
    forward(release);
    forward(tail);
    // A later report also checks that late packets didn't advance the counters twice.
    require(controller.send({InputKind::relativeMove, 1, -1, 2}), "Finish the free movement");
    forward(packet(2, 5));
    awaitCount(7);

    // Both movements and the release overtake the next press. A zero net
    // displacement must not hide the two buffered reports in opposite directions.
    queueRawReversal(controller);
    const auto nextPress = packet(0, 5);
    const auto outward = packet(2, 6);
    const auto returning = packet(2, 7);
    forward(packet(0, 6));
    forward(packet(2, 8));
    forward(returning);
    forward(outward);
    forward(nextPress);
    awaitCount(12);

    for (const auto mode : {GameTurnMode::raw, GameTurnMode::controllerCurve}) {
        std::vector<InputEvent> played;
        Playback playback([&](InputEvent event) { played.push_back(event); return true; });
        for (const auto& event : events)
            require(playback.apply(event, mode), "Replay the reordered game reports");
        const auto turnKind = mode == GameTurnMode::raw ? InputKind::rawTurn : InputKind::cursorDelta;
        const std::array expected{
            InputEvent{InputKind::relativeMove, 9, -3}, InputEvent{InputKind::buttonDown, right},
            InputEvent{turnKind, -12, 4}, InputEvent{turnKind, 7, -5},
            InputEvent{InputKind::buttonUp, right}, InputEvent{InputKind::relativeMove, -4, 2},
            InputEvent{InputKind::relativeMove, 1, -1}, InputEvent{InputKind::buttonDown, right},
            InputEvent{turnKind, 30}, InputEvent{turnKind, -30},
            InputEvent{InputKind::buttonUp, right}, InputEvent{InputKind::relativeMove, 3, 1}};
        require(std::ranges::equal(played, expected, [](auto a, auto b) {
            return a.kind == b.kind && a.x == b.x && a.y == b.y && a.modeGeneration == 2;
        }), "Keep normal motion and turns on their own sides of the right-button edges");
    }
    // KCP can deliver an old press after the session has switched desktops.
    require(controller.send({InputKind::buttonDown, right, 0, 2}), "Delay a press across desktop change");
    const auto oldPress = packet(0, 7);
    controller.discardDesktopInput(3);
    host.discardDesktopInput(3);
    require(controller.send({InputKind::relativeMove, 6, -2, 3}), "Move on the new desktop");
    forward(packet(2, 9));
    forward(oldPress);
    awaitCount(13);
    require(events.back().kind == InputKind::relativeMove && events.back().modeGeneration == 3
            && events.back().x == 6 && events.back().y == -2,
            "Count the old right edge without replaying it or blocking the next desktop");

    controller.close();
    host.close();
    using Stage = MousePacket::Stage;
    require(sent.size() >= 10 && sent[0].stage == Stage::raw && sent[0].raw.messageMs == 10
            && sent[1].stage == Stage::tx && sent[1].seq == 1 && sent[1].generation == 2
            && sent[1].dx == 9 && sent[1].dy == -3 && sent[1].raw.dx == 18 && sent[1].raw.dy == -6
            && sent[1].raw.captured == sample.captured && !sent[1].error,
            "Trace unscaled reports without changing the movement sequence or sending zero deltas");
    std::vector<unsigned> wire;
    for (const auto& report : received)
        if (report.stage == Stage::rx && report.seq >= 6) wire.push_back(report.seq);
    require(wire == std::vector<unsigned>{8, 7, 6, 9}
            && std::ranges::any_of(received, [](const auto& p) { return p.stage == Stage::fence && p.seq == 7; }),
            "Trace authenticated arrival order separately from fence recovery and ordered playback");
    std::cout << "Right turns: recovered both boundaries and a reordered zero-net reversal.\n";
}

void checkDesktopDrag(const InputMasterKey& keys, bool desktopPositions)
{
    std::vector<InputEvent> events;
    std::array<InputClock::time_point, 100> sent{};
    std::vector<InputClock::time_point> received;
    std::promise<void> released;
    std::promise<void> tail;
    InputLink controller, host;
    const auto from = controller.open("127.0.0.1", "127.0.0.1", keys, false);
    const auto to = host.open("127.0.0.1", "127.0.0.1", keys, true);
    require(from && to, "Open desktop drag loopback");
    controller.setPeerPort(to, desktopPositions);
    host.setPeerPort(from);
    host.setReceiveHandler([&](InputEvent event) {
        received.push_back(InputClock::now());
        events.push_back(event);
        if (event.kind == InputKind::buttonUp) released.set_value();
        if (event.kind == InputKind::absoluteMove && event.x == 999) tail.set_value();
    });
    require(controller.send({InputKind::absoluteMove, 10, 20, 1})
            && controller.send({InputKind::buttonDown, 1, 0, 1}), "Press at the initial position");
    const auto start = InputClock::now();
    for (int i = 0; i < 100; ++i) {
        while (InputClock::now() < start + i * 1ms) std::this_thread::yield();
        sent[i] = InputClock::now();
        require(controller.send({InputKind::absoluteMove, 100 + i, 200 + i, 1}), "Drag at 1000 Hz");
    }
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
    std::vector<long long> ages;
    for (std::size_t i = 2; i + 3 < events.size(); ++i) {
        const auto& point = events[i];
        require(point.kind == InputKind::absoluteMove && point.x >= 100 && point.x <= 199
                && point.x > events[i - 1].x && point.y == point.x + 100,
                "Never rewind the drag or cross a button edge");
        ages.push_back(std::chrono::duration_cast<std::chrono::microseconds>(received[i] - sent[point.x - 100]).count());
    }
    require(!ages.empty() && ages.size() <= sent.size(), "Deliver positions during the drag");
    std::ranges::sort(ages);
    std::cout << (desktopPositions ? "Desktop UDP" : "Legacy KCP") << " left drag: " << ages.size()
              << " updates for 100 reports, p95 " << ages[(ages.size() * 95 - 1) / 100]
              << " us, max " << ages.back() << " us.\n";
}

void checkRightDrag(const InputMasterKey& keys)
{
    std::promise<void> entered, resume;
    auto queued = resume.get_future();
    InputLink controller, host;
    const auto from = controller.open("127.0.0.1", "127.0.0.1", keys, false);
    const auto to = host.open("127.0.0.1", "127.0.0.1", keys, true);
    require(from && to, "Open right drag loopback");
    controller.setPeerPort(to, true);
    host.setPeerPort(from);
    controller.setReceiveHandler([&](InputEvent) {
        entered.set_value();
        queued.wait_for(1s);
    });
    require(host.send({InputKind::wheel, 120}) && entered.get_future().wait_for(1s) == std::future_status::ready,
            "Hold the sender until an entire right drag is queued");

    constexpr auto right = std::to_underlying(MouseButton::right);
    constexpr std::array path{1000, 1600, 2200, 1600, 1000};
    constexpr auto left = std::to_underlying(MouseButton::left);
    require(controller.send({InputKind::buttonDown, right, 0, 1})
            && controller.send({InputKind::buttonDown, left, 0, 1})
            && controller.send({InputKind::buttonUp, left, 0, 1}), "Keep right held through a left click");
    for (const int x : path)
        require(controller.send({InputKind::absoluteMove, x, 500, 1}), "Queue a fast turn and reversal");
    require(controller.send({InputKind::buttonUp, right, 0, 1})
            && controller.send({InputKind::absoluteMove, 1200, 500, 1})
            && controller.send({InputKind::absoluteMove, 1300, 500, 1}), "Release and resume ordinary movement");
    resume.set_value();

    std::vector<InputEvent> events;
    const auto deadline = InputClock::now() + 1s;
    while ((events.empty() || events.back().x != 1300) && InputClock::now() < deadline) {
        require(host.service([&](InputEvent e) { events.push_back(e); }), "Receive right drag");
        std::this_thread::sleep_for(1ms);
    }
    require(events.size() == path.size() + 5 && events.front().kind == InputKind::buttonDown
            && events.front().x == right && events[2].kind == InputKind::buttonUp && events[2].x == left
            && events[path.size() + 3].kind == InputKind::buttonUp && events.back().x == 1300,
            "Keep all right drag positions and coalesce only after release");
    for (std::size_t i = 0; i < path.size(); ++i)
        require(events[i + 3].kind == InputKind::absoluteMove && events[i + 3].x == path[i],
                "Preserve the turn and reversal in order");
    std::cout << "Right drag: kept all " << path.size() << " positions, coalesced after release.\n";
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
    checkAsyncPlayback(keys);
    checkMotionLoss(keys, false);
    checkMotionLoss(keys, true);
    checkDesktopBacklog(keys);
    checkDesktopDrag(keys, true);
    checkDesktopDrag(keys, false);
    checkRightDrag(keys);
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
    std::vector<int> masks;
    Playback playback([&](InputEvent event) {
        masks.push_back(event.x);
        return event.kind == InputKind::lockKeys;
    });
    Playback unbound;
    require(!unbound.supportsLockKeys() && !unbound.apply({InputKind::lockKeys, 3}) && playback.supportsLockKeys(),
            "Only negotiate lock targets with a backend that can handle them");
    bool dropped = false;
    bool holdMouse = true;
    QByteArray oldClick;
    int packets = 0;
    const auto pump = [&] {
        require(controller.service([](InputEvent) {}) && host.service([&](InputEvent e) {
            delivered.push_back(e.kind);
            if (e.kind == InputKind::lockKeys) require(playback.apply(e), "Apply a negotiated lock target");
        }), "Service independent input lanes");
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
    require(!controller.send({InputKind::lockKeys, 0}), "Legacy capture cannot send lock targets");
    controller.setPeerPort(relay.localPort(), false, false, true);
    require(controller.send({InputKind::lockKeys, 1}), "Send a target to a peer that has not negotiated it");
    require(controller.send({InputKind::buttonDown, 1}), "Queue mouse press");
    until([&] { return dropped; });
    require(controller.send({InputKind::keyDown, 30}) && controller.send({InputKind::keyUp, 30}), "Queue keyboard edges");
    until([&] { return delivered.size() >= 2; });
    require(delivered == std::vector{InputKind::keyDown, InputKind::keyUp}, "Mouse loss must not delay key release");
    require(masks.empty(), "Ignore lock targets until both peers support them");
    host.setPeerPort(relay.localPort(), false, false, true);
    require(!host.send({InputKind::lockKeys, 1}) && !controller.send({InputKind::cursorDelta, 1})
            && !controller.send({InputKind::rawTurn, 2}), "Lock state is one-way and local motion stays local");
    for (const auto invalid : {InputEvent{InputKind::lockKeys, -1}, InputEvent{InputKind::lockKeys, 4},
                               InputEvent{InputKind::lockKeys, 1, 1}})
        require(!controller.send(invalid) && !playback.apply(invalid), "Reject invalid lock target fields");
    delivered.clear();
    require(controller.send({InputKind::lockKeys, 3}) && controller.send({InputKind::lockKeys, 3})
            && controller.send({InputKind::keyDown, 30}) && controller.send({InputKind::keyUp, 30})
            && controller.send({InputKind::lockKeys, 0}), "Queue repeated targets and a key in one lane");
    until([&] { return delivered.size() >= 5; });
    require(delivered == std::vector{InputKind::lockKeys, InputKind::lockKeys, InputKind::keyDown,
                                     InputKind::keyUp, InputKind::lockKeys} && playback.releaseAll()
            && masks == std::vector{3, 3, 0}, "Keep target order without retaining a pressed lock key");
    delivered.clear();
    holdMouse = false;
    require(controller.send({InputKind::buttonUp, 1}), "Queue mouse release after loss");
    until([&] { return delivered.size() >= 2; });
    require(delivered[0] == InputKind::buttonDown && delivered[1] == InputKind::buttonUp, "Repair mouse edges in order");
    const auto settle = std::chrono::steady_clock::now() + 250ms;
    while (std::chrono::steady_clock::now() < settle) { pump(); std::this_thread::sleep_for(2ms); }
    const auto before = packets;
    const auto idle = std::chrono::steady_clock::now() + 3300ms;
    while (std::chrono::steady_clock::now() < idle) { pump(); std::this_thread::sleep_for(2ms); }
    require(packets == before, "No input heartbeat or reconnect traffic while idle");
    host.discardDesktopInput(3);
    delivered.clear();
    require(controller.send({InputKind::buttonDown, 2, 0, 2})
            && controller.send({InputKind::lockKeys, 2, 0, 2})
            && controller.send({InputKind::keyDown, 30, 0, 2})
            && controller.send({InputKind::buttonUp, 2, 0, 3})
            && controller.send({InputKind::keyUp, 30, 0, 3}), "Send delayed input across a desktop change");
    until([&] { return delivered.size() >= 2; });
    require(delivered.size() == 2 && std::ranges::contains(delivered, InputKind::buttonUp)
            && std::ranges::contains(delivered, InputKind::keyUp), "Keep both input lanes but drop old desktop events");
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
