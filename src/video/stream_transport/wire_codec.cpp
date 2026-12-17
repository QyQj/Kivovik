module kivovik.stream_transport;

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

template<class... Fields>
void writeFields(std::span<std::byte> out, Fields... fields)
{
    const auto write = [&]<class T>(T value) {
        for (std::size_t i = sizeof(T); i > 0; --i) {
            out.front() = static_cast<std::byte>((value >> ((i - 1) * 8)) & 0xff);
            out = out.subspan(1);
        }
    };
    (write(fields), ...);
}

template<class... Fields>
void readFields(std::span<const std::byte> in, Fields&... fields)
{
    const auto read = [&]<class T>(T& value) {
        value = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            value = static_cast<T>((value << 8) | std::to_integer<unsigned>(in.front()));
            in = in.subspan(1);
        }
    };
    (read(fields), ...);
}

std::size_t pmtuPayloadBytes(PacketType type, std::uint16_t mtu)
{
    constexpr auto minimumMtu = ipv4UdpOverhead + packetOverheadBytes + pmtuFieldsBytes;
    if (mtu < minimumMtu) return 0;
    if (type == PacketType::PmtuAck) return pmtuFieldsBytes;
    if (type == PacketType::PmtuProbe) return mtu - ipv4UdpOverhead - packetOverheadBytes;
    return 0;
}
}

bool writePacketHeader(PacketHeader header, std::span<std::byte> out)
{
    const auto type = std::to_underlying(header.type);
    if (out.size() < packetHeaderBytes || type > std::to_underlying(PacketType::PmtuAck)
        || header.flags > (encryptedFlag | keyframeFlag) || header.fecK < 1
        || header.fecK > 16 || header.fecM > 15)
        return false;
    const auto versionTypeFlags = std::uint8_t((protocolVersion << 6) | (type << 2) | header.flags);
    const auto fecKm = std::uint8_t((header.fecM << 4) | (header.fecK - 1));
    writeFields(out, versionTypeFlags, fecKm, header.shardStride, header.packetSeq, header.frameId,
                header.shardIndex, header.dataShards, header.sendTsUs);
    return true;
}

std::optional<PacketHeader> readPacketHeader(std::span<const std::byte> in)
{
    if (in.size() < packetHeaderBytes) return std::nullopt;
    PacketHeader header;
    std::uint8_t versionTypeFlags, fecKm;
    readFields(in, versionTypeFlags, fecKm, header.shardStride, header.packetSeq, header.frameId,
               header.shardIndex, header.dataShards, header.sendTsUs);
    const auto type = (versionTypeFlags >> 2) & 0xf;
    if ((versionTypeFlags >> 6) != protocolVersion || type > std::to_underlying(PacketType::PmtuAck))
        return std::nullopt;
    header.type = static_cast<PacketType>(type);
    header.flags = versionTypeFlags & 3;
    header.fecK = (fecKm & 0xf) + 1;
    header.fecM = fecKm >> 4;
    return header;
}

static_assert(frameHeaderBytes == 24);

bool writeFrameHeader(const FrameHeader& header, std::span<std::byte> out)
{
    if (out.size() < frameHeaderBytes) return false;
    const auto captureUs = static_cast<std::uint16_t>(std::min<std::uint64_t>(
        header.captureToEnqueueUsSat, std::numeric_limits<std::uint16_t>::max()));
    writeFields(out, header.sourceWidth, header.sourceHeight, header.encodedWidth, header.encodedHeight,
                header.fps, header.codecFlags, header.payloadBytes, header.encodeTimeUs, header.prepTimeUs, captureUs);
    return true;
}

std::optional<FrameHeader> readFrameHeader(std::span<const std::byte> in)
{
    if (in.size() < frameHeaderBytes) return std::nullopt;
    FrameHeader header;
    std::uint16_t captureUs;
    readFields(in, header.sourceWidth, header.sourceHeight, header.encodedWidth, header.encodedHeight,
               header.fps, header.codecFlags, header.payloadBytes, header.encodeTimeUs, header.prepTimeUs, captureUs);
    header.captureToEnqueueUsSat = captureUs;
    return header;
}

std::size_t writeFeedback(const FeedbackPayload& feedback, std::span<std::byte> out)
{
    if (feedback.groups.size() > maxCount) return 0;
    const auto size = feedbackFixedBytes + feedback.groups.size() * feedbackGroupBytes;
    if (out.size() < size) return 0;
    writeFields(out, feedback.ackSeq, feedback.recvBitmap, feedback.echoSendTsUs, feedback.holdTimeUs,
                feedback.deliveredBytes, feedback.deliveredSpanUs, feedback.totalLost, feedback.totalRepaired,
                feedback.lastCompletedFrame, static_cast<std::uint8_t>(feedback.groups.size()));
    out = out.subspan(feedbackFixedBytes);
    for (const auto& group : feedback.groups) {
        writeFields(out, group.lastSeqDelta, group.recvGap4Us, group.groupWireBytesDiv16);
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
    readFields(in, feedback.ackSeq, feedback.recvBitmap, feedback.echoSendTsUs, feedback.holdTimeUs,
               feedback.deliveredBytes, feedback.deliveredSpanUs, feedback.totalLost, feedback.totalRepaired,
               feedback.lastCompletedFrame);
    in = in.subspan(feedbackFixedBytes);
    feedback.groups.resize(count);
    for (auto& group : feedback.groups) {
        readFields(in, group.lastSeqDelta, group.recvGap4Us, group.groupWireBytesDiv16);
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
    writeFields(out, nack.frameId, static_cast<std::uint8_t>(count));
    out = out.subspan(nackFixedBytes);
    for (const auto shard : nack.missingShards) {
        writeFields(out, shard);
        out = out.subspan(sizeof(shard));
    }
    return size;
}

std::optional<NackPayload> readNack(std::span<const std::byte> in)
{
    if (in.size() < nackFixedBytes) return std::nullopt;
    NackPayload nack;
    std::uint8_t count;
    readFields(in, nack.frameId, count);
    in = in.subspan(nackFixedBytes);
    if (count == 0 || in.size() != count * sizeof(std::uint16_t)) return std::nullopt;
    nack.missingShards.resize(count);
    for (auto& shard : nack.missingShards) {
        readFields(in, shard);
        in = in.subspan(sizeof(shard));
    }
    return nack;
}

std::size_t writeLossRecover(LossRecoverPayload loss, std::span<std::byte> out)
{
    if (out.size() < lossRecoverBytes) return 0;
    writeFields(out, loss.lastCompletedFrame, loss.lostFrameId);
    return lossRecoverBytes;
}

std::optional<LossRecoverPayload> readLossRecover(std::span<const std::byte> in)
{
    if (in.size() != lossRecoverBytes) return std::nullopt;
    LossRecoverPayload loss;
    readFields(in, loss.lastCompletedFrame, loss.lostFrameId);
    return loss;
}

std::size_t writePmtu(PacketType type, PmtuPayload pmtu, std::span<std::byte> out)
{
    const auto size = pmtuPayloadBytes(type, pmtu.probedMtu);
    if (size == 0 || out.size() < size) return 0;
    writeFields(out, pmtu.probeId, pmtu.probedMtu);
    std::ranges::fill(out.first(size).subspan(pmtuFieldsBytes), std::byte{0});
    return size;
}

std::optional<PmtuPayload> readPmtu(PacketType type, std::span<const std::byte> in)
{
    if (in.size() < pmtuFieldsBytes) return std::nullopt;
    PmtuPayload pmtu;
    readFields(in, pmtu.probeId, pmtu.probedMtu);
    if (in.size() != pmtuPayloadBytes(type, pmtu.probedMtu)
        || !std::ranges::all_of(in.subspan(pmtuFieldsBytes), [](auto value) { return value == std::byte{0}; }))
        return std::nullopt;
    return pmtu;
}
}
