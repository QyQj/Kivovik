module;
#include <QEventLoop>
#include <QTimer>

module kivovik.tests;

import std;
import kivovik.session;
import kivovik.transport;
import kivovik.stream_transport;

namespace kivovik::tests {
namespace {
using namespace stream;

bool matchesHex(std::span<const std::byte> bytes, std::string_view hex)
{
    if (hex.size() != bytes.size() * 2) return false;
    for (auto value : bytes) {
        unsigned expected;
        const auto result = std::from_chars(hex.data(), hex.data() + 2, expected, 16);
        if (result.ec != std::errc{} || result.ptr != hex.data() + 2 || value != static_cast<std::byte>(expected))
            return false;
        hex.remove_prefix(2);
    }
    return true;
}

void checkPacketHeader()
{
    std::array<std::byte, packetHeaderBytes> storage;
    const auto buffer = std::span<std::byte>(storage);
    const PacketHeader header{PacketType::Fec, 3, 12, 4, 1376, 0x12345678, 0x89abcdef, 0x0031, 39, 0xfedcba98};
    require(writePacketHeader(header, buffer) &&
            matchesHex(buffer.first(packetHeaderBytes), "874b05601234567889abcdef00310027fedcba98"),
            "EjyStream v2 packet header byte layout");
    const auto parsed = readPacketHeader(buffer.first(packetHeaderBytes));
    require(parsed && parsed->type == header.type && parsed->flags == header.flags && parsed->fecK == 12
            && parsed->fecM == 4 && parsed->shardStride == 1376 && parsed->packetSeq == header.packetSeq
            && parsed->frameId == header.frameId && parsed->shardIndex == header.shardIndex
            && parsed->dataShards == header.dataShards && parsed->sendTsUs == header.sendTsUs, "Decode packet header");
    require(wrappedDifference(1, 0xfffffffe) == 3 && wrappedDifference(0xfffffffe, 1) == -3,
            "Signed modular timestamp subtraction");
    require(!readPacketHeader(buffer.first(19)) && !writePacketHeader({.fecK = 0}, buffer),
            "Reject short header and unrepresentable K");
    buffer[0] ^= std::byte{0x40};
    require(!readPacketHeader(buffer), "Reject wrong version");
    buffer[0] = std::byte{0xa0};
    require(!readPacketHeader(buffer), "Reject reserved packet type");
}

void checkVideoPayloads()
{
    std::array<std::byte, 1200> storage;
    const auto buffer = std::span<std::byte>(storage);
    require(groupDataShards(12, 39, 3) == 3 && groupDataShards(12, 39, 4) == 0
            && fecShardIndex(3, 1) == 0x31 && fecGroupIndex(0x31) == 3 && fecParityOrdinal(0x31) == 1
            && !fecShardIndex(4096, 1) && !fecShardIndex(3, 16), "FEC tail group and parity index");

    const FrameHeader frame{1920, 1080, 1280, 720, 60, 5, 0x12345, 0x23456, 0x34567, 80'000};
    require(writeFrameHeader(frame, buffer) &&
            matchesHex(buffer.first(frameHeaderBytes), "07800438050002d03c05000123450002345600034567ffff"),
            "24-byte frame header with saturated capture time");
    const auto readFrame = readFrameHeader(buffer);
    require(readFrame && readFrame->sourceWidth == 1920 && readFrame->sourceHeight == 1080
            && readFrame->encodedWidth == 1280 && readFrame->encodedHeight == 720 && readFrame->fps == 60
            && readFrame->codecFlags == 5 && readFrame->payloadBytes == frame.payloadBytes
            && readFrame->encodeTimeUs == frame.encodeTimeUs && readFrame->prepTimeUs == frame.prepTimeUs
            && readFrame->captureToEnqueueUsSat == 65535 && !readFrameHeader(buffer.first(23)),
            "Decode first shard frame header and reject truncation");

    FeedbackPayload feedback{1, 0x1122334455667788, 2, 3, 4, 5, 6, 7, 8, {{9, 10, 11}}};
    const auto feedbackSize = writeFeedback(feedback, buffer);
    require(feedbackSize == 47 && matchesHex(buffer.first(feedbackSize),
            "00000001112233445566778800000002000000030000000400000005000000060000000700000008010009000a000b"),
            "Feedback offsets including 4-us and 16-byte units");
    const auto report = readFeedback(buffer.first(feedbackSize));
    require(report && report->ackSeq == 1 && report->recvBitmap == feedback.recvBitmap && report->echoSendTsUs == 2
            && report->holdTimeUs == 3 && report->deliveredBytes == 4 && report->deliveredSpanUs == 5
            && report->totalLost == 6 && report->totalRepaired == 7 && report->lastCompletedFrame == 8
            && report->groups.size() == 1 && report->groups[0].lastSeqDelta == 9
            && report->groups[0].recvGap4Us == 10 && report->groups[0].groupWireBytesDiv16 == 11
            && !readFeedback(buffer.first(46)) && !readFeedback(buffer.first(48)), "Validate feedback count and units");
    feedback.groups.resize(256);
    require(!writeFeedback(feedback, buffer), "Reject overflowing feedback count");

    NackPayload nack{0x11223344, {2, 0xabcd}};
    const auto nackSize = writeNack(nack, buffer);
    require(nackSize == 9 && matchesHex(buffer.first(nackSize), "11223344020002abcd"), "Encode missing shards");
    const auto missing = readNack(buffer.first(nackSize));
    require(missing && missing->frameId == nack.frameId && missing->missingShards == nack.missingShards
            && !readNack(buffer.first(8)) && !readNack(buffer.first(10)), "Validate NACK count");
    nack.missingShards.resize(256);
    require(!writeNack(nack, buffer), "Reject overflowing NACK count");

    const auto lossSize = writeLossRecover({0x12345678, 0x89abcdef}, buffer);
    const auto loss = readLossRecover(buffer.first(lossSize));
    require(lossSize == 8 && matchesHex(buffer.first(lossSize), "1234567889abcdef")
            && loss && loss->lastCompletedFrame == 0x12345678 && loss->lostFrameId == 0x89abcdef
            && !readLossRecover(buffer.first(7)) && !readLossRecover(buffer.first(9)), "Loss recovery layout and size");

    const PmtuPayload pmtu{0x89abcdef, 1200};
    const auto probeSize = writePmtu(PacketType::PmtuProbe, pmtu, buffer);
    const auto probe = readPmtu(PacketType::PmtuProbe, buffer.first(probeSize));
    require(probeSize == 1136 && matchesHex(buffer.first(6), "89abcdef04b0")
            && probe && probe->probeId == pmtu.probeId && probe->probedMtu == pmtu.probedMtu
            && !readPmtu(PacketType::PmtuProbe, buffer.first(1135)), "Pad IPv4 probe to 1200 B");
    buffer[probeSize - 1] = std::byte{1};
    require(!readPmtu(PacketType::PmtuProbe, buffer.first(probeSize)), "Reject nonzero probe padding");
    const auto ackSize = writePmtu(PacketType::PmtuAck, pmtu, buffer);
    const auto ack = readPmtu(PacketType::PmtuAck, buffer.first(ackSize));
    require(ackSize == 6 && ack && ack->probeId == pmtu.probeId && ack->probedMtu == pmtu.probedMtu
            && !readPmtu(PacketType::PmtuAck, buffer.first(7))
            && !writePmtu(PacketType::PmtuProbe, {8, 64}, buffer), "PMTU ACK length and minimum probe MTU");
}

void checkProtection(const InputMasterKey& masterKey)
{
    const auto keys = deriveSessionKeys(std::as_bytes(std::span(masterKey)));
    const std::array channels{keys.videoH2C, keys.videoC2H, keys.inputC2H, keys.inputH2C};
    for (std::size_t i = 0; i < channels.size(); ++i) {
        for (std::size_t j = i + 1; j < channels.size(); ++j) {
            require(channels[i].key != channels[j].key && channels[i].salt != channels[j].salt,
                    "HKDF channel keys and nonce salts are distinct");
        }
    }
    require(matchesHex(keys.videoH2C.key, "e0e4074f9019c0afe3103e1ff6f43a0d")
            && matchesHex(keys.videoH2C.salt, "1b0cd01591ae050aff200c6a"), "HKDF-SHA256 known answer");

    constexpr std::uint64_t start = 0xffff'fffe;
    PacketProtection sender(keys.videoH2C, keys.videoC2H, start);
    PacketProtection receiver(keys.videoC2H, keys.videoH2C);
    constexpr std::string_view message = "EjyStream v2";
    const auto payload = std::as_bytes(std::span(message));
    using Datagram = std::array<std::byte, packetOverheadBytes + message.size()>;
    const auto seal = [&](std::uint8_t flags) {
        Datagram packet;
        require(sender.seal({.flags = flags}, payload, packet) == packet.size(), "Seal fixed-size datagram");
        return packet;
    };
    std::array<std::byte, message.size()> plain;
    const auto accept = [&](const Datagram& packet, std::uint64_t seq) {
        const auto valid = receiver.open(packet, plain);
        require(valid && valid->fullSeq == seq && std::ranges::equal(valid->payload, payload),
                "Authenticate, unwrap and deliver exact payload");
    };
    const auto encrypted = seal(encryptedFlag);
    const auto clear = seal(0);
    const auto wrapped = seal(encryptedFlag);
    const auto next = seal(0);
    require(matchesHex(encrypted, "81000000fffffffe00000000000000000000000080f63806b0f373770628743161a47619440d9d8ec539ef7526af2581")
            && matchesHex(clear, "80000000ffffffff000000000000000000000000456a7953747265616d20763278f02b36ad356ffb288d81dc45a22ea0")
            && matchesHex(wrapped, "8100000000000000000000000000000000000000c494099b5371bfc99c5d296f627b63b2d3f0b84bf1c5da3d1e0dfa14"),
            "GCM and GMAC known answers use the 64-bit counter across wrap");
    require(!std::ranges::equal(std::span(encrypted).subspan(packetHeaderBytes, payload.size()), payload)
            && std::ranges::equal(std::span(clear).subspan(packetHeaderBytes, payload.size()), payload),
            "GCM encrypts while GMAC preserves same-length cleartext");
    for (const auto& packet : {encrypted, clear}) {
        for (auto offset : {std::size_t{11}, packetHeaderBytes, packet.size() - 1}) {
            auto corrupt = packet;
            corrupt[offset] ^= std::byte{1};
            require(!receiver.open(corrupt, plain), "Reject one-bit header, body and tag mutations");
        }
    }
    accept(encrypted, start);
    accept(wrapped, start + 2);
    accept(clear, start + 1);
    auto forged = next;
    forged[4] ^= std::byte{0x40};
    require(!receiver.open(forged, plain), "Reject forged far-ahead sequence");
    accept(next, start + 3);
    require(!receiver.open(clear, plain) && !receiver.open(next, plain), "Reject duplicates on either side of wrap");

    const auto tooOld = seal(encryptedFlag);
    const auto lastInWindow = seal(encryptedFlag);
    for (int i = 0; i < 1022; ++i) seal(encryptedFlag);
    accept(seal(0), start + 4 + 1024);
    require(!receiver.open(tooOld, plain), "Reject unseen packet 1024 positions behind");
    accept(lastInWindow, start + 5);
    require(!receiver.open(lastInWindow, plain), "Record accepted packet at the replay window edge");
}

void checkEventDrivenInput(const InputMasterKey& keys)
{
    using Clock = std::chrono::steady_clock;
    constexpr int moves = 1000;
    constexpr int keyInterval = 50;
    std::mutex statsMutex;
    std::array<Clock::time_point, moves> submitted;
    std::vector<std::int64_t> latencyUs;
    latencyUs.reserve(moves);
    int sent = 0, received = 0, keyEdges = 0;
    bool ordered = true, sendOk = true, settled = false;
    InputLink controller, host;
    const auto from = controller.open("127.0.0.1", "127.0.0.1", keys, false);
    const auto to = host.open("127.0.0.1", "127.0.0.1", keys, true);
    require(from && to, "Bind event-driven input sockets on loopback");
    controller.setPeerPort(to);
    host.setPeerPort(from);
    require(!controller.isFlushTimerActive() && !host.isFlushTimerActive(), "New links have stopped timers");

    QEventLoop loop;
    host.setReceiveHandler([&](InputEvent event) {
        const auto arrival = Clock::now();
        std::lock_guard lock(statsMutex);
        if (event.kind == InputKind::relativeMove) {
            ordered &= received < sent && event.x == received && event.y == -received && event.modeGeneration == 17;
            if (received < sent) {
                latencyUs.push_back(std::chrono::duration_cast<std::chrono::microseconds>(
                    arrival - submitted[received]).count());
            }
            ++received;
        } else {
            ordered &= event.x == keyEdges / 2 && event.kind == (keyEdges % 2 ? InputKind::keyUp : InputKind::keyDown);
            ++keyEdges;
        }
    });
    controller.setReceiveHandler([](InputEvent) {});
    const auto start = Clock::now();
    QTimer producer;
    producer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&producer, &QTimer::timeout, &loop, [&] {
        const auto now = Clock::now();
        std::lock_guard lock(statsMutex);
        while (sent < moves && now >= start + std::chrono::milliseconds(sent)) {
            submitted[sent] = Clock::now();
            sendOk &= controller.send({InputKind::relativeMove, sent, -sent, 17});
            if (sent % keyInterval == 0) {
                sendOk &= controller.send({InputKind::keyDown, sent / keyInterval});
                sendOk &= controller.send({InputKind::keyUp, sent / keyInterval});
            }
            ++sent;
        }
        if (sent == moves && received == moves && keyEdges == moves / keyInterval * 2
            && !controller.isFlushTimerActive() && !host.isFlushTimerActive()) {
            settled = true;
            loop.quit();
        }
    });
    QTimer::singleShot(5s, &loop, &QEventLoop::quit);
    producer.start(1);
    loop.exec();
    host.close();
    controller.close();
    require(sendOk && ordered && received == moves && keyEdges == moves / keyInterval * 2,
            "Receive every 1000 Hz move and keyboard edge in lane order without service");
    require(settled, "Stop both input timers after input and ACKs drain");
    std::ranges::sort(latencyUs);
    const auto p95 = latencyUs[(moves * 95 / 100) - 1];
    std::cout << "EjyStream v2 input loopback: " << received << " moves, " << keyEdges
              << " key edges, p95 " << p95 << " us, max " << latencyUs.back() << " us, timers stopped.\n";
    require(p95 < 2000, "1000 Hz loopback mouse latency stays below 2 ms at p95");
}
}

void checkV2WireCrypto()
{
    InputMasterKey keys;
    for (unsigned i = 0; i < keys.size(); ++i) keys[i] = static_cast<std::uint8_t>(i + 1);
    checkPacketHeader();
    checkVideoPayloads();
    checkProtection(keys);
    checkEventDrivenInput(keys);
    std::cout << "EjyStream v2 wire format, HKDF, GCM/GMAC and replay checks passed.\n";
}
}
