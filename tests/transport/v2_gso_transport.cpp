module;
#include <winsock2.h>
#include <ws2tcpip.h>
#include <timeapi.h>

module kivovik.stream_transport;

import kivovik.transport;
import :delivery_tracker;
import :batch_writer;
import :send_state;
import kivovik.video;
import std;

namespace kivovik::stream {
struct TransportTestAccess {
    static void useOversizedGsoBatch(UdpGsoSender& sender)
    {
        sender.impl_->writer.sendSegments = [](const UdpEndpoint& endpoint, std::span<const std::byte>, std::size_t) {
            // Get a real WSAEMSGSIZE without changing routes.
            static const std::array<std::byte, maxIpv4UdpBytes + 1> oversized{};
            return endpoint.send(oversized);
        };
    }
    static auto holdFeedbackForBurst(UdpGsoSender& sender, TransportTime start,
                                     std::span<const std::chrono::milliseconds> ages)
    {
        std::unique_lock lock(sender.impl_->deliveryMutex);
        std::uint32_t seq = 0;
        for (const auto age : ages) {
            const auto at = start - age;
            const DeliveryTracker::Packet packet{++seq, 1, timestampUs(at), 1000, false};
            sender.impl_->delivery.sent(at, std::span(&packet, 1), packet.wireBytes);
        }
        return lock;
    }
    static auto senderRtt(const UdpGsoSender& sender) { return sender.impl_->rtt.load(); }
    static void repeatLoss(UdpGsoSender& sender, LossRecoverPayload loss)
    {
        sender.impl_->recover(loss, TransportClock::now());
    }
    static auto gsoFunction(UdpGsoSender& sender) { return sender.impl_->writer.sendSegments.load(); }
    static void restoreGso(UdpGsoSender& sender, GsoBatchWriter::SendSegments function)
    {
        sender.impl_->writer.sendSegments = function;
    }
    static void rejectGso(UdpGsoSender& sender)
    {
        sender.impl_->writer.sendSegments = [](const UdpEndpoint&, std::span<const std::byte>, std::size_t) -> int {
            return WSAEOPNOTSUPP;
        };
    }
};
}

namespace {
using namespace kivovik::stream;
using namespace std::chrono_literals;

void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

class LoopbackRelay {
public:
    explicit LoopbackRelay(const UdpTransportConfig& cfg)
        : host({cfg.localAddress, UdpReceiveMode::Nonblocking}),
          controller({cfg.localAddress, UdpReceiveMode::Nonblocking}),
          feedbackProtection(cfg.keys.videoH2C, cfg.keys.videoC2H) {}

    void pump()
    {
        forward(host, controller, true);
        forward(controller, host, false);
        while (!delayed.empty() && delayed.front().at <= TransportClock::now()) {
            require(!delayed.front().destination->send(delayed.front().bytes), "Forward a delayed loopback datagram");
            delayed.pop_front();
        }
    }

    UdpEndpoint host, controller;
    PacketProtection feedbackProtection;
    std::uint32_t dropFrame = 0;
    std::vector<std::uint16_t> dropShards;
    bool dropRetx = false;
    std::chrono::milliseconds oneWayDelay{};
    std::chrono::milliseconds predictionTailDelay{};
    std::optional<std::uint16_t> dropTailFrom;
    std::vector<std::uint32_t> lossTimes;
    std::vector<LossRecoverPayload> lossRequests;
    std::vector<std::pair<FeedbackPayload, TransportTime>> reports;
    std::array<bool, 2> sawMode{};
    std::set<std::uint16_t> probeMtus, ackMtus;

private:
    struct DelayedDatagram {
        TransportTime at;
        const UdpEndpoint* destination;
        std::vector<std::byte> bytes;
    };
    std::deque<DelayedDatagram> delayed;

    void forward(UdpEndpoint& from, const UdpEndpoint& to, bool video)
    {
        std::array<std::byte, maxProbeMtu> packet, clear;
        TransportTime now;
        for (;;) {
            const auto size = from.read(packet, now);
            if (size < 0) break;
            if (!size) continue;
            const auto bytes = std::span(packet).first(size);
            const auto h = readPacketHeader(bytes);
            require(h.has_value(), "GSO must cut only on authenticated datagram boundaries");
            if (h->type == PacketType::PmtuProbe || h->type == PacketType::PmtuAck) {
                // PMTU payloads are authenticated cleartext and remain unchanged through the relay.
                const auto payload = bytes.subspan(packetHeaderBytes, bytes.size() - packetOverheadBytes);
                const auto pmtu = readPmtu(h->type, payload);
                require(pmtu.has_value(), "Parse the authenticated probe padding and ACK");
                (h->type == PacketType::PmtuProbe ? probeMtus : ackMtus).insert(pmtu->probedMtu);
            }
            if (video && h->type == PacketType::Data)
                sawMode[bool(h->flags & encryptedFlag)] = true;
            if (video && h->frameId == dropFrame
                && (h->type == PacketType::Data || (dropRetx && h->type == PacketType::Retx))
                && (std::ranges::find(dropShards, h->shardIndex) != dropShards.end()
                    || (dropTailFrom && h->shardIndex >= *dropTailFrom)))
                continue;
            if (!video && h->type == PacketType::LossRecover) {
                lossTimes.push_back(h->sendTsUs);
                const auto opened = feedbackProtection.open(bytes, clear);
                const auto loss = opened ? readLossRecover(opened->payload) : std::nullopt;
                require(loss.has_value(), "Authenticate and parse the decoder recovery request");
                lossRequests.push_back(*loss);
            }
            if (!video && h->type == PacketType::Feedback) {
                const auto opened = feedbackProtection.open(bytes, clear);
                require(opened.has_value(), "Authenticate feedback on the wire");
                const auto feedback = readFeedback(opened->payload);
                require(feedback && (feedback->recvBitmap & 1) && !feedback->groups.empty(), "Decode the binary feedback window");
                reports.emplace_back(*feedback, now);
            }
            const auto tailDelay = video && h->type == PacketType::Data && h->frameId == 2
                && h->shardIndex + 8 >= h->dataShards ? predictionTailDelay : 0ms;
            const auto delay = oneWayDelay + tailDelay;
            if (delay == 0ms) require(!to.send(bytes), "Forward a loopback datagram");
            else delayed.push_back({now + delay, &to, {bytes.begin(), bytes.end()}});
        }
    }
};

template<class Predicate>
void waitFor(LoopbackRelay& relay, Predicate predicate, const char* failure)
{
    const auto end = TransportClock::now() + 2s;
    do {
        relay.pump();
        if (predicate()) return;
        std::this_thread::sleep_for(100us);
    } while (TransportClock::now() < end);
    throw std::runtime_error(failure);
}

std::vector<std::byte> pattern(std::size_t size)
{
    std::vector<std::byte> data(size);
    std::mt19937 random(static_cast<unsigned>(size));
    for (auto& byte : data) byte = static_cast<std::byte>(random());
    return data;
}

std::vector<std::byte> enqueue(UdpGsoSender& sender, std::uint32_t id, std::size_t size, bool keyframe = false)
{
    auto bytes = pattern(size);
    require(sender.enqueue({id, {640, 480, 640, 480, 60, keyframe ? idrCodecFlag : std::uint8_t{}}, bytes}),
            "Enqueue a video frame");
    return bytes;
}

void expectFrame(LoopbackRelay& relay, UdpReceiver& receiver, std::uint32_t id, std::span<const std::byte> bytes)
{
    std::optional<TransportFrame> frame;
    waitFor(relay, [&] { frame = receiver.takeFrame(); return frame.has_value(); }, "Receive the reassembled frame");
    require(frame->frameId == id && frame->header.payloadBytes == bytes.size()
        && std::ranges::equal(frame->bytes, bytes), "Preserve the exact frame and trim the padded tail");
}

void checkReadEventAfterBurst()
{
    UdpEndpoint receiver({"127.0.0.1", UdpReceiveMode::EventDriven});
    UdpEndpoint sender({"127.0.0.1"});
    require(receiver.setPeer({"127.0.0.1", sender.localPort()})
        && sender.setPeer({"127.0.0.1", receiver.localPort()}), "Connect event-driven UDP on loopback");
    std::array<std::byte, 16> packet{};
    for (int i = 0; i < 40; ++i) require(!sender.send(packet), "Queue a burst larger than one read batch");
    TransportTime at{};
    for (const auto count : {32, 8}) {
        require(receiver.waitUntil(TransportClock::now() + 250ms), "Unread UDP packets signal FD_READ again");
        for (int i = 0; i < count; ++i)
            require(receiver.read(packet, at) == int(packet.size()), "Drain the next UDP batch");
    }
}

void checkFeedbackClock()
{
    DeliveryTracker tracker;
    const auto start = TransportClock::now();
    const auto sent = [&](std::uint32_t seq, TransportTime at) {
        const DeliveryTracker::Packet packet{seq, seq, timestampUs(at), 1000, false};
        tracker.sent(at, std::span(&packet, 1), 1000);
    };
    const auto report = [&](std::uint32_t seq, TransportTime at, std::vector<FeedbackGroup> groups) {
        return tracker.acknowledge({.ackSeq = seq, .recvBitmap = 1, .echoSendTsUs = timestampUs(at),
            .groups = std::move(groups)}, at + 10ms);
    };
    sent(1, start);
    require(report(1, start, {{0, 0}}).has_value(), "Establish a feedback clock");
    sent(2, start + 500ms);
    sent(3, start + 505ms);
    const auto resumed = report(3, start + 505ms, {{1, 65535}, {0, 1250}});
    const auto origin = std::chrono::duration_cast<std::chrono::microseconds>(start.time_since_epoch());
    require(resumed && resumed->groups.size() == 1 && resumed->groups.front().recvDelta == 5ms
        && resumed->groups.front().arrivalTime == origin + 505ms, "Re-anchor after a saturated receive gap");
    sent(5, start + 545ms);
    sent(6, start + 551ms);
    const auto missing = report(6, start + 551ms, {{2, 500}, {1, 500}, {0, 1500}});
    require(missing && missing->groups.size() == 1 && missing->groups.front().recvDelta == 6ms
        && missing->groups.front().arrivalTime == origin + 551ms, "Re-anchor after a missing group");
}

void checkLowRateSendWindows()
{
    DeliveryTracker tracker;
    constexpr double targetBps = 327'000;
    const auto start = TransportClock::now();
    TransportTime now;
    bool sawShortTrough = false;
    for (std::uint32_t frame = 0; frame < 36; ++frame) {
        now = start + std::chrono::microseconds{frame * 1'000'000 / 30};
        const std::uint32_t bytes = frame % 9 < 6 ? 800 : 1800;
        const DeliveryTracker::Packet packet{frame, frame, timestampUs(now), bytes, false};
        tracker.sent(now, std::span(&packet, 1), bytes);
        if (frame < 15) continue;
        const auto traffic = tracker.activity(now, 0, targetBps);
        require(traffic.sustainedSentBps >= 0.60 * targetBps && !traffic.appLimited && traffic.awaitingAck,
            "The 500 ms send window keeps 30 FPS motion active through six-frame troughs");
        if (frame % 9 == 5) {
            require(traffic.sentBps == 192'000 && traffic.sustainedSentBps == 240'000,
                "Six 800-byte frames produce 192 kbps while the last 15 frames produced 240 kbps");
            sawShortTrough = true;
        }
    }
    const auto idle = tracker.activity(now + 200ms, 0, targetBps);
    require(sawShortTrough && idle.sentBps == 0 && idle.sustainedSentBps > 0 && idle.appLimited && idle.awaitingAck,
        "Stopping for 200 ms immediately marks the drained queue application-limited despite recent activity");
    const auto expired = tracker.activity(now + 500ms, 0, targetBps);
    require(expired.sustainedSentBps == 0, "The last packet expires from the sustained window at 500 ms");
    std::cout << "v2 UDP 30 FPS: 192 kbps over 200 ms, 240 kbps over 500 ms, idle after 200 ms\n";
}

void checkFeedbackBurst(const UdpTransportConfig& config)
{
    UdpEndpoint peer({config.localAddress});
    PacketProtection protection(config.keys.videoC2H, config.keys.videoH2C);
    std::promise<SenderFeedback> result;
    auto future = result.get_future();
    std::atomic<unsigned> callbacks{};
    TransportTime expireLossAt{};
    UdpGsoSender sender(config, {config.localAddress, peer.localPort()}, {
        .feedback = [&](SenderFeedback feedback) {
            if (++callbacks == 1) result.set_value(std::move(feedback));
        },
        // Age the first report's two missing packets out of the 200 ms window before the tail.
        .lossRecover = [&](LossRecoverPayload) { std::this_thread::sleep_until(expireLossAt); }});
    require(peer.setPeer({config.localAddress, sender.localPort()}), "Connect the feedback burst on loopback");
    const std::array ages{170ms, 170ms, 135ms, 129ms, 35ms, 32ms, 30ms};
    const auto start = TransportClock::now();
    auto held = TransportTestAccess::holdFeedbackForBurst(sender, start, ages);
    expireLossAt = start + 40ms;
    std::array<std::byte, maxProbeMtu> clear, packet;
    const auto send = [&](PacketType type, std::size_t length) {
        const auto size = protection.seal({.type = type, .flags = encryptedFlag}, std::span(clear).first(length), packet);
        require(length && size && !peer.send(std::span(packet).first(size)), "Send an encrypted control datagram");
    };
    const auto report = [&](std::uint32_t seq, std::uint64_t bitmap, std::uint32_t holdUs,
                            std::vector<FeedbackGroup> groups, unsigned frame) {
        const FeedbackPayload feedback{.ackSeq = seq, .recvBitmap = bitmap,
            .echoSendTsUs = timestampUs(start - ages[seq - 1]), .holdTimeUs = holdUs, .deliveredSpanUs = 20'000,
            .totalRepaired = frame, .lastCompletedFrame = frame, .groups = std::move(groups)};
        send(PacketType::Feedback, writeFeedback(feedback, clear));
    };

    report(4, 3, 0, {{1, 0}, {0, 1500}}, 1);
    send(PacketType::LossRecover, writeLossRecover({.lostFrameId = 1}, clear));
    report(6, 1, 36'000, {{0, 1800}}, 2);
    report(7, 1, 0, {{0, 2000}}, 3);
    report(7, 1, 0, {}, 4); // New completion metadata, no advancing delivery sample.
    held.unlock();
    require(future.wait_for(2s) == std::future_status::ready, "Drain the queued feedback");
    const auto feedback = future.get();
    require(callbacks == 1 && feedback.wire.ackSeq == 7 && feedback.wire.lastCompletedFrame == 4
            && feedback.wire.totalRepaired == 4 && feedback.receivedAt >= expireLossAt,
        "The entire burst issues one callback with the latest wire report after immediate recovery");
    require(feedback.rtt && *feedback.rtt >= 35ms && *feedback.rtt <= feedback.receivedAt - start
            && TransportTestAccess::senderRtt(sender) == *feedback.rtt, "The middle report supplies the minimum RTT to both consumers");
    require(feedback.groups.size() == 3 && feedback.groups[0].recvDelta == 6ms
            && feedback.groups[1].recvDelta == 7200us && feedback.groups[2].recvDelta == 8ms,
        "Keep forward packet groups from all three advancing reports in arrival order");
    const auto recent = [&](unsigned seq) { return feedback.receivedAt - (start - ages[seq - 1]) < 200ms; };
    require(feedback.receivedPackets == recent(3) + recent(4) + recent(6) + recent(7)
            && feedback.lostPackets == 2 && feedback.maxLossRun == 2,
        "Use the latest receive count and retain contiguous loss that expired before the final report");
    require(feedback.delivery.bytes == 4000 && feedback.delivery.sendElapsed == 140ms,
        "The last advancing sample includes every distinct delivered byte and its full send span");
    std::cout << "v2 UDP feedback burst: 4 reports -> " << callbacks.load() << " callback, min RTT "
              << feedback.rtt->count() << " us, 3 forward groups, 4000 B / 140 ms, 2 losses (run 2)\n";
}

void checkDecodeBackpressure(const UdpTransportConfig& config)
{
    using namespace kivovik;
    LoopbackRelay relay(config);
    UdpReceiver receiver(config);
    std::atomic<std::uint32_t> latestAck{};
    UdpGsoSender sender(config, {config.localAddress, relay.host.localPort()}, {
        .feedback = [&](SenderFeedback feedback) { if (feedback.receivedPackets) latestAck = feedback.wire.ackSeq; }});
    require(relay.host.setPeer({config.localAddress, sender.localPort()})
        && relay.controller.setPeer({config.localAddress, receiver.localPort()})
        && receiver.start({config.localAddress, relay.controller.localPort()}), "Connect the decoder backpressure relay");
    waitFor(relay, [&] { return sender.videoReady() && receiver.videoReady(); }, "Start backpressure relay video");

    constexpr int width = 640, height = 360;
    SoftwareVideoEncoder encoder(width, height);
    VideoDecoder decoder;
    std::vector<std::uint32_t> pixels(width * height, 0xff135791);
    std::vector<EncodedVideoFrame> accessUnits;
    for (int i = 0; i < 11; ++i) {
        std::fill_n(pixels.begin() + 1024 * i, 1024, 0xffabcdef);
        auto frame = encoder.encode(pixels);
        require(frame && frame->keyFrame == (i == 0), "Generate a continuous decoder backpressure test sequence");
        accessUnits.push_back(std::move(*frame));
    }
    const auto send = [&](std::uint32_t id) {
        const auto& frame = accessUnits[id - 1];
        require(sender.enqueue({id, {width, height, width, height, 60, frame.keyFrame ? idrCodecFlag : std::uint8_t{}},
            frame.bytes}), "Send a backpressured access unit");
    };
    const auto start = TransportClock::now();
    auto latestFeedback = start;
    std::uint32_t ack = 0;
    unsigned advances = 0;
    for (std::uint32_t id = 1; id <= 10; ++id) {
        send(id);
        waitFor(relay, [&] {
            const auto now = TransportClock::now();
            if (const auto nextAck = latestAck.load(); nextAck != ack) {
                ack = nextAck;
                latestFeedback = now;
                ++advances;
            }
            require(now - latestFeedback < 120ms, "No active-sender feedback timeout while the decode queue is full");
            return now >= start + id * 55ms;
        }, "Keep sending video through the backpressure period");
    }
    require(advances >= 9 && relay.reports.back().first.lastCompletedFrame == 2,
        "The sender receives new acknowledgements throughout a 550 ms consumption pause");
    for (std::uint32_t id = 1; id <= 11; ++id) {
        if (id == 11) send(id);
        std::optional<TransportFrame> frame;
        waitFor(relay, [&] { frame = receiver.takeFrame(); return frame.has_value(); }, "Drain the backlog in order");
        auto& expected = accessUnits[id - 1];
        require(frame->frameId == id && frame->bytes == expected.bytes, "Preserve the contiguous H.264 reference chain");
        expected.bytes = std::move(frame->bytes);
        require(decoder.decode(expected).has_value(), "Continue decoding without an IDR after backpressure");
    }
    require(relay.lossRequests.empty() && receiver.stats().lostFrames == 0, "Backpressure inside the frame window needs no recovery");
    std::cout << "v2 decoder backpressure: 550 ms, " << advances << " ACK advances, 11 decoded access units\n";
}

void checkSlowPrediction(const UdpTransportConfig& config)
{
    LoopbackRelay relay(config);
    relay.oneWayDelay = 16ms;
    relay.predictionTailDelay = 16ms;
    UdpReceiver receiver(config);
    UdpGsoSender sender(config, {config.localAddress, relay.host.localPort()});
    require(relay.host.setPeer({config.localAddress, sender.localPort()})
        && relay.controller.setPeer({config.localAddress, receiver.localPort()})
        && receiver.start({config.localAddress, relay.controller.localPort()}), "Connect the slow prediction relay");
    sender.setPacingRate(2'100'000);
    sender.setFec(10, 0);
    waitFor(relay, [&] { return sender.mtu() == maxProbeMtu && receiver.mtu() == maxProbeMtu; }, "Settle slow prediction PMTU");

    expectFrame(relay, receiver, 1, enqueue(sender, 1, 125, true));
    const auto before = TransportClock::now();
    const auto large = enqueue(sender, 2, 75'000);
    expectFrame(relay, receiver, 2, large);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(TransportClock::now() - before);
    const auto nearEnd = enqueue(sender, 3, 75'000);
    double remainingMs = 0;
    waitFor(relay, [&] {
        remainingMs = sender.pendingMs();
        return remainingMs <= 50.0;
    }, "Approach the last 60 ms of the next paced frame");
    require(remainingMs > 0, "Queue the successor while the older frame is still in flight");
    const auto following = enqueue(sender, 4, 40'000);
    expectFrame(relay, receiver, 3, nearEnd);
    expectFrame(relay, receiver, 4, following);
    const auto stats = receiver.stats();
    require(elapsed > 200ms && stats.lostFrames == 0 && stats.nacks == 0
        && sender.stats().retxPackets == 0 && relay.lossRequests.empty(),
        "Receive a slow 75 KB prediction and its successor without false loss or retransmissions");
    std::cout << "v2 slow P: 75 KB at 2.1 Mbps, " << elapsed.count() << " ms alone, next 75 KB finished with " << remainingMs << " ms left at enqueue, zero NACKs and no recovery\n";
}

void checkBacklogRecovery(const UdpTransportConfig& config)
{
    LoopbackRelay relay(config);
    UdpReceiver receiver(config);
    std::atomic<std::uint32_t> confirmed{};
    std::atomic<unsigned> drops{};
    std::atomic<LossRecoverPayload> dropped{};
    UdpGsoSender sender(config, {config.localAddress, relay.host.localPort()}, {
        .feedback = [&](SenderFeedback feedback) { confirmed = feedback.wire.lastCompletedFrame; },
        .lossRecover = [&](LossRecoverPayload loss) { dropped = loss; ++drops; }});
    require(relay.host.setPeer({config.localAddress, sender.localPort()})
        && relay.controller.setPeer({config.localAddress, receiver.localPort()})
        && receiver.start({config.localAddress, relay.controller.localPort()}), "Connect backlog recovery relay");
    sender.setPacingRate(2'530'000);
    sender.setFec(10, 0);
    waitFor(relay, [&] { return sender.videoReady() && receiver.videoReady(); }, "Start backlog video");
    expectFrame(relay, receiver, 1, enqueue(sender, 1, 125, true));
    waitFor(relay, [&] { return confirmed == 1; }, "Confirm recovery reference frame 1");
    const auto firstPacket = receiver.stats().packets;
    enqueue(sender, 2, 158'000);
    waitFor(relay, [&] { return receiver.stats().packets > firstPacket; }, "Start transmitting a costly P frame");
    const auto remainingMs = sender.pendingMs();
    require(remainingMs > 100 && remainingMs < 600, "Isolated frame is admissible until its queue starts growing");
    const auto queuedAt = TransportClock::now();
    enqueue(sender, 3, 1000);
    waitFor(relay, [&] { return drops.load() != 0; }, "Abandon an expensive frame when its successor queues");
    const auto dropMs = std::chrono::duration<double, std::milli>(TransportClock::now() - queuedAt).count();
    require(dropMs < 100 && dropped.load().lastCompletedFrame == 1 && dropped.load().lostFrameId == 2
        && !sender.enqueue({3, {}, pattern(125)}), "Notify exactly which reference survives and reject stale P frames");
    const auto recovery = pattern(32'000);
    require(sender.enqueue({4, {640, 480, 640, 480, 60, ltrRecoveryCodecFlag}, recovery}), "Enqueue a paced LTR recovery");
    expectFrame(relay, receiver, 4, recovery);
    expectFrame(relay, receiver, 5, enqueue(sender, 5, 125));
    const auto stats = receiver.stats();
    require(drops == 1 && stats.lostFrames == 2 && stats.missingShards > 0 && stats.nacks == 0
        && stats.lossRequests == 0 && relay.lossRequests.empty(), "Jump past the incomplete and unsent frames without requesting recovery again");
    const auto beforeSecond = receiver.stats().packets;
    enqueue(sender, 6, 158'000);
    waitFor(relay, [&] { return receiver.stats().packets > beforeSecond; }, "Start the next costly P frame");
    require(sender.enqueue({7, {640, 480, 640, 480, 60, ltrRecoveryCodecFlag}, recovery}), "Queue a ready LTR behind the costly frame");
    expectFrame(relay, receiver, 7, recovery);
    require(drops == 1 && receiver.stats().lossRequests == 0, "An already queued recovery jumps the backlog without duplication");
    std::cout << "v2 backlog: 158 KB P had " << remainingMs << " ms left, abandoned in " << dropMs
        << " ms with reference 1; delivered LTR 4 then P 5, " << stats.missingShards << " missing shards, 0 NACKs / LOSS_RECOVER\n";
}

void checkSlowIdr(const UdpTransportConfig& config)
{
    LoopbackRelay relay(config);
    relay.oneWayDelay = 16ms;
    std::atomic<unsigned> callbacks{};
    std::atomic<std::uint32_t> lastLoss{};
    UdpReceiver receiver(config);
    UdpGsoSender sender(config, {config.localAddress, relay.host.localPort()}, {
        .lossRecover = [&](LossRecoverPayload loss) { lastLoss = loss.lostFrameId; ++callbacks; }});
    require(relay.host.setPeer({config.localAddress, sender.localPort()})
        && relay.controller.setPeer({config.localAddress, receiver.localPort()})
        && receiver.start({config.localAddress, relay.controller.localPort()}), "Connect the 32 ms RTT relay");
    sender.setPacingRate(940'000);
    sender.setFec(10, 0);
    waitFor(relay, [&] { return sender.mtu() == maxProbeMtu && receiver.mtu() == maxProbeMtu; },
        "Converge PMTU through the delayed relay");
    const auto measured = receiver.stats().rtt;
    require(measured >= 32ms && measured < 45ms, "Measure the simulated path RTT");

    receiver.requestRecovery(1);
    waitFor(relay, [&] { return lastLoss == 1; }, "Deliver a hard decoder-reset request");
    const auto start = TransportClock::now();
    relay.dropFrame = 2;
    relay.dropShards = {5};
    const auto bytes = enqueue(sender, 2, 31'000, true);
    waitFor(relay, [&] { return TransportClock::now() - start >= 160ms; }, "Run beyond the original recovery deadlines");
    TransportTestAccess::repeatLoss(sender, {.lostFrameId = 1});
    expectFrame(relay, receiver, 2, bytes);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(TransportClock::now() - start);
    require(elapsed >= 230ms && elapsed < 370ms && callbacks == 1 && relay.lossRequests.size() == 2,
        "Complete a single slow IDR without cutting it off or sending extra loss requests");
    require(sender.stats().retxPackets > 0, "NACK repaired a missing shard of an in-progress recovery frame");

    receiver.requestRecovery(2);
    waitFor(relay, [&] { return lastLoss == 2; }, "Request another IDR before the tail-drop case");
    relay.dropFrame = 3;
    relay.dropShards.clear();
    relay.dropTailFrom = 13;
    relay.dropRetx = true;
    enqueue(sender, 3, 28'000, true);
    waitFor(relay, [&] {
        require(!receiver.takeFrame(), "Do not deliver an IDR whose tail was lost");
        return lastLoss == 3;
    }, "Request a new IDR using the abandoned recovery frame ID");
    require(relay.lossRequests.back().lastCompletedFrame == 0, "Abandoned IDR still requires a hard recovery");
    expectFrame(relay, receiver, 4, enqueue(sender, 4, 26'000, true));

    // A delayed LossRecover with a newer lostFrameId (distance > 0) must still not abort a newer in-progress slow IDR.
    sender.setPacingRate(300'000);
    receiver.requestRecovery(4);
    waitFor(relay, [&] { return lastLoss == 4; }, "Request a slow low-rate IDR");
    const auto callbacksBeforeSlow = callbacks.load();
    relay.dropFrame = 6;
    relay.dropShards = {4};
    relay.dropTailFrom = -1;
    relay.dropRetx = false;
    const auto slowBytes = enqueue(sender, 6, 18'000, true);
    const auto slowStart = TransportClock::now();
    waitFor(relay, [&] { return TransportClock::now() - slowStart >= 180ms; },
        "Let the slow IDR transmit well past the baseline recovery interval");
    TransportTestAccess::repeatLoss(sender, {.lastCompletedFrame = 4, .lostFrameId = 5});
    expectFrame(relay, receiver, 6, slowBytes);
    require(callbacks == callbacksBeforeSlow,
        "A newer in-progress slow IDR completes without being aborted by a newer-than-lastLoss stale frame report");
    std::cout << "v2 slow IDR: RTT=" << std::chrono::duration_cast<std::chrono::milliseconds>(measured).count()
        << " ms, 31 KB completed in " << elapsed.count() << " ms, NACK repaired a shard, lost tail replaced frame 3, 300 kbps slow IDR survived stale loss.\n";
}

void checkSingleShardLossAt40msRtt(const UdpTransportConfig& config)
{
    LoopbackRelay relay(config);
    relay.oneWayDelay = 20ms;
    UdpReceiver receiver(config);
    UdpGsoSender sender(config, {config.localAddress, relay.host.localPort()});
    require(relay.host.setPeer({config.localAddress, sender.localPort()})
        && relay.controller.setPeer({config.localAddress, receiver.localPort()})
        && receiver.start({config.localAddress, relay.controller.localPort()}), "Connect the 40 ms RTT NACK relay");
    sender.setPacingRate(20'000'000);
    sender.setFec(10, 0);
    waitFor(relay, [&] { return sender.mtu() == maxProbeMtu && receiver.mtu() == maxProbeMtu; },
        "Converge PMTU through the 40 ms RTT relay");
    require(receiver.stats().rtt >= 35ms, "Measure >= 35 ms RTT before testing 40 ms NACK recovery");

    expectFrame(relay, receiver, 1, enqueue(sender, 1, 125, true));

    // Drop single-shard P frame 2 while single-shard P frames 3 and 4 arrive at 60 FPS cadence.
    relay.dropFrame = 2;
    relay.dropShards = {0};
    const auto frame2 = enqueue(sender, 2, 200);
    const auto pace = [&](std::chrono::milliseconds delay) {
        const auto until = TransportClock::now() + delay;
        waitFor(relay, [&] { return TransportClock::now() >= until; }, "Advance 60 FPS frame interval");
    };
    pace(17ms);
    const auto frame3 = enqueue(sender, 3, 210);
    pace(17ms);
    const auto frame4 = enqueue(sender, 4, 220);

    expectFrame(relay, receiver, 2, frame2);
    expectFrame(relay, receiver, 3, frame3);
    expectFrame(relay, receiver, 4, frame4);

    // Drop the tail shard of a 2-shard P frame while the following complete P frame arrives 17 ms later.
    constexpr auto stride = shardStrideForMtu(maxProbeMtu, false);
    relay.dropFrame = 5;
    relay.dropShards = {1};
    const auto frame5 = enqueue(sender, 5, stride + 128);
    pace(17ms);
    const auto frame6 = enqueue(sender, 6, 230);

    expectFrame(relay, receiver, 5, frame5);
    expectFrame(relay, receiver, 6, frame6);

    // Let 16 complete successors occupy the reorder window before the missing frame returns.
    relay.dropFrame = 7;
    relay.dropShards = {0};
    for (std::uint32_t id = 7; id <= 23; ++id) {
        waitFor(relay, [&] { return sender.hasSpace(); }, "Pace the full reorder window");
        enqueue(sender, id, 180 + id);
    }
    for (std::uint32_t id = 7; id <= 23; ++id)
        expectFrame(relay, receiver, id, pattern(180 + id));

    const auto stats = receiver.stats();
    require(stats.lostFrames == 0 && stats.nacks >= 3 && sender.stats().retxPackets >= 3
        && stats.lossRequests == 0 && relay.lossRequests.empty(),
        "Recover absent single-shard and tail-lost P frames at 40 ms RTT without LOSS_RECOVER");
    std::cout << "v2 40 ms RTT NACK: recovered absent single-shard frame 2 and tail-lost frame 5 and full-window frame 7 via "
        << stats.nacks << " NACKs / " << sender.stats().retxPackets << " retx, 0 lost frames\n";

    relay.dropFrame = 24;
    relay.dropRetx = true;
    for (std::uint32_t id = 24; id <= 41; ++id) {
        waitFor(relay, [&] { return sender.hasSpace(); }, "Fill the reorder window before a recovery frame");
        enqueue(sender, id, 180 + id, id == 41);
    }
    expectFrame(relay, receiver, 41, pattern(221));
    require(receiver.stats().lostFrames == 17 && relay.lossRequests.empty(),
        "Accept a complete IDR after 16 successors when the missing prediction cannot be repaired");
}

void checkMissingVideoTail(const UdpTransportConfig& config)
{
    LoopbackRelay relay(config);
    relay.oneWayDelay = 20ms;
    UdpReceiver receiver(config);
    UdpGsoSender sender(config, {config.localAddress, relay.host.localPort()});
    require(relay.host.setPeer({config.localAddress, sender.localPort()})
        && relay.controller.setPeer({config.localAddress, receiver.localPort()})
        && receiver.start({config.localAddress, relay.controller.localPort()}), "Connect the still desktop relay");
    sender.setPacingRate(20'000'000);
    sender.setFec(10, 0);
    waitFor(relay, [&] { return sender.mtu() == maxProbeMtu && receiver.mtu() == maxProbeMtu; },
        "Converge PMTU before losing the last picture");
    const auto pace = [&](std::chrono::milliseconds delay) {
        const auto until = TransportClock::now() + delay;
        waitFor(relay, [&] { return TransportClock::now() >= until; }, "Advance the idle desktop clock");
    };
    expectFrame(relay, receiver, 1, enqueue(sender, 1, 125, true));

    // A still desktop has no next frame to expose a missing final picture.
    const auto beforeTail = receiver.stats();
    relay.dropFrame = 2;
    relay.dropShards = {0};
    const auto still = enqueue(sender, 2, 220);
    receiver.noteVideoTail(1);
    pace(50ms);
    receiver.noteVideoTail(19);
    pace(50ms);
    require(!receiver.takeFrame() && receiver.stats().nacks == beforeTail.nacks && relay.lossRequests.empty(),
        "Ignore completed and out-of-window hints without inventing missing frames");
    receiver.noteVideoTail(2);
    expectFrame(relay, receiver, 2, still);
    const auto afterTail = receiver.stats();
    require(afterTail.nacks > beforeTail.nacks && afterTail.lostFrames == beforeTail.lostFrames,
        "Retransmit an entirely absent still picture without a successor or an IDR");
    receiver.noteVideoTail(2);
    pace(80ms);
    require(receiver.stats().nacks == afterTail.nacks && relay.lossRequests.empty(),
        "A repeated hint after successful reassembly must keep the desktop quiet");

    relay.dropFrame = 3;
    relay.dropRetx = true;
    enqueue(sender, 3, 230);
    pace(90ms);
    receiver.noteVideoTail(3);
    waitFor(relay, [&] { return relay.lossRequests.size() >= 2; }, "Request recovery while the desktop stays still");
    require(relay.lossRequests.front().lastCompletedFrame == 2 && relay.lossRequests.front().lostFrameId == 3
        && receiver.stats().nacks == afterTail.nacks + 2, "Bound tail retries and preserve the last complete reference");
    pace(40ms);
    expectFrame(relay, receiver, 4, enqueue(sender, 4, 300, true));

    relay.dropRetx = false;
    relay.dropFrame = 5;
    const auto first = enqueue(sender, 5, 240);
    pace(40ms);
    relay.dropFrame = 6;
    const auto last = enqueue(sender, 6, 250);
    pace(90ms);
    receiver.noteVideoTail(6);
    expectFrame(relay, receiver, 5, first);
    expectFrame(relay, receiver, 6, last);
    require(receiver.stats().lostFrames == 1, "Recover two missing pictures in order from one tail hint");

    receiver.updateRtt(400ms);
    const auto beforeHighRtt = receiver.stats();
    const auto requests = relay.lossRequests.size();
    relay.dropFrame = 7;
    enqueue(sender, 7, 260);
    pace(90ms);
    receiver.noteVideoTail(7);
    waitFor(relay, [&] { return relay.lossRequests.size() > requests; }, "Recover a missing tail at high RTT");
    require(receiver.stats().nacks == beforeHighRtt.nacks && relay.lossRequests.back().lastCompletedFrame == 6
        && relay.lossRequests.back().lostFrameId == 7, "Skip NACKs for a high-latency idle tail");
    std::cout << "v2 idle tail: retransmit, burst, stale hints and high RTT recovery passed.\n";
}
}

extern "C" void checkV2GsoTransport()
{
    struct TimerResolution {
        TimerResolution() { timeBeginPeriod(1); }
        ~TimerResolution() { timeEndPeriod(1); }
    } timerResolution;
    std::array<std::byte, 32> secret{};
    std::ranges::generate(secret, [n = 0]() mutable { return static_cast<std::byte>(++n); });
    const UdpTransportConfig config{"127.0.0.1", deriveSessionKeys(secret)};
    constexpr auto stride = shardStrideForMtu(maxProbeMtu, false);
    static_assert(stride == 1376);
    LoopbackRelay relay(config);
    std::atomic<unsigned> losses{}, reports{};
    std::atomic<std::int64_t> rtt{-1};
    std::atomic<std::uint32_t> completed{};
    const UdpSenderCallbacks callbacks{
        [&](SenderFeedback feedback) {
            rtt = feedback.rtt ? feedback.rtt->count() : -1;
            completed = feedback.wire.lastCompletedFrame;
            ++reports;
        },
        [&](LossRecoverPayload) { ++losses; }};
    UdpGsoSender sender(config, {config.localAddress, relay.host.localPort()}, callbacks);
    UdpReceiver receiver(config);
    require(relay.host.setPeer({config.localAddress, sender.localPort()})
        && relay.controller.setPeer({config.localAddress, receiver.localPort()})
        && receiver.start({config.localAddress, relay.controller.localPort()}), "Connect both 127.0.0.1 endpoints");
    sender.setPacingRate(200'000'000);
    waitFor(relay, [&] { return sender.videoReady() && receiver.videoReady() && sender.mtu() == 1440 && receiver.mtu() == 1440; },
            "Authenticate the UDP handshake and converge to a 1440 B path MTU");
    const std::set<std::uint16_t> expectedMtus{1200, 1280, 1360, 1440};
    require(relay.probeMtus == expectedMtus && relay.ackMtus == expectedMtus, "Probe and acknowledge all four MTU sizes");
    require(sender.stats().gsoEnabled, "Enable Winsock UDP segmentation on loopback");

    std::uint32_t id = 0;
    for (int parity : {1, 2}) {
        sender.setFec(10, parity);
        for (bool encrypted : {true, false, true}) {
            sender.setEncrypted(encrypted);
            ++id;
            const auto bytes = enqueue(sender, id, 9 * stride + 91, id == 1);
            expectFrame(relay, receiver, id, bytes);
        }
    }
    const auto gso = sender.stats();
    require(gso.gsoEnabled && gso.gsoBatches && gso.gsoShortTailBatches && receiver.stats().authFailures == 0,
            "Send authentic short-tail GSO batches in both encryption modes");
    require(relay.sawMode[0] && relay.sawMode[1], "Observe both GCM and GMAC media on one connection");

    waitFor(relay, [&] { return completed == id; }, "Report a completed frame below the 48-packet threshold");
    const auto lastFeedback = relay.reports.size();
    ++id;
    expectFrame(relay, receiver, id, enqueue(sender, id, 55 * stride + 311));
    waitFor(relay, [&] { return relay.reports.size() >= lastFeedback + 2 && completed == id; },
            "Report at the 48-packet boundary and again at the 20 ms deadline");
    require(reports > 0 && rtt >= 0 && rtt < 60'000, "Decode an RTT sample with receiver hold time removed");

    for (int parity : {1, 2}) {
        sender.setFec(10, parity);
        relay.dropFrame = ++id;
        relay.dropShards = parity == 1 ? std::vector<std::uint16_t>{7} : std::vector<std::uint16_t>{0, 7};
        const auto before = receiver.stats().repaired;
        const auto retx = sender.stats().retxPackets;
        expectFrame(relay, receiver, id, enqueue(sender, id, 7 * stride + 12));
        require(receiver.stats().repaired == before + parity && sender.stats().retxPackets == retx,
                "Restore missing data including the short tail with RS parity and zero retransmissions");
    }

    sender.setFec(10, 0);
    relay.dropFrame = ++id;
    relay.dropShards = {0};
    const auto previousRetx = sender.stats().retxPackets;
    expectFrame(relay, receiver, id, enqueue(sender, id, 3 * stride + 83));
    require(sender.stats().retxPackets == previousRetx + 1 && receiver.stats().nacks,
            "Recover one missing shard from the sent ring after a NACK");

    relay.dropFrame = ++id;
    relay.dropRetx = true;
    enqueue(sender, id, 3 * stride + 11);
    waitFor(relay, [&] { return relay.lossTimes.size() >= 2 && losses > 0; }, "Abandon an unrecoverable frame and send paired LOSS_RECOVER");
    const auto lossGap = std::chrono::microseconds(wrappedDifference(relay.lossTimes[1], relay.lossTimes[0]));
    std::cout << "v2 loss pair gap us=" << std::chrono::duration_cast<std::chrono::microseconds>(lossGap).count()
        << " callbacks=" << losses.load() << " lostFrames=" << receiver.stats().lostFrames << '\n';
    require(lossGap >= 1500us && losses == 1 && receiver.stats().lostFrames == 1,
            "Send the second loss request 2 ms after the first and coalesce the IDR callback");
    ++id;
    const auto recovery = pattern(325);
    require(sender.enqueue({id, {640, 480, 640, 480, 60, ltrRecoveryCodecFlag}, recovery}),
            "Enqueue a single-shard LTR recovery after loss");
    std::optional<TransportFrame> recovered;
    waitFor(relay, [&] { recovered = receiver.takeFrame(); return recovered.has_value(); },
            "Let a small LTR P frame through the recovery gate");
    require(recovered->frameId == id && recovered->isLtrRecovery() && !recovered->isIdr() && recovered->bytes == recovery,
            "Preserve the LTR recovery flag and P-frame payload");

    relay.dropFrame = 0;
    std::array<std::vector<std::byte>, 5> pending;
    const auto firstPending = id + 1;
    for (auto& bytes : pending) {
        waitFor(relay, [&] { return sender.hasSpace(); }, "Wait for a pending send slot");
        ++id;
        bytes = enqueue(sender, id, stride + id);
    }
    for (std::size_t i = 0; i < pending.size(); ++i)
        expectFrame(relay, receiver, firstPending + static_cast<std::uint32_t>(i), pending[i]);
    require(receiver.stats().lostFrames == 1, "Decode backpressure preserves every queued P frame in order");

    const auto nativeGso = TransportTestAccess::gsoFunction(sender);
    TransportTestAccess::useOversizedGsoBatch(sender);
    enqueue(sender, ++id, 2 * stride + 13);
    waitFor(relay, [&] { return sender.mtu() == 1200 && sender.stats().pmtuFallbacks == 1 && losses >= 2; },
            "Fall back to 1200 B after a real Winsock WSAEMSGSIZE");
    require(sender.stats().lastError == WSAEMSGSIZE, "Preserve the Winsock error code");
    TransportTestAccess::restoreGso(sender, nativeGso);
    ++id;
    expectFrame(relay, receiver, id, enqueue(sender, id, 3 * stride + 5, true));

    TransportTestAccess::rejectGso(sender);
    ++id;
    expectFrame(relay, receiver, id, enqueue(sender, id, 6 * stride + 13, true));
    require(!sender.stats().gsoEnabled && sender.stats().gsoFallbacks == 1, "Retry an unsupported GSO send using WSASendTo");
    require(sender.videoReady() && receiver.videoReady() && receiver.stats().authFailures == 0,
            "Keep both endpoints ready and authenticate every delivered packet after the MTU fallback");

    const auto firstHardRequest = relay.lossRequests.size();
    const auto previousLossCallbacks = losses.load();
    receiver.requestRecovery(id);
    waitFor(relay, [&] { return relay.lossRequests.size() > firstHardRequest; }, "Send decoder-reset recovery");
    const auto discardedLtr = pattern(96'805);
    require(sender.enqueue({++id, {640, 480, 640, 480, 60, ltrRecoveryCodecFlag}, discardedLtr}),
        "Send an in-flight multi-shard LTR after decoder reset");
    waitFor(relay, [&] {
        require(!receiver.takeFrame(), "Never deliver in-flight LTR while waiting for true IDR");
        return relay.lossRequests.size() >= firstHardRequest + 3 && losses >= previousLossCallbacks + 2;
    }, "Keep requesting IDR beyond the initial pair after receiving complete LTR");
    require(std::ranges::all_of(std::span(relay.lossRequests).subspan(firstHardRequest),
        [](const auto& loss) { return loss.lastCompletedFrame == 0; }), "Every decoder-reset retry requests a true IDR");
    std::cout << "v2 UDP decoder reset: repeated hard requests after rejected LTR\n";
    ++id;
    expectFrame(relay, receiver, id, enqueue(sender, id, 301, true));
    ++id;
    expectFrame(relay, receiver, id, enqueue(sender, id, 302));

    checkReadEventAfterBurst();
    checkFeedbackClock();
    checkLowRateSendWindows();
    checkFeedbackBurst(config);
    checkSlowIdr(config);
    checkDecodeBackpressure(config);
    checkSlowPrediction(config);
    checkBacklogRecovery(config);
    checkSingleShardLossAt40msRtt(config);
    checkMissingVideoTail(config);

    LoopbackRelay ccRelay(config);
    std::atomic<unsigned> burstGroups{};
    std::atomic<std::uint64_t> deliveryBytes{};
    std::atomic<bool> wrongDrain{};
    const auto start = TransportClock::now();
    kivovik::congestion::EjyCc cc({.userCapBps = 50'000'000, .initialBps = 12'000'000});
    UdpReceiver ccReceiver(config);
    UdpGsoSender ccSender(config, {config.localAddress, ccRelay.host.localPort()}, {
        .feedback = [&](SenderFeedback feedback) {
            const auto traffic = ccSender.traffic(cc.decision().currentBps);
            const auto now = std::chrono::duration_cast<kivovik::congestion::Time>(feedback.receivedAt - start);
            cc.onFeedback(now, {.rtt = feedback.rtt, .delivery = feedback.delivery, .groups = feedback.groups,
                .receivedPackets = feedback.receivedPackets, .lostPackets = feedback.lostPackets,
                .maxLossRun = feedback.maxLossRun}, traffic);
            ccSender.setPacingRate(cc.decision().pacingBps);
            if (cc.decision().state == kivovik::congestion::State::Drain) wrongDrain = true;
            burstGroups += static_cast<unsigned>(std::ranges::count_if(feedback.groups,
                [](const auto& group) { return group.isBurst; }));
            deliveryBytes += feedback.delivery.bytes;
        }});
    ccSender.setPacingRate(cc.decision().pacingBps);
    require(ccRelay.host.setPeer({config.localAddress, ccSender.localPort()})
        && ccRelay.controller.setPeer({config.localAddress, ccReceiver.localPort()})
        && ccReceiver.start({config.localAddress, ccRelay.controller.localPort()}), "Connect a second loopback for EjyCC");
    waitFor(ccRelay, [&] { return ccSender.videoReady() && ccReceiver.videoReady(); }, "Start EjyCC loopback media");
    const auto large = pattern(85'000);
    const auto burst = cc.burstBudget(true, ccSender.frameWireBytes(large.size()), large.size());
    TransportFrame burstFrame{1, {640, 480, 640, 480, 60, idrCodecFlag}, large};
    burstFrame.burst = burst;
    require(ccSender.enqueue(std::move(burstFrame)), "Enqueue an IDR with an EjyCC burst budget");
    expectFrame(ccRelay, ccReceiver, 1, large);
    waitFor(ccRelay, [&] { return burstGroups > 0 && deliveryBytes > 0; }, "Restore burst-marked groups and a delivery sample");
    const auto excess = ccSender.takeBurstExcess();
    require(!wrongDrain && excess > 0 && excess <= burst.burstCapBytes,
            "Bound actual burst excess and keep burst groups out of EjyCC delay overuse");
    ccReceiver.updateRtt(std::chrono::milliseconds(100));
    const auto spikedRtt = ccReceiver.stats().rtt;
    ccReceiver.updateRtt(std::chrono::milliseconds(20));
    ccReceiver.updateRtt(std::chrono::milliseconds(20));
    require(ccReceiver.stats().rtt < spikedRtt && ccReceiver.stats().rtt < std::chrono::milliseconds(50),
            "Smoothly update receiver RTT so a startup PMTU spike does not stall NACK recovery");
    std::cout << "v2 EjyCC loopback burstGroups=" << burstGroups.load() << " deliveryBytes=" << deliveryBytes.load()
        << " burstExcess=" << excess << '\n';

    std::cout << "v2 loopback GSO batches=" << gso.gsoBatches << " segments=" << gso.gsoSegments
        << " short-tail=" << gso.gsoShortTailBatches << " authFailures=" << receiver.stats().authFailures
        << " lossPairGapUs=" << std::chrono::duration_cast<std::chrono::microseconds>(lossGap).count()
        << " GSO fallback=" << sender.stats().gsoFallbacks << " MTU fallback=" << sender.stats().pmtuFallbacks << '\n';
}
