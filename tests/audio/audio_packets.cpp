module kivovik.audio_transport;

import :playout;
import kivovik.audio;
import kivovik.transport;
import std;

namespace kivovik::audio {
extern "C" void checkAudioRecovery() noexcept(false);
extern "C" void checkAudioAdaptation() noexcept(false);

extern "C" void checkAudioPackets() noexcept(false)
{
    using namespace kivovik::stream;
    checkAudioRecovery();
    checkAudioAdaptation();
    const auto require = [](bool ok, const char* operation) {
        if (!ok) throw std::runtime_error(operation);
    };
    const std::array<std::byte, 64> secret{std::byte{42}};
    const auto keys = deriveSessionKeys(secret);
    require(keys.audioH2C.key != keys.videoH2C.key && keys.audioC2H.key != keys.inputC2H.key
            && keys.audioH2C.key != keys.audioC2H.key, "Separate key labels for both audio directions");
    PacketProtection sender(keys.audioH2C, keys.audioC2H);
    PacketProtection receiver(keys.audioC2H, keys.audioH2C);
    Encoder encoder;
    std::array<Packet, 8> encoded;
    for (unsigned i = 0; i < encoded.size(); ++i) {
        Frame frame{i * 240};
        for (unsigned n = 0; n < 240; ++n)
            frame.samples[2 * n] = frame.samples[2 * n + 1] = float(.1 * std::sin(n * std::numbers::pi / 40));
        encoded[i] = encoder.encode(frame);
    }
    std::array<std::array<std::byte, 116>, 8> packets;
    for (unsigned i = 0; i < packets.size(); ++i) {
        const PacketHeader h{.flags = encryptedFlag, .fecK = 4, .shardStride = 80,
            .frameId = (i / 4) * 960, .shardIndex = std::uint16_t(i % 4), .dataShards = 4};
        require(sender.seal(h, encoded[i].payload(), packets[i]) == packets[i].size(), "Seal audio 4+0");
    }
    Playout queue;
    std::array<std::byte, 80> plain;
    auto corrupt = packets[0];
    corrupt.back() ^= std::byte{1};
    require(!receiver.open(corrupt, plain), "Reject corrupted audio tag");
    auto different = secret;
    different.back() = std::byte{1};
    const auto fresh = deriveSessionKeys(different);
    PacketProtection reopened(fresh.audioC2H, fresh.audioH2C);
    require(!reopened.open(packets[0], plain), "Reject datagrams from an old audio stream");
    for (unsigned i : {1u, 0u, 3u, 5u, 4u, 7u, 6u}) {
        const auto packet = receiver.open(packets[i], plain);
        require(packet && queue.insert(*packet) && !receiver.open(packets[i], plain), "Reorder audio and reject replay");
    }
    using enum Playout::Result;
    Decoder reference;
    for (unsigned i = 0; i < 8; ++i) {
        Frame frame;
        require(queue.take(frame) == (i == 2 ? concealed : decoded) && frame.firstSample == i * 240,
                "Advance one 5 ms interval per playout slot");
        const auto expected = i == 2 ? reference.conceal(480) : reference.decode(encoded[i]);
        require(frame.samples == expected.samples, "Exactly one stateful Opus PLC frame");
        if (i == 2) {
            const auto late = receiver.open(packets[2], plain);
            require(late && !queue.insert(*late), "Late packets cannot replay concealed samples");
        }
    }
    OpenedPacket invalid{{.fecK = 4, .shardStride = 80, .frameId = 1920, .dataShards = 4}, 0, plain};
    require(!queue.insert(invalid), "Audio cannot use plaintext GMAC");
    invalid.header.flags = encryptedFlag;
    invalid.header.fecM = 1;
    require(!queue.insert(invalid), "Reject unnegotiated parity");
    invalid.header.fecM = 0;
    invalid.payload = invalid.payload.first(79);
    require(!queue.insert(invalid), "Validate exact Opus payload length");
    Frame silence;
    for (int i = 0; i < 12; ++i) require(queue.take(silence) == concealed, "Limit PLC to 60 ms");
    require(queue.take(silence) == waiting && silence.samples == Frame{}.samples, "Rebuffer silently after outage");
    for (unsigned i = 0; i < 6; ++i) {
        OpenedPacket resumed{{.flags = encryptedFlag, .fecK = 4, .shardStride = 80,
            .frameId = (10 + i / 4) * 960, .shardIndex = std::uint16_t(i % 4), .dataShards = 4}, 0, encoded[i].payload()};
        if (i == 1) encoded[i].bytes.front() = std::byte{};
        require(queue.insert(resumed), "Queue fresh audio after an extended gap");
        if (i < 5) require(queue.take(silence) == waiting, "Prefill before resuming");
    }
    require(queue.take(silence) == decoded && silence.firstSample == 9600, "Resume at the live sample position");
    require(queue.take(silence) == concealed && queue.take(silence) == decoded,
            "Conceal invalid Opus duration without stopping the audio device");
    std::cout << "Audio 4+0 GCM: reordered 7 packets, one PLC (240 samples), late and replay rejected.\n";
}
}
