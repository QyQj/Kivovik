export module kivovik.stream_transport;

import std;
export import kivovik.congestion;

namespace kivovik::stream { struct TransportSendThread; struct TransportTestAccess; }

export namespace kivovik::stream {
inline constexpr std::uint8_t protocolVersion = 2;
inline constexpr std::size_t packetHeaderBytes = 20;
inline constexpr std::size_t authTagBytes = 16;
inline constexpr std::size_t frameHeaderBytes = 24;
inline constexpr std::size_t packetOverheadBytes = packetHeaderBytes + authTagBytes;
inline constexpr std::size_t maxIpv4UdpBytes = 65'507;
inline constexpr std::uint8_t encryptedFlag = 1;
inline constexpr std::uint8_t keyframeFlag = 2; // Packet may restart frame assembly.
inline constexpr std::uint8_t idrCodecFlag = 1;
inline constexpr std::uint8_t ltrRecoveryCodecFlag = 2;

enum class PacketType : std::uint8_t { Data, Fec, Retx, PmtuProbe, Feedback, Nack, LossRecover, PmtuAck };

struct PacketHeader {
    PacketType type = PacketType::Data;
    std::uint8_t flags = 0;
    std::uint8_t fecK = 1;
    std::uint8_t fecM = 0;
    std::uint16_t shardStride = 0;
    std::uint32_t packetSeq = 0;
    std::uint32_t frameId = 0;
    std::uint16_t shardIndex = 0;
    std::uint16_t dataShards = 0;
    std::uint32_t sendTsUs = 0;
};

constexpr std::int32_t wrappedDifference(std::uint32_t newer, std::uint32_t older)
{
    return std::bit_cast<std::int32_t>(newer - older);
}

constexpr std::uint16_t groupDataShards(std::uint8_t fecK, std::uint16_t dataShards, std::uint16_t groupIndex)
{
    const auto offset = std::uint32_t{groupIndex} * fecK;
    return offset < dataShards ? std::min<std::uint32_t>(fecK, dataShards - offset) : 0;
}

constexpr std::optional<std::uint16_t> fecShardIndex(std::uint16_t groupIndex, std::uint8_t parityOrdinal)
{
    if (groupIndex > 0x0fff || parityOrdinal > 0x0f) return std::nullopt;
    return (groupIndex << 4) | parityOrdinal;
}

constexpr std::uint16_t fecGroupIndex(std::uint16_t shardIndex) { return shardIndex >> 4; }
constexpr std::uint8_t fecParityOrdinal(std::uint16_t shardIndex) { return shardIndex & 0x0f; }

struct FrameHeader {
    std::uint16_t sourceWidth = 0;
    std::uint16_t sourceHeight = 0;
    std::uint16_t encodedWidth = 0;
    std::uint16_t encodedHeight = 0;
    std::uint8_t fps = 0;
    std::uint8_t codecFlags = 0;
    std::uint32_t payloadBytes = 0;
    std::uint32_t encodeTimeUs = 0;
    std::uint32_t prepTimeUs = 0;
    // Accept the full duration when writing and return the saturated wire value when reading.
    std::uint64_t captureToEnqueueUsSat = 0;
};

struct FeedbackGroup {
    std::uint16_t lastSeqDelta = 0;
    std::uint16_t recvGap4Us = 0;
    std::uint16_t groupWireBytesDiv16 = 0;
};

struct FeedbackPayload {
    std::uint32_t ackSeq = 0;
    std::uint64_t recvBitmap = 0;
    std::uint32_t echoSendTsUs = 0;
    std::uint32_t holdTimeUs = 0;
    std::uint32_t deliveredBytes = 0;
    std::uint32_t deliveredSpanUs = 0;
    std::uint32_t totalLost = 0;
    std::uint32_t totalRepaired = 0;
    std::uint32_t lastCompletedFrame = 0;
    std::vector<FeedbackGroup> groups;
};

struct NackPayload {
    std::uint32_t frameId = 0;
    std::vector<std::uint16_t> missingShards;
};

struct LossRecoverPayload {
    std::uint32_t lastCompletedFrame = 0;
    std::uint32_t lostFrameId = 0;
};

struct PmtuPayload {
    std::uint32_t probeId = 0;
    std::uint16_t probedMtu = 0; // IP total length, including IP and UDP headers.
};

bool writePacketHeader(PacketHeader header, std::span<std::byte> out);
std::optional<PacketHeader> readPacketHeader(std::span<const std::byte> in);
bool writeFrameHeader(const FrameHeader& header, std::span<std::byte> out);
std::optional<FrameHeader> readFrameHeader(std::span<const std::byte> in);

std::size_t writeFeedback(const FeedbackPayload& feedback, std::span<std::byte> out);
std::optional<FeedbackPayload> readFeedback(std::span<const std::byte> in);
std::size_t writeNack(const NackPayload& nack, std::span<std::byte> out);
std::optional<NackPayload> readNack(std::span<const std::byte> in);
std::size_t writeLossRecover(LossRecoverPayload loss, std::span<std::byte> out);
std::optional<LossRecoverPayload> readLossRecover(std::span<const std::byte> in);
std::size_t writePmtu(PacketType type, PmtuPayload pmtu, std::span<std::byte> out);
std::optional<PmtuPayload> readPmtu(PacketType type, std::span<const std::byte> in);

struct ChannelKeyMaterial {
    std::array<std::byte, 16> key{};
    std::array<std::byte, 12> salt{};
};

struct SessionKeys {
    ChannelKeyMaterial videoH2C;
    ChannelKeyMaterial videoC2H;
    ChannelKeyMaterial inputC2H;
    ChannelKeyMaterial inputH2C;
};

// The TLS control plane supplies fresh random master key material on every open.
SessionKeys deriveSessionKeys(std::span<const std::byte> masterKey);

struct OpenedPacket {
    PacketHeader header;
    std::uint64_t fullSeq;
    std::span<const std::byte> payload;
};

class PacketProtection {
public:
    PacketProtection(const ChannelKeyMaterial& sendKey, const ChannelKeyMaterial& receiveKey,
                     std::uint64_t firstSendSeq = 0);
    ~PacketProtection();

    // Seal returns the UDP size, or 0 on failure. Open returns a view into the caller's output.
    // Either payload span may alias the packet's payload section exactly for in-place operation.
    std::size_t seal(PacketHeader header, std::span<const std::byte> payload, std::span<std::byte> packet);
    std::optional<OpenedPacket> open(std::span<const std::byte> packet, std::span<std::byte> payload);

private:
    struct Impl;
    const std::unique_ptr<Impl> impl_;
    std::uint64_t nextSendSeq_;
};

enum class FecBackend { Automatic, Scalar, Ssse3, Avx2 };

class RsFecCodec {
public:
    explicit RsFecCodec(FecBackend backend = FecBackend::Automatic);
    static bool supports(FecBackend backend);

    // Data and parity spans must be disjoint, equal in size, and padded by the caller.
    // Unsupported backends and invalid shard counts/sizes return false.
    bool encode(std::span<const std::span<const std::byte>> dataShards,
                std::span<const std::span<std::byte>> parityShards) const;
    // Data shards precede parity shards. At least dataCount shards must be present.
    // Recovers missing data in place. Missing parity is left for the caller to regenerate.
    bool reconstruct(std::size_t dataCount, std::size_t parityCount,
                     std::span<const std::span<std::byte>> shards, std::span<const bool> present) const;

private:
    using MultiplyAdd = void (*)(std::byte*, const std::byte*, std::size_t, std::uint8_t);
    MultiplyAdd multiplyAdd_;
};

inline constexpr std::uint16_t minSafeMtu = 1200;
inline constexpr std::uint16_t maxProbeMtu = 1440;

constexpr std::uint16_t shardStrideForMtu(std::uint16_t mtu, bool ipv6)
{
    const auto overhead = (ipv6 ? 40 : 20) + 8 + packetOverheadBytes;
    return mtu > overhead ? static_cast<std::uint16_t>(mtu - overhead) : 0;
}

enum class PmtuRole { Controller, Host };
enum class PmtuState { Handshaking, Probing, Locked };

class PmtuProber {
public:
    using TimePoint = std::chrono::steady_clock::time_point;

    PmtuProber(PmtuRole role, bool ipv6, PacketProtection& protection);
    // Buffers for outgoing UDP datagrams must have room for maxProbeMtu bytes.
    // Returns the sealed UDP size or zero when there is nothing to send.
    std::size_t poll(TimePoint now, std::chrono::milliseconds rtt, std::span<std::byte> packet);
    // Pass only datagrams routed to this session's PMTU handler. Returns the sealed reply size.
    std::size_t onDatagram(TimePoint now, std::span<const std::byte> packet, std::span<std::byte> reply);
    void onProbeTooBig(TimePoint now); // Report a failed poll() send before polling again.
    void onSendTooBig(TimePoint now);  // Report a failed media send.
    bool takeRecoveryNeeded() { return std::exchange(recoveryNeeded_, false); }

    PmtuState state() const { return state_; }
    bool videoReady() const { return state_ != PmtuState::Handshaking; }
    std::uint16_t currentMtu() const { return currentMtu_; }
    std::uint16_t shardStride() const { return shardStrideForMtu(currentMtu_, ipv6_); }

private:
    void lock(TimePoint now);
    PmtuRole role_;
    bool ipv6_;
    PacketProtection& protection_;
    PmtuState state_ = PmtuState::Handshaking;
    std::uint16_t currentMtu_ = minSafeMtu;
    std::uint16_t candidateMtu_ = minSafeMtu;
    std::uint32_t probeId_ = 0;
    int attempts_ = 0;
    bool awaitingAck_ = false;
    bool recoveryNeeded_ = false;
    std::optional<TimePoint> nextAction_;
};

struct UdpSocketOptions {
    bool connResetDisabled;
    bool dontFragment;
    bool gsoAvailable;
};

UdpSocketOptions configureUdpSocket(std::uintptr_t socket, bool ipv6);

struct UdpPeer {
    std::string address;
    std::uint16_t port = 0;
};

struct UdpTransportConfig {
    std::string localAddress;
    SessionKeys keys;
    std::uint32_t maxFrameBytes = 4 * 1024 * 1024;
};

struct TransportFrame {
    std::uint32_t frameId = 0;
    FrameHeader header;
    std::vector<std::byte> bytes;
    std::chrono::steady_clock::time_point firstPacket{}, completedAt{};
    congestion::BurstBudget burst;
    std::optional<std::uint32_t> firstSendUs;
    bool isIdr() const { return header.codecFlags & idrCodecFlag; }
    bool isLtrRecovery() const { return header.codecFlags & ltrRecoveryCodecFlag; }
    bool isRecovery() const { return isIdr() || isLtrRecovery(); }
};

struct UdpSenderStats {
    std::uint64_t wireBytes = 0;
    std::uint64_t gsoBatches = 0, gsoSegments = 0, gsoShortTailBatches = 0, gsoFallbacks = 0;
    std::uint64_t retxPackets = 0, pmtuFallbacks = 0;
    int lastError = 0;
    bool gsoEnabled = false;
};

struct UdpReceiverStats {
    std::uint64_t packets = 0, wireBytes = 0, authFailures = 0, repaired = 0, lostFrames = 0;
    std::uint64_t missingShards = 0, nacks = 0, lossRequests = 0, feedbacks = 0;
    std::uint64_t settledPackets = 0, lostPackets = 0;
    std::uint32_t partialFrameBytes = 0, expectedFrameBytes = 0;
    std::chrono::microseconds rtt{};
    int lastError = 0;
};

struct SenderFeedback {
    FeedbackPayload wire;
    std::chrono::steady_clock::time_point receivedAt;
    congestion::DeliverySample delivery;
    std::optional<congestion::Time> rtt;
    std::vector<congestion::PacketGroup> groups;
    std::uint32_t receivedPackets{}, lostPackets{}, maxLossRun{};
    std::optional<std::uint32_t> latestLostSeq{};
    std::optional<std::uint32_t> highestSentSeq{};
};

struct UdpSenderCallbacks {
    // Called on the UDP threads. Callbacks must be thread-safe and must not destroy the sender.
    std::function<void(SenderFeedback)> feedback;
    std::function<void(LossRecoverPayload)> lossRecover;
};

class UdpGsoSender {
public:
    UdpGsoSender(const UdpTransportConfig& config, const UdpPeer& peer, UdpSenderCallbacks callbacks = {});
    ~UdpGsoSender();
    std::uint16_t localPort() const;
    bool videoReady() const;
    std::uint16_t mtu() const;
    UdpSenderStats stats() const;
    bool enqueue(TransportFrame frame);
    bool hasSpace() const;
    double pendingMs() const;
    void setPacingRate(double pacingBps);
    std::size_t frameWireBytes(std::size_t payloadBytes) const;
    congestion::Traffic traffic(double currentBps) const;
    std::uint64_t takeBurstExcess();
    void setFec(int fecK, int fecM);
    void setEncrypted(bool encrypted);
    void discardForRecovery();

private:
    friend struct TransportTestAccess;
    std::unique_ptr<TransportSendThread> impl_;
};

class UdpReceiver {
public:
    explicit UdpReceiver(const UdpTransportConfig& config, std::function<void()> frameReady = {});
    ~UdpReceiver();
    bool start(const UdpPeer& peer);
    std::uint16_t localPort() const;
    bool videoReady() const;
    std::uint16_t mtu() const;
    UdpReceiverStats stats() const;
    std::optional<TransportFrame> takeFrame();
    void requestRecovery(std::uint32_t lostFrameId);
    void updateRtt(std::chrono::microseconds rtt);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
