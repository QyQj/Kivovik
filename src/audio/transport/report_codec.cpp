module kivovik.audio_transport:report_codec;

import :feedback;
import kivovik.transport;
import std;

namespace kivovik::audio {
constexpr auto reportSize = 4 + 14 * 8;
using ReportBytes = std::array<std::byte, reportSize>;

ReportBytes encodeReport(const Report& r)
{
    ReportBytes bytes;
    stream::wire::writeFields(bytes, r.sequence, r.elapsedMs, r.dataBytes, r.parityBytes, r.settled, r.missing,
        r.doubleLoss, r.recovered, r.plcMs, r.late, r.lateParity, r.underruns, r.longestRun, r.parityPackets, r.parityUseful);
    return bytes;
}

std::optional<Report> decodeReport(std::span<const std::byte> bytes, const Report& last)
{
    if (bytes.size() != reportSize) return {};
    Report r;
    stream::wire::readFields(bytes, r.sequence, r.elapsedMs, r.dataBytes, r.parityBytes, r.settled, r.missing,
        r.doubleLoss, r.recovered, r.plcMs, r.late, r.lateParity, r.underruns, r.longestRun, r.parityPackets, r.parityUseful);
    if ((last.elapsedMs && stream::wrappedDifference(r.sequence, last.sequence) <= 0)
        || r.elapsedMs <= last.elapsedMs || r.dataBytes < last.dataBytes || r.parityBytes < last.parityBytes
        || r.settled < last.settled || r.missing < last.missing || r.recovered < last.recovered
        || r.doubleLoss < last.doubleLoss || r.plcMs < last.plcMs || r.late < last.late
        || r.lateParity < last.lateParity || r.underruns < last.underruns || r.longestRun < last.longestRun
        || r.parityPackets < last.parityPackets || r.parityUseful < last.parityUseful
        || r.recovered > r.missing || r.missing > r.settled || r.lateParity > r.parityPackets
        || r.missing - last.missing > r.settled - last.settled || r.parityUseful > r.parityPackets
        || r.elapsedMs - last.elapsedMs < 200 || r.elapsedMs - last.elapsedMs > 10'000
        || r.settled - last.settled > 2'100) return {};
    return r;
}
}
