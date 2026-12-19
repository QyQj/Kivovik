module kivovik.audio_transport;

import std;
import kivovik.audio;
import kivovik.transport;

namespace kivovik::audio {
void Adaptation::reset() { *this = {}; }

Allocation Adaptation::update(const Report& r, Allocation current, Quality preference,
                              bool congested, bool canIncrease)
{
    if (r.elapsedMs <= previous_.elapsedMs ||
        (previous_.elapsedMs && stream::wrappedDifference(r.sequence, previous_.sequence) <= 0))
        return current;
    if (r.elapsedMs - previous_.elapsedMs > 1000) {
        reset();
        previous_ = start_ = r;
        return current;
    }
    previous_ = r;
    if (r.elapsedMs - start_.elapsedMs < 1000) return current;
    const auto from = std::exchange(start_, r);
    const auto count = r.settled - from.settled;
    const auto lost = r.missing - from.missing;
    const auto plc = r.plcMs - from.plcMs;
    const auto parity = r.parityPackets - from.parityPackets;
    const auto late = r.lateParity - from.lateParity;
    const auto advance = [](unsigned& n, bool yes) { n = yes ? n + 1 : 0; };
    const bool valid = count && r.underruns == from.underruns;
    const bool timely = !parity || late * 2 < parity;
    // One late packet may fall into the next reporting window.
    const bool originalLate = lost && (r.late - from.late) * 2 >= lost;
    const bool eligible = valid && !congested && canIncrease && timely && !originalLate;
    advance(pressureWindows_, congested);
    advance(lossWindows_, eligible && lost * 100 >= count);
    advance(burstWindows_, eligible && r.doubleLoss > from.doubleLoss && plc > 0);
    advance(cleanWindows_, valid && !congested && lost * 200 < count && !plc);
    advance(lateWindows_, !timely && r.parityUseful == from.parityUseful);

    auto next = current;
    if (current.parity && (congested || lateWindows_ >= 2 || cleanWindows_ >= 5)) {
        --next.parity;
    } else if (!current.parity && pressureWindows_ >= 2 && current.quality > Quality::smooth) {
        next.quality = Quality(std::to_underlying(current.quality) - 1);
    } else if (!current.parity && cleanWindows_ >= 5 && canIncrease && current.quality < preference) {
        next.quality = Quality(std::to_underlying(current.quality) + 1);
    } else if (!current.parity && lossWindows_ >= 2) {
        next.parity = 1;
    } else if (current.parity == 1 && profile(current.quality).maxParity == 2 && burstWindows_ >= 2) {
        next.parity = 2;
    }
    if (next != current) {
        reset();
        previous_ = start_ = r;
    }
    return next;
}
}
