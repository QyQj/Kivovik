module kivovik.audio;

import :loopback_timeline;
import std;

namespace kivovik::audio {
extern "C" void checkLoopbackTimeline() noexcept(false)
{
    using namespace std::chrono_literals;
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
