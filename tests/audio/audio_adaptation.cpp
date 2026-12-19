module kivovik.audio_transport;

import :packetizer;
import :playout;
import :report_codec;
import :wire_stats;
import :drift_controller;
import kivovik.audio;
import kivovik.transport;
import std;

namespace kivovik::audio {
namespace {
using namespace std::chrono_literals;
void verifyAudio(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void checkDrift()
{
    for (const int skew : {-200, 200, -1000, 1000}) {
        DriftController clock;
        double depth = 30., peak = 0;
        int correction = 0;
        for (unsigned i = 0; i < 30 * 60 * 200; ++i) {
            const auto jitter = i % 2 ? 2.5 : -2.5;
            correction = clock.update(depth + jitter, 30);
            depth += (skew + correction) * 5e-6;
            peak = std::max(peak, std::abs(depth - 30.));
        }
        verifyAudio(peak < (std::abs(skew) == 200 ? 4. : 5.) && std::abs(depth - 30.) < .2 && std::abs(skew + correction) <= 2,
                    "Bound the queue under a persistent audio clock mismatch");
        std::cout << std::format("Audio clock model 30 min: {} ppm, peak {:.2f} ms, residual {:.3f} ms.\n",
                                 skew, peak, depth - 30.);
    }
}

void checkReports()
{
    WireStats stats;
    const auto start = stream::TransportTime{10s};
    using enum stream::PacketType;
    for (int i = 0; i < 40; ++i) stats.sent(Data, 144, 1, start + 5ms * i);
    for (int i = 0; i < 10; ++i) stats.sent(Fec, 144, 1, start + 20ms * i);
    Report report{.sequence = 0xffff'ffff, .elapsedMs = 200, .dataBytes = 39 * 144, .parityBytes = 10 * 144,
        .settled = 40, .missing = 1, .recovered = 1, .longestRun = 1, .parityPackets = 10, .parityUseful = 1};
    auto bytes = encodeReport(report);
    verifyAudio(stats.acknowledge(bytes, start + 200ms, 180), "Read cumulative audio feedback");
    const auto measured = stats.snapshot(start + 200ms);
    verifyAudio(measured.deliveredBps == 49 * 144 * 40 && measured.feedbackBytes == 180
        && measured.sentParity == 1440 && measured.sentData == 5760, "Count only physical audio delivery");
    verifyAudio(!stats.acknowledge(bytes, start + 201ms, 180), "Ignore duplicate reports");
    report.sequence = 0;
    report.elapsedMs = 201;
    verifyAudio(!stats.acknowledge(encodeReport(report), start + 201ms, 180), "Reject implausible report intervals");
    report.elapsedMs = 400;
    report.dataBytes += 144;
    verifyAudio(stats.acknowledge(encodeReport(report), start + 400ms, 180), "Accept a wrapped report sequence");
    verifyAudio(!stats.acknowledge(bytes, start + 401ms, 180), "Ignore stale feedback");
    ++report.sequence;
    report.elapsedMs = 600;
    ++report.dataBytes;
    verifyAudio(!stats.acknowledge(encodeReport(report), start + 600ms, 180), "Reject excess acknowledged bytes");
    verifyAudio(!decodeReport(std::span(bytes).first(bytes.size() - 1), {}), "Reject truncated reports");
    const auto expired = stats.snapshot(start + 2s);
    verifyAudio(!expired.sentBps && !expired.sustainedBps && !expired.deliveredBps, "Expire audio without video samples");
}

void checkDecisions()
{
    Adaptation policy;
    Allocation allocation;
    Report r;
    const auto window = [&](unsigned losses, unsigned plc, bool busy = false, bool room = true) {
        ++r.sequence;
        r.elapsedMs += 1000;
        r.settled += 200;
        r.missing += losses;
        r.plcMs += plc;
        allocation = policy.update(r, allocation, Quality::standard, busy, room);
    };
    window(2, 10);
    r.elapsedMs += 1200;
    window(2, 10);
    window(2, 10);
    verifyAudio(allocation.parity == 0, "Stale feedback breaks the escalation streak");
    window(2, 10);
    verifyAudio(allocation.parity == 1, "Two full loss windows enable parity");
    for (int i = 0; i < 2; ++i) {
        r.lateParity += 50;
        r.parityPackets += 50;
        window(3, 15);
    }
    verifyAudio(!allocation.parity, "Retire persistently late parity");
    for (int i = 0; i < 3; ++i) {
        ++r.underruns;
        window(4, 20);
    }
    verifyAudio(!allocation.parity, "Device underruns cannot enable repair");
    for (int i = 0; i < 3; ++i) {
        r.late += 2;
        window(2, 10);
    }
    verifyAudio(!allocation.parity, "Pure lateness alone does not enable FEC");
    for (int i = 0; i < 2; ++i) {
        r.late += 99;
        window(100, 500);
    }
    verifyAudio(!allocation.parity, "Do not add parity for delayed batches straddling a report boundary");
    window(2, 10, false, false);
    window(2, 10, false, false);
    verifyAudio(!allocation.parity, "No increase without playout and path margin");
    window(0, 0, true, false);
    window(0, 0, true, false);
    verifyAudio(allocation.quality == Quality::smooth, "Sustained pressure lowers quality");
    for (int i = 0; i < 5; ++i) window(0, 0);
    verifyAudio(allocation.quality == Quality::standard, "Restore the user's preference after five clean windows");
    allocation = {Quality::smooth, 1};
    for (int i = 0; i < 3; ++i) {
        ++r.doubleLoss;
        window(2, 20);
    }
    verifyAudio(allocation.parity == 1, "10 ms profile cannot exceed 2+1");
    window(2, 20, true, false);
    verifyAudio(allocation.parity == 0, "Withdraw redundancy before lowering quality");
}

Report lossTrace(unsigned fixedParity, bool adaptive, unsigned lossPercent = 0)
{
    // Two seconds of isolated losses, four seconds of paired losses, then
    // ten seconds without losses. Playback trails encoding by one group.
    Packetizer encoder(Quality::standard);
    Playout playout(Quality::standard, true);
    Allocation choice{Quality::standard, fixedParity};
    std::array<bool, 3200> missing{};
    if (lossPercent) {
        std::ranges::fill_n(missing.begin(), 32 * lossPercent, true);
        std::ranges::shuffle(missing, std::mt19937{42});
    }
    Adaptation policy;
    for (unsigned group = 0; group <= 800; ++group) {
        const auto losses = group % 10 == 0 ? (group < 100 ? 1 : group < 300 ? 2 : 0) : 0;
        for (unsigned i = 0; i < 4; ++i) {
            Frame frame{group * 960 + i * 240};
            frame.samples[0] = .05f;
            const bool ok = encoder.push(frame, choice.parity, [&](auto h, auto bytes) {
                const bool lost = lossPercent ? group < 800 && h.shardIndex < 4 && missing[group * 4 + h.shardIndex]
                                              : h.shardIndex < losses;
                if (!lost) verifyAudio(playout.insert({h, 0, bytes}), "Deliver simulated audio");
            });
            verifyAudio(ok, "Encode the deterministic loss trace");
        }
        if (!group) continue;
        Frame out;
        for (unsigned i = 0; i < 4; ++i)
            verifyAudio(playout.take(out) != Playout::Result::waiting && out.firstSample == (group - 1) * 960 + i * 240,
                        "Playback timing is independent of parity");
        if (adaptive && group % 10 == 0) {
            auto report = playout.report();
            report.elapsedMs = group * 20;
            report.sequence = group / 10;
            choice = policy.update(report, choice, Quality::standard, false, true);
            if (lossPercent) continue;
            if (group == 100 || group == 550) verifyAudio(choice.parity == 1, "One repair per group");
            if (group == 200) verifyAudio(choice.parity == 2, "Two repairs after paired failures");
            if (group == 800) verifyAudio(!choice.parity, "Stable audio returns to zero parity");
        }
    }
    return playout.report();
}
}

extern "C" void checkAudioAdaptation() noexcept(false)
{
    checkDrift();
    checkReports();
    checkDecisions();
    for (const unsigned percent : {1u, 3u}) {
        const auto r = lossTrace(0, true, percent);
        verifyAudio(r.settled == 3200 && r.missing == 32 * percent
            && r.missing == r.recovered + r.plcMs / 5 && r.recovered > 0 && !r.underruns,
            "Account for each randomly dropped frame at its deadline");
        std::cout << std::format("Audio random {}%: {} missing, {} restored, {} ms PLC.\n",
                                 percent, r.missing, r.recovered, r.plcMs);
    }
    const auto none = lossTrace(0, false);
    const auto fixed = lossTrace(1, false);
    const auto adaptive = lossTrace(0, true);
    verifyAudio(none.missing == 50 && fixed.missing == 50 && adaptive.missing == 50
        && adaptive.plcMs < fixed.plcMs && fixed.plcMs < none.plcMs && adaptive.parityBytes > 0 && !none.parityBytes,
        "Compare PLC and overhead on identical traces");
    std::cout << std::format("Audio 16 s trace: disabled/fixed/adaptive PLC {}/{}/{} ms, parity {}/{}/{} B.\n",
        none.plcMs, fixed.plcMs, adaptive.plcMs, none.parityBytes, fixed.parityBytes, adaptive.parityBytes);
}
}
