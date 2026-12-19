module kivovik.stream_transport;

import kivovik.transport;
import std;

namespace kivovik::stream {
namespace {
constexpr std::size_t feedbackFixedBytes = 41;
constexpr std::size_t feedbackGroupBytes = 6;
constexpr std::size_t nackFixedBytes = 5;
constexpr std::size_t lossRecoverBytes = 8;
constexpr std::size_t pmtuFieldsBytes = 6;
constexpr std::size_t ipv4UdpOverhead = 28;
constexpr auto maxCount = std::numeric_limits<std::uint8_t>::max();

std::size_t pmtuPayloadBytes(PacketType type, std::uint16_t mtu)
{
    constexpr auto minimumMtu = ipv4UdpOverhead + packetOverheadBytes + pmtuFieldsBytes;
    if (mtu < minimumMtu) return 0;
    if (type == PacketType::PmtuAck) return pmtuFieldsBytes;
    if (type == PacketType::PmtuProbe) return mtu - ipv4UdpOverhead - packetOverheadBytes;
    return 0;
}
}

static_assert(frameHeaderBytes == 24);

bool writeFrameHeader(const FrameHeader& header, std::span<std::byte> out)
{
    if (out.size() < frameHeaderBytes) return false;
    const auto captureUs = static_cast<std::uint16_t>(std::min<std::uint64_t>(
        header.captureToEnqueueUsSat, std::numeric_limits<std::uint16_t>::max()));
    wire::writeFields(out, header.sourceWidth, header.sourceHeight, header.encodedWidth, header.encodedHeight,
                header.fps, header.codecFlags, header.payloadBytes, header.encodeTimeUs, header.prepTimeUs, captureUs);
    return true;
}

std::optional<FrameHeader> readFrameHeader(std::span<const std::byte> in)
{
    if (in.size() < frameHeaderBytes) return std::nullopt;
    FrameHeader header;
    std::uint16_t captureUs;
    wire::readFields(in, header.sourceWidth, header.sourceHeight, header.encodedWidth, header.encodedHeight,
               header.fps, header.codecFlags, header.payloadBytes, header.encodeTimeUs, header.prepTimeUs, captureUs);
    header.captureToEnqueueUsSat = captureUs;
    return header;
}

std::size_t writeFeedback(const FeedbackPayload& feedback, std::span<std::byte> out)
{
    if (feedback.groups.size() > maxCount) return 0;
    const auto size = feedbackFixedBytes + feedback.groups.size() * feedbackGroupBytes;
    if (out.size() < size) return 0;
    wire::writeFields(out, feedback.ackSeq, feedback.recvBitmap, feedback.echoSendTsUs, feedback.holdTimeUs,
                feedback.deliveredBytes, feedback.deliveredSpanUs, feedback.totalLost, feedback.totalRepaired,
                feedback.lastCompletedFrame, static_cast<std::uint8_t>(feedback.groups.size()));
    out = out.subspan(feedbackFixedBytes);
    for (const auto& group : feedback.groups) {
        wire::writeFields(out, group.lastSeqDelta, group.recvGap4Us, group.groupWireBytesDiv16);
        out = out.subspan(feedbackGroupBytes);
    }
    return size;
}

std::optional<FeedbackPayload> readFeedback(std::span<const std::byte> in)
{
    if (in.size() < feedbackFixedBytes) return std::nullopt;
    const auto count = std::to_integer<std::uint8_t>(in[feedbackFixedBytes - 1]);
    if (in.size() != feedbackFixedBytes + count * feedbackGroupBytes) return std::nullopt;
    FeedbackPayload feedback;
    wire::readFields(in, feedback.ackSeq, feedback.recvBitmap, feedback.echoSendTsUs, feedback.holdTimeUs,
               feedback.deliveredBytes, feedback.deliveredSpanUs, feedback.totalLost, feedback.totalRepaired,
               feedback.lastCompletedFrame);
    in = in.subspan(feedbackFixedBytes);
    feedback.groups.resize(count);
    for (auto& group : feedback.groups) {
        wire::readFields(in, group.lastSeqDelta, group.recvGap4Us, group.groupWireBytesDiv16);
        in = in.subspan(feedbackGroupBytes);
    }
    return feedback;
}

std::size_t writeNack(const NackPayload& nack, std::span<std::byte> out)
{
    const auto count = nack.missingShards.size();
    if (count == 0 || count > maxCount) return 0;
    const auto size = nackFixedBytes + count * sizeof(std::uint16_t);
    if (out.size() < size) return 0;
    wire::writeFields(out, nack.frameId, static_cast<std::uint8_t>(count));
    out = out.subspan(nackFixedBytes);
    for (const auto shard : nack.missingShards) {
        wire::writeFields(out, shard);
        out = out.subspan(sizeof(shard));
    }
    return size;
}

std::optional<NackPayload> readNack(std::span<const std::byte> in)
{
    if (in.size() < nackFixedBytes) return std::nullopt;
    NackPayload nack;
    std::uint8_t count;
    wire::readFields(in, nack.frameId, count);
    in = in.subspan(nackFixedBytes);
    if (count == 0 || in.size() != count * sizeof(std::uint16_t)) return std::nullopt;
    nack.missingShards.resize(count);
    for (auto& shard : nack.missingShards) {
        wire::readFields(in, shard);
        in = in.subspan(sizeof(shard));
    }
    return nack;
}

std::size_t writeLossRecover(LossRecoverPayload loss, std::span<std::byte> out)
{
    if (out.size() < lossRecoverBytes) return 0;
    wire::writeFields(out, loss.lastCompletedFrame, loss.lostFrameId);
    return lossRecoverBytes;
}

std::optional<LossRecoverPayload> readLossRecover(std::span<const std::byte> in)
{
    if (in.size() != lossRecoverBytes) return std::nullopt;
    LossRecoverPayload loss;
    wire::readFields(in, loss.lastCompletedFrame, loss.lostFrameId);
    return loss;
}

std::size_t writePmtu(PacketType type, PmtuPayload pmtu, std::span<std::byte> out)
{
    const auto size = pmtuPayloadBytes(type, pmtu.probedMtu);
    if (size == 0 || out.size() < size) return 0;
    wire::writeFields(out, pmtu.probeId, pmtu.probedMtu);
    std::ranges::fill(out.first(size).subspan(pmtuFieldsBytes), std::byte{0});
    return size;
}

std::optional<PmtuPayload> readPmtu(PacketType type, std::span<const std::byte> in)
{
    if (in.size() < pmtuFieldsBytes) return std::nullopt;
    PmtuPayload pmtu;
    wire::readFields(in, pmtu.probeId, pmtu.probedMtu);
    if (in.size() != pmtuPayloadBytes(type, pmtu.probedMtu)
        || !std::ranges::all_of(in.subspan(pmtuFieldsBytes), [](auto value) { return value == std::byte{0}; }))
        return std::nullopt;
    return pmtu;
}
}
