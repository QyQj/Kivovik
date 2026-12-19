export module kivovik.congestion;

import std;

export namespace kivovik::congestion {
using Time = std::chrono::microseconds;

enum class State { Startup, Drain, Cruise, Probe };
enum class CongestionSignal { None, DelayOveruse, QueueOverload, LossCongestion, FeedbackTimeout };

struct PacketGroup {
    Time arrivalTime{};
    Time sendDelta{};
    Time recvDelta{};
    bool isBurst{};
};

struct RttEcho {
    std::uint32_t nowUs{};
    std::uint32_t sendUs{};
    std::uint32_t holdUs{};
};

struct DeliverySample {
    std::uint64_t bytes{};
    Time ackElapsed{};
    Time sendElapsed{};
};

struct Feedback {
    std::optional<Time> rtt;
    std::optional<RttEcho> rttEcho;
    DeliverySample delivery;
    std::span<const PacketGroup> groups;
    // Packet counts and contiguous loss run over the latest 200 ms.
    std::uint32_t receivedPackets{};
    std::uint32_t lostPackets{};
    std::uint32_t maxLossRun{};
    std::optional<std::uint32_t> latestLostSeq{};
    std::optional<std::uint32_t> highestSentSeq{};
};

struct Traffic {
    double sentBps{};
    double sustainedSentBps{};
    Time pending{};
    bool appLimited{true};
    bool awaitingAck{true};
    bool inBurstDrainWindow{};
    bool drsAtLowestTier{};
    bool videoPaused{};
};

struct Config {
    double userCapBps{100'000'000};
    double initialBps{4'000'000};
    double minEncoderBps{100'000};
    unsigned pathMtu{1200};
    unsigned targetFps{60};
    bool ipv6{};
};

struct RateDecision {
    State state{};
    CongestionSignal signal{};
    double currentBps{};
    double pacingBps{};
    double deliveredBps{};
    double burstCeilingBps{};
    double policerCeilingBps{};
    Time minRtt{};
    Time smoothedRtt{};
    Time queueDelay{};
    bool policerDetected{};
    unsigned fecK{10};
    unsigned fecM{};
    double wireTargetBps{};
    double encoderBps{};
    double burstDebtBytes{};
    double alphaPayback{1.0};
    Time captureInterval{};
    Time probeBackoffRemaining{};
};

struct BurstBudget {
    std::size_t burstCapBytes{};
    double peakBps{};
};

// Each session owns one controller and serializes calls using a monotonic clock.
class EjyCc {
public:
    explicit EjyCc(Config config, Time now = {});
    ~EjyCc();
    EjyCc(const EjyCc&) = delete;
    EjyCc& operator=(const EjyCc&) = delete;

    static Time adjustedRtt(RttEcho echo);
    void onFeedback(Time now, const Feedback& feedback, const Traffic& traffic);
    void tick(Time now, const Traffic& traffic);
    void updateConfig(double userCapBps, unsigned targetFps, Time now);
    void setPathMtu(unsigned pathMtu);
    // Reserve wire capacity before video packet overhead, FEC and burst payback.
    bool reserveWireRate(unsigned bitsPerSecond);
    [[nodiscard]] RateDecision decision() const;

    [[nodiscard]] BurstBudget burstBudget(bool idr, std::size_t frameWireBytes,
                                          double avgFrameWireBytes) const;
    void recordBurst(std::size_t excessWireBytes);
    void onFrameEncoded(const RateDecision& appliedBudget);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
