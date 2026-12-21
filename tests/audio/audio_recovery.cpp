module kivovik.audio_transport;

import :packetizer;
import :recovery_group;
import :playout;
import kivovik.audio;
import kivovik.transport;
import std;

namespace kivovik::audio {
namespace {
using namespace kivovik::stream;

void expect(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

// The same 20 ms groups feed the RS byte comparison and the real playout cursor.
void checkGroup(Quality quality, unsigned parity, unsigned losses, bool late = false, bool loseParity = false)
{
    const auto format = profile(quality);
    Packetizer sender(quality);
    Playout receiver(quality, true);
    RecoveryGroup first;
    RsFecCodec rs;
    std::array<Packet, 4> originals;
    std::array<PacketHeader, 2> delayedHeaders;
    std::array<Packet, 2> delayed;
    unsigned sent = 0;
    for (unsigned f = 0; f < 12; ++f) {
        Frame frame{f * samplesPerChannel};
        for (unsigned i = 0; i < frame.samples.size(); ++i)
            frame.samples[i] = float(.1 * std::sin((f * frame.samples.size() + i) * .072));
        const bool ok = sender.push(frame, parity, [&](PacketHeader h, std::span<const std::byte> data) {
            const bool check = h.type == PacketType::Fec;
            const auto i = h.shardIndex;
            expect(h.fecK == format.data && h.fecM == parity && data.size() == format.bytes
                && h.frameId == (f / 4) * 960, "Fixed 20 ms group header and negotiated packet length");
            expect(check ? f % 4 == 3 : f % 4 == (i + 1) * format.samples / 240 - 1,
                   "Send original immediately and parity after the last original");
            ++sent;
            if (h.frameId == 0) {
                if (!check) {
                    originals[i].size = format.bytes;
                    std::ranges::copy(data, originals[i].bytes.begin());
                    if (i < losses) return;
                } else if (loseParity) {
                    return;
                } else if (late) {
                    const unsigned n = i - format.data;
                    delayedHeaders[n] = h;
                    delayed[n].size = format.bytes;
                    std::ranges::copy(data, delayed[n].bytes.begin());
                    return;
                }
                expect(first.add(0, {h, 0, data}), "Queue RS input");
            }
            expect(receiver.insert({h, 0, data}), "Accept valid data and parity");
            expect(!receiver.insert({h, 0, data}), "Do not count the same shard twice");
        });
        expect(ok, "Packetize a continuous 5 ms source");
    }
    expect(sent == 3 * (format.data + parity), "Emit negotiated K+M for every group");
    if (!late && !loseParity && losses <= parity) {
        for (unsigned i = 0; i < losses; ++i) {
            const auto packet = first.read(i, format, rs);
            expect(packet && std::ranges::equal(packet->payload(), originals[i].payload()), "Restore original Opus bytes");
        }
    }

    Frame out;
    for (unsigned i = 0; i < 8; ++i) {
        const auto result = receiver.take(out);
        expect(result != Playout::Result::waiting && out.firstSample == i * 240, "Never stretch the device clock");
        if (!i && late) {
            for (unsigned j = 0; j < parity; ++j)
                receiver.insert({delayedHeaders[j], 0, delayed[j].payload()});
        }
    }
    const auto report = receiver.report();
    const auto recovered = loseParity || losses > parity ? 0u : losses - unsigned(late);
    expect(report.settled == 2 * format.data && report.missing == losses && report.recovered == recovered
           && report.plcMs == (losses - recovered) * format.samples / 48,
           "Missing originals, on-time recovery and PLC are independent counters");
    expect(report.dataBytes == (3 * format.data - losses) * (format.bytes + 64)
           && report.parityBytes == (3 - unsigned(loseParity)) * parity * (format.bytes + 64),
           "Only received datagrams count toward delivery");
    if (late) expect(report.lateParity == parity, "Report parity arriving after a missing sample deadline");
}

void checkLiveEdge()
{
    // The device wakes just before a pair of packets arrives. An on-time
    // second packet resets the consecutive PLC counter in every cycle.
    Playout receiver(Quality::standard, true);
    Packetizer sender(Quality::standard);
    unsigned input = 0, output = 0;
    const auto push = [&] {
        expect(sender.push(Frame{input++ * 240}, 0, [&](auto h, auto payload) {
            receiver.insert({h, 0, payload});
        }), "Supply a pair of live packets");
    };
    const auto pull = [&] {
        Frame f;
        if (receiver.take(f) != Playout::Result::waiting)
            expect(f.firstSample == output++ * 240, "Never replay a late frame");
    };
    for (unsigned i = 0; i < 8; ++i) push();
    for (unsigned i = 0; i < 8; ++i) pull();
    for (unsigned i = 0; i < 100; ++i) {
        pull();
        push();
        push();
        pull();
    }
    const auto r = receiver.report();
    std::cout << std::format("Audio live edge: {} late, {} ms PLC, {} prefill blocks.\n", r.late, r.plcMs, r.underruns);
    expect(r.late == 2 && r.plcMs == 10 && r.underruns == 2 && output == input - 2,
           "Recover from alternating late/on-time packets within one device period");
}

void checkStartupOutage()
{
    Playout receiver(Quality::standard, true);
    Packetizer sender(Quality::standard);
    for (unsigned i = 0; i < 48; ++i) {
        expect(sender.push(Frame{i * 240}, 0, [&](auto h, auto payload) {
            if (i >= 40) expect(receiver.insert({h, 0, payload}), "Accept the first live group after an outage");
        }), "Encode initial audio groups");
    }
    Frame f;
    expect(receiver.take(f) == Playout::Result::decoded && f.firstSample == 40 * 240
        && !receiver.report().plcMs, "Skip expired groups beyond the initial jitter buffer");
}

void checkLossAfterRebuffer()
{
    Playout receiver(Quality::standard, true);
    Packetizer sender(Quality::standard);
    Frame f;
    for (unsigned i = 0; i < 31; ++i) {
        if (i == 9) {
            for (unsigned n = 0; n < 9; ++n)
                expect(receiver.take(f) == Playout::Result::decoded, "Drain the initial audio");
            for (unsigned n = 0; n < 12; ++n)
                expect(receiver.take(f) == Playout::Result::concealed, "Reach rebuffering mid-group");
        }
        expect(sender.push(Frame{i * 240}, 0, [&](auto h, auto payload) {
            if (i < 9 || i > 24) expect(receiver.insert({h, 0, payload}), "Supply audio across a gap");
        }), "Encode rebuffering groups");
    }
    const auto before = receiver.report().doubleLoss;
    expect(receiver.take(f) == Playout::Result::concealed && f.firstSample == 24 * 240
        && receiver.report().doubleLoss == before, "A fresh group starts with a single loss");
}

void checkCaptureGap(Quality quality)
{
    Packetizer sender(quality);
    Playout receiver(quality, true);
    const auto send = [&](auto header, auto bytes) {
        expect(receiver.insert({header, 0, bytes}), "Keep consistent group positions across a local gap");
    };
    for (unsigned i = 0; i < 12; ++i) {
        if (i >= 3 && i < 7) continue;
        expect(sender.push(Frame{i * samplesPerChannel}, 1, send), "Bridge a short gap across groups");
    }
    Frame out;
    for (unsigned i = 0; i < 12; ++i)
        expect(receiver.take(out) == Playout::Result::decoded && out.firstSample == i * samplesPerChannel,
               "Keep the sample clock without invoking network loss recovery");
    expect(!receiver.report().missing && !receiver.report().plcMs && receiver.report().parityPackets == 3,
           "Finish parity for every group including the gap");
    expect(!sender.push(Frame{11 * samplesPerChannel}, 1, send), "Reject a backwards capture clock");
    expect(!sender.push(Frame{12 * samplesPerChannel + 1}, 1, send), "Reject partial capture blocks");
    expect(!sender.push(Frame{17 * samplesPerChannel}, 1, send), "Restart instead of sending a long silence burst");
}

void checkGroupChangeAndWrap()
{
    constexpr auto base = (std::uint64_t{1} << 32) / 960 * 960;
    Playout receiver(Quality::standard, true, false, base);
    Packetizer sender(Quality::standard);
    for (unsigned i = 0; i < 12; ++i) {
        expect(sender.push(Frame{i * 240}, i ? 1 : 0, [&](PacketHeader h, auto payload) {
            expect(h.fecM == (i >= 4), "Defer parity changes to a fresh group");
            h.frameId += std::uint32_t(base);
            expect(receiver.insert({h, 0, payload}), "Unwrap 32-bit audio timestamps");
        }), "Packetizer accepts continuous input");
    }
    for (unsigned i = 0; i < 12; ++i) {
        Frame f;
        expect(receiver.take(f) == Playout::Result::decoded && f.firstSample == base + i * 240,
               "Advance once across timestamp wrap");
    }
}
}

extern "C" void checkAudioRecovery() noexcept(false)
{
    for (auto q : {Quality::standard, Quality::high}) {
        checkGroup(q, 1, 1);
        checkGroup(q, 2, 2);
        checkGroup(q, 2, 3);
        checkGroup(q, 1, 1, true);
        checkGroup(q, 2, 2, true);
        checkGroup(q, 1, 1, false, true);
    }
    checkGroup(Quality::smooth, 1, 1);
    checkGroup(Quality::smooth, 1, 2);
    checkGroup(Quality::smooth, 1, 1, true);
    for (auto q : {Quality::smooth, Quality::standard, Quality::high}) checkCaptureGap(q);
    checkLiveEdge();
    checkLossAfterRebuffer();
    checkStartupOutage();
    checkGroupChangeAndWrap();
    std::cout << "Audio RS: 2+1, 4+1 and 4+2, late parity, multiple loss, group switch and wrap passed.\n";
}
}
