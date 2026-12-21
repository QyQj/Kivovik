module kivovik.audio;

import :loopback_timeline;
import :loopback_clock;
import std;

namespace kivovik::audio {
namespace {
void checkLoopbackClock(unsigned rate, int ppm)
{
    using namespace std::chrono_literals;
    using Time = std::chrono::steady_clock::time_point;
    LoopbackClock clock(rate);
    const auto origin = Time{} + 100h;
    const auto count = rate / 100;
    const auto period = 10ms + std::chrono::nanoseconds(10 * ppm);
    auto position = 8'496'713'280ull;
    const auto qpc = [](Time at) { return std::uint64_t(at.time_since_epoch() / 100ns); };
    Time previous{};
    // Replay an hour of 10 ms periods with a drifting endpoint and two QPC steps.
    for (int i = 0; i < 360'000; ++i, position += count) {
        const auto start = origin + i * period;
        const auto lag = i % 59 == 13 ? 3ms : std::chrono::microseconds(20 * (i % 7));
        const auto lead = i < 650 ? 270ms : i < 1550 ? 260ms : 250ms;
        const auto raw = start + period + lead;
        const auto stamp = clock.packet(position, count, start + period + lag, qpc(raw), true);
        if (stamp.raw != Time{qpc(raw) * 100ns} || (i < 2 && stamp.calibrated != Time{}))
            throw std::runtime_error("Retain raw QPC separately while acquiring the clock");
        if (i < 2) continue;
        if (stamp.calibrated <= previous || std::chrono::abs(stamp.calibrated - start) > (i < 300 ? 2500us : 500us))
            throw std::runtime_error("Bound loopback drift and ignore late reads and QPC steps");
        previous = stamp.calibrated;
    }

    auto read = origin + 360'001 * period;
    const auto next = [&](bool continuous, bool valid = true) {
        const auto stamp = clock.packet(position, count, read, valid ? qpc(read) : 0, continuous);
        position += count;
        read += period;
        return stamp.calibrated != Time{};
    };
    if (next(false) || next(true) || next(true) || !next(true) || next(true, false)
        || next(true) || next(true) || !next(true))
        throw std::runtime_error("Require fresh timing after backlog or an invalid timestamp");
    position += count;
    if (next(true) || next(true) || !next(true))
        throw std::runtime_error("Discard old mapping after a sample gap");
    read += 2s;
    if (next(true) || next(true) || !next(true))
        throw std::runtime_error("Re-anchor after a paused device clock");
}
}

extern "C" void checkLoopbackTimeline() noexcept(false)
{
    using namespace std::chrono_literals;
    checkLoopbackClock(44'100, -1000);
    checkLoopbackClock(48'000, 1000);
    checkLoopbackClock(48'000, 57);
    LoopbackTimeline clock(44'100, 882);
    clock.packet(2'000, 441, true);
    if (clock.idleSilence(20ms) || clock.idleSilence(21ms) != 44 || clock.idleSilence(30ms) != 397
        || clock.idleSilence(30ms) != 0)
        throw std::runtime_error("Advance idle time once without accumulating rounding errors");
    const auto overlap = clock.packet(2'662, 441, true);
    if (overlap.silence || overlap.skip != 220)
        throw std::runtime_error("Skip samples already covered by idle silence");
    const auto gap = clock.packet(3'203, 441, true);
    if (gap.silence != 100 || gap.skip)
        throw std::runtime_error("Fill only missing device samples");
    if (clock.idleSilence(120ms) != 4'410 || clock.packet(3'644, 441, true).skip)
        throw std::runtime_error("Resume a paused device clock without dropping new audio");
    LoopbackTimeline drifting(48'000, 960);
    drifting.packet(0, 480, true);
    for (int i = 1; i <= 3000; ++i) drifting.idleSilence(i * 100ms);
    const auto resumed = drifting.packet(480 + 300 * 48'048, 480, true);
    if (resumed.skip || resumed.silence || drifting.packet(960 + 300 * 48'048, 480, true).silence)
        throw std::runtime_error("Re-anchor a drifting device after five minutes of silence");
    clock.packet(0, 441, false);
    if (clock.packet(90'000, 441, true).silence)
        throw std::runtime_error("Discard unreliable device positions");
    try {
        clock.packet(180'000, 441, true);
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error("Stop on a large timestamp jump");
}
}
