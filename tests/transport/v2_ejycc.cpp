import std;
import kivovik.congestion;
import kivovik.tests;

namespace kivovik::tests {
namespace {
using namespace kivovik::congestion;
constexpr double mbps = 1'000'000;

bool near(double a, double b) { return std::abs(a - b) < 0.001; }

Feedback sample(double bps, Time rtt, Time period = 25ms)
{
    // Four losses added to this default window give exactly 10% loss.
    return {.rtt = rtt, .delivery = {static_cast<std::uint64_t>(bps * period.count() / 8'000'000.0),
            period, period}, .receivedPackets = 36};
}

Traffic sending(const EjyCc& cc)
{
    return {.sentBps = cc.decision().pacingBps, .appLimited = false};
}

void lan()
{
    EjyCc cc({.userCapBps = 100 * mbps, .initialBps = 100 * mbps});
    require(cc.decision().currentBps == 12 * mbps, "EjyCC LAN safe startup cap");
    Time now{};
    while (cc.decision().state == State::Startup && now < 250ms) {
        now += 25ms;
        const auto traffic = sending(cc);
        cc.onFeedback(now, sample(traffic.sentBps, 1ms), traffic);
    }
    require(now < 250ms && cc.decision().state == State::Cruise && cc.decision().currentBps == 100 * mbps,
            "EjyCC LAN reaches 100 Mbps in under 250 ms");
    const auto startupTime = now;
    constexpr std::size_t frame = 250 * 1024;
    const auto burst = cc.burstBudget(true, frame, 25 * 1024);
    require(burst.burstCapBytes == 384 * 1024 && burst.peakBps == 250 * mbps, "EjyCC LAN burst budget");
    const Time burstSend{static_cast<Time::rep>(frame * 8'000'000.0 / burst.peakBps)};
    for (int i = 0; i < 26; ++i) {
        now += burstSend + 60ms;
        const PacketGroup group{now, burstSend, burstSend + 60ms, true};
        auto feedback = sample(burst.peakBps, 1ms, burstSend);
        feedback.groups = std::span(&group, 1);
        auto traffic = sending(cc);
        traffic.inBurstDrainWindow = true;
        cc.onFeedback(now, feedback, traffic);
        require(cc.decision().signal == CongestionSignal::None && cc.decision().state == State::Cruise,
                "EjyCC excludes burst groups from delay regression");
    }
    cc.recordBurst(frame);
    require(cc.decision().burstDebtBytes == 0 && cc.decision().alphaPayback == 1, "EjyCC clean LAN has no debt");
    std::cout << "EjyCC LAN: 12 -> 100 Mbps in " << startupTime / 1ms << " ms, burst "
              << burst.burstCapBytes << " B / " << burst.peakBps / mbps << " Mbps, alpha=1\n";
}

void updateConfigPreservesRateAndRampsOnCapRaise()
{
    EjyCc lan({.userCapBps = 50 * mbps, .initialBps = 12 * mbps});
    Time now{};
    while (lan.decision().state == State::Startup && now < 250ms) {
        now += 25ms;
        const auto traffic = sending(lan);
        lan.onFeedback(now, sample(traffic.sentBps, 1ms), traffic);
    }
    const auto before = lan.decision();
    require(before.currentBps == 50 * mbps && before.state == State::Cruise && before.minRtt == 1ms,
        "Establish a 50 Mbps LAN rate before changing FPS");
    lan.updateConfig(50 * mbps, 90, now);
    const auto at90 = lan.decision();
    require(at90.currentBps == before.currentBps && at90.state == before.state && at90.minRtt == before.minRtt
        && at90.smoothedRtt == before.smoothedRtt && at90.captureInterval == 11111us,
        "60 to 90 FPS retains rate, state and RTT estimates");
    lan.updateConfig(50 * mbps, 60, now);
    require(lan.decision().currentBps == 50 * mbps && lan.decision().captureInterval == 16666us,
        "Returning to 60 FPS retains the learned rate and restores the capture interval");

    EjyCc limited({.userCapBps = 2 * mbps});
    limited.onFeedback(25ms, sample(2 * mbps, 1ms), sending(limited));
    constexpr auto raisedAt = 50ms;
    limited.updateConfig(50 * mbps, 60, raisedAt);
    require(limited.decision().state == State::Cruise && limited.decision().currentBps == 2 * mbps
        && limited.decision().minRtt == 1ms && limited.decision().smoothedRtt == 1ms,
        "Raising a saturated user cap retains Cruise, rate and RTT");
    now = raisedAt;
    unsigned probes = 0;
    constexpr std::array gains{1.12, 1.20, 1.30, 1.45};
    while (limited.decision().currentBps < 40 * mbps && now < raisedAt + 2500ms) {
        const auto before = limited.decision();
        const auto traffic = sending(limited);
        now += 25ms;
        limited.onFeedback(now, sample(traffic.sentBps, 1ms), traffic);
        const auto after = limited.decision();
        require(after.state == State::Cruise || after.state == State::Probe, "Clean cap raise uses Cruise and Probe");
        if (before.state == State::Cruise && after.state == State::Probe) {
            const auto gain = gains[std::min<std::size_t>(probes, gains.size() - 1)];
            require(near(after.pacingBps, std::min(50 * mbps, before.currentBps * gain))
                && limited.burstBudget(true, 100'000, 1'000).burstCapBytes == 0,
                "Consecutive clean probes increase their gain without a frame burst");
            ++probes;
        }
    }
    const auto raisedRate = limited.decision().currentBps;
    require(probes >= gains.size() && raisedRate >= 40 * mbps && now - raisedAt <= 2500ms,
        "The 2 Mbps cap opens to at least 40 Mbps within 2.5 seconds");
    EjyCc starting({.userCapBps = 50 * mbps, .initialBps = 12 * mbps});
    starting.updateConfig(10 * mbps, 60, now);
    require(starting.decision().currentBps == 10 * mbps && starting.decision().state == State::Cruise,
        "Lowering the user cap clamps the Startup rate and enters Cruise");

    EjyCc policed({.userCapBps = 12 * mbps, .initialBps = 12 * mbps});
    auto loss = sample(9 * mbps, 1ms);
    loss.lostPackets = loss.maxLossRun = 8;
    policed.onFeedback(25ms, loss, sending(policed));
    require(policed.decision().policerDetected, "Establish a policer estimate before raising the cap");
    policed.updateConfig(2 * mbps, 60, 50ms);
    const auto policerBefore = policed.decision();
    policed.updateConfig(50 * mbps, 90, 75ms);
    const auto policerAfter = policed.decision();
    require(policerAfter.policerDetected && policerAfter.policerCeilingBps == policerBefore.policerCeilingBps
        && policerAfter.currentBps == 2 * mbps && policerAfter.state == policerBefore.state,
        "Raising a saturated user cap preserves a learned policer ceiling and state");
    std::cout << "EjyCC config: 50 Mbps preserved at 90/60 FPS, 2 -> " << raisedRate / mbps << " Mbps in "
              << (now - raisedAt) / 1ms << " ms over " << probes << " probes, policer ceiling " << policerAfter.policerCeilingBps / mbps
              << " Mbps preserved.\n";
}

void policerBelowUserCapOnly()
{
    for (const auto estimate : {8 * mbps, 11.89 * mbps}) {
        EjyCc cc({.userCapBps = 8 * mbps, .initialBps = 8 * mbps});
        auto loss = sample(estimate, 25ms);
        loss.lostPackets = loss.maxLossRun = 8;
        cc.onFeedback(25ms, loss, sending(cc));
        const auto reduced = cc.decision();
        require(!reduced.policerDetected && reduced.policerCeilingBps >= 8 * mbps
            && reduced.signal == CongestionSignal::LossCongestion && near(reduced.currentBps, 5.6 * mbps),
            "A quota at or above the cap preserves ordinary congestion handling");

        const Traffic light{.sentBps = 100'000, .appLimited = true};
        for (auto now = 50ms; now <= 4s; now += 25ms)
            cc.onFeedback(now, sample(light.sentBps, 25ms), light);
        require(near(cc.decision().wireTargetBps, 8 * mbps) && cc.burstBudget(true, 100'000, 10'000).burstCapBytes > 0,
            "An inactive quota allows idle budget recovery and keyframe bursts");
        auto scattered = sample(light.sentBps, 25ms);
        scattered.lostPackets = scattered.maxLossRun = 1;
        cc.onFeedback(4025ms, scattered, light);
        require(cc.decision().fecM > 0, "An inactive quota allows random-loss FEC");

        cc.updateConfig(12 * mbps, 60, 4050ms);
        require(cc.decision().policerDetected && !cc.decision().fecM
            && cc.burstBudget(true, 100'000, 10'000).burstCapBytes == 0,
            "Raising the cap above a remembered quota immediately applies protection");
        cc.updateConfig(reduced.policerCeilingBps, 60, 4075ms);
        require(!cc.decision().policerDetected && cc.burstBudget(true, 100'000, 10'000).burstCapBytes > 0,
            "Lowering the cap to the quota immediately restores ordinary sending");

        for (auto now = 4100ms; now <= 4250ms && cc.decision().state != State::Probe; now += 25ms)
            cc.onFeedback(now, sample(cc.decision().pacingBps, 25ms), sending(cc));
        const auto probe = cc.decision();
        require(probe.state == State::Probe && probe.pacingBps > probe.currentBps,
            "The ordinary probe starts without waiting for the quota recovery interval");
        cc.updateConfig(12 * mbps, 60, 4250ms);
        require(cc.decision().state == State::Cruise && near(cc.decision().pacingBps, probe.currentBps),
            "Switching policy discards the unconfirmed probe rate");
    }
}

void startupIgnoresStaleBurstPeak()
{
    EjyCc cc({.userCapBps = 50 * mbps, .initialBps = 10 * mbps});
    cc.onFeedback(10ms, sample(25 * mbps, 25ms), sending(cc));
    const Feedback empty{.rtt = 25ms};
    cc.onFeedback(25ms, empty, sending(cc));
    require(cc.decision().state == State::Startup && cc.decision().currentBps == 15 * mbps,
        "A burst measured earlier in the same Startup round qualifies exactly one increase");
    for (auto now : {50ms, 75ms, 100ms}) {
        cc.onFeedback(now, empty, sending(cc));
        require(cc.decision().deliveredBps == 25 * mbps && cc.decision().currentBps == 15 * mbps,
            "An empty Startup round cannot reuse the delivery window peak");
    }
    require(cc.decision().state == State::Cruise, "Three empty rounds finish Startup");
    std::cout << "EjyCC Startup: 25 Mbps burst, 10 -> 15 Mbps; held 15 Mbps across 3 empty rounds\n";
}

void policerExpiry()
{
    constexpr Traffic idle{.appLimited = true, .awaitingAck = false};
    for (const auto cap : {8 * mbps, 12 * mbps}) {
        EjyCc cc({.userCapBps = cap, .initialBps = cap});
        auto loss = sample(10 * mbps, 20ms, 20ms);
        loss.lostPackets = loss.maxLossRun = 8;
        cc.onFeedback(20ms, loss, sending(cc));
        cc.tick(200ms, idle);
        cc.tick(30'019ms, idle);
        require(near(cc.decision().policerCeilingBps, 10 * mbps), "Keep the estimate just before expiry");
        if (cap < 10 * mbps) cc.updateConfig(15 * mbps, 60, 30'020ms);
        else cc.tick(30'020ms, idle);
        require(!cc.decision().policerDetected && cc.decision().policerCeilingBps == 0,
            "Both active and dormant estimates expire after 30 seconds without congestion");
        cc.tick(30'045ms, idle);
        cc.tick(33'045ms, idle);
        require(cc.decision().wireTargetBps > cc.decision().currentBps,
            "Idle budget recovery is available after expiry");
    }

    EjyCc cc({.userCapBps = 12 * mbps, .initialBps = 12 * mbps});
    auto loss = sample(10 * mbps, 20ms, 20ms);
    loss.lostPackets = loss.maxLossRun = 8;
    cc.onFeedback(20ms, loss, sending(cc));
    cc.tick(200ms, idle);
    loss.lostPackets = loss.maxLossRun = 4;
    cc.onFeedback(20s, loss, sending(cc));
    cc.tick(49'999ms, idle);
    require(cc.decision().policerDetected, "A new congestion event restarts the expiry interval");
    cc.tick(50s, idle);
    require(!cc.decision().policerDetected, "The renewed estimate also expires");
}

void policerProbeThreshold()
{
    for (const auto [delivered, losePacket] : {std::pair{4'999'600.0, false}, std::pair{5 * mbps, false},
                                                 std::pair{5 * mbps, true}}) {
        EjyCc cc({.userCapBps = 12 * mbps, .initialBps = 12 * mbps});
        auto loss = sample(10 * mbps, 20ms, 20ms);
        loss.lostPackets = loss.maxLossRun = 8;
        auto now = 20ms;
        cc.onFeedback(now, loss, sending(cc));
        require(near(cc.decision().policerCeilingBps, 10 * mbps), "Establish a 10 Mbps quota");
        while (cc.decision().state != State::Probe && now < 7s) {
            now += 20ms;
            cc.onFeedback(now, sample(cc.decision().pacingBps, 20ms, 20ms), sending(cc));
        }
        const auto before = cc.decision();
        require(before.state == State::Probe, "Start a controlled quota probe");
        now += 20ms;
        cc.onFeedback(now, sample(delivered, 20ms, 20ms), sending(cc));
        require(cc.decision().policerDetected, "Wait for the entire probe before clearing protection");
        while (cc.decision().state == State::Probe && now < 8s) {
            now += 20ms;
            auto feedback = sample(4 * mbps, 20ms, 20ms);
            if (losePacket) feedback.lostPackets = feedback.maxLossRun = 1;
            cc.onFeedback(now, feedback, sending(cc));
        }
        const auto after = cc.decision();
        require(after.state == State::Cruise && near(after.currentBps, before.currentBps),
            "Releasing a quota cannot validate an unsupported rate increase");
        require(near(after.policerCeilingBps, losePacket || delivered < 5 * mbps ? 10 * mbps : 0.0),
            "Only delivery at or above half the quota clears the estimate");
    }
}

void policer()
{
    EjyCc cc({.userCapBps = 80 * mbps, .initialBps = 7 * mbps});
    Time now{};
    double cap = 9 * mbps;
    const auto step = [&] {
        const auto before = cc.decision();
        const auto traffic = sending(cc);
        auto feedback = sample(std::min(cap, traffic.sentBps), 25ms);
        if (traffic.sentBps > cap) {
            feedback.lostPackets = 8;
            feedback.maxLossRun = 8;
            if (before.policerDetected) {
                require(before.state == State::Probe, "EjyCC Policer loss must be confined to a controlled probe");
            }
        }
        now += 25ms;
        cc.onFeedback(now, feedback, traffic);
    };

    require(cc.decision().pacingBps < cap, "EjyCC initial pacing is below tunnel quota");
    step();
    step();
    const auto detected = cc.decision();
    require(detected.policerDetected && detected.state == State::Drain && detected.minRtt == 25ms
            && near(detected.currentBps, 7.2 * mbps) && detected.fecM == 0,
            "EjyCC identifies Policer and converges after the first loss");
    const auto burst = cc.burstBudget(true, 200 * 1024, 10 * 1024);
    require(burst.burstCapBytes == 0 && near(burst.peakBps, 1.05 * detected.currentBps),
            "EjyCC Policer locks the burst peak at 1.05x");
    while (cc.decision().policerDetected && now < 8s) step();
    const auto released = cc.decision();
    require(!released.policerDetected && released.policerCeilingBps == 0
        && released.deliveredBps >= 0.50 * detected.policerCeilingBps && released.deliveredBps <= cap,
        "A clean probe can clear the estimate without exceeding the actual quota");
    while (!cc.decision().policerDetected && now < 12s) step();
    require(cc.decision().policerDetected && cc.decision().signal == CongestionSignal::LossCongestion,
        "A fresh burst loss can detect a still-constrained link again");
    const auto beforeExpansion = now;
    cap = 15 * mbps;
    while (cc.decision().currentBps <= 9 * mbps && now < beforeExpansion + 15s) step();
    require(!cc.decision().policerDetected && cc.decision().currentBps > 9 * mbps,
        "Ordinary probes resume after the path expands");
    std::cout << "EjyCC Policer: learned, released, detected again and recovered to "
              << cc.decision().currentBps / mbps << " Mbps\n";
}

void policerAfterFeedbackTimeout()
{
    EjyCc cc({.userCapBps = 80 * mbps, .initialBps = 7 * mbps});
    cc.onFeedback(25ms, sample(8.75 * mbps, 25ms), sending(cc));
    auto loss = sample(9 * mbps, 25ms);
    loss.lostPackets = loss.maxLossRun = 8;
    Time now = 50ms;
    cc.onFeedback(now, loss, sending(cc));
    const auto locked = cc.decision();
    require(locked.policerDetected, "Establish the 9 Mbps Policer before feedback silence");
    while (cc.decision().currentBps > 2.2 * mbps && now < 2s) {
        now += 25ms;
        cc.tick(now, sending(cc));
    }
    const auto reduced = cc.decision();
    require(reduced.signal == CongestionSignal::FeedbackTimeout && reduced.currentBps <= 2.2 * mbps
        && reduced.burstCeilingBps == locked.burstCeilingBps && reduced.policerCeilingBps == locked.policerCeilingBps,
        "Feedback silence cuts the rate and preserves measured ceilings");

    const auto restored = now;
    while (cc.decision().currentBps < 6.5 * mbps && now - restored < 15s) {
        const auto traffic = sending(cc);
        require(traffic.sentBps <= 9 * mbps, "Policer recovery probes remain below the 9 Mbps quota");
        now += 25ms;
        cc.onFeedback(now, sample(traffic.sentBps, 25ms), traffic);
    }
    require(cc.decision().currentBps >= 6.5 * mbps && now - restored < 15s && !cc.decision().policerDetected,
        "Recovery clears the estimate after reaching half the measured quota");
    std::cout << "EjyCC Policer timeout: " << reduced.currentBps / mbps << " -> "
        << cc.decision().currentBps / mbps << " Mbps in " << (now - restored) / 1ms << " ms\n";
}

void policerTokenBucketRecalibration()
{
    constexpr double burstCap = 20 * mbps;
    constexpr double sustainedCap = 11 * mbps;
    EjyCc cc({.userCapBps = 80 * mbps, .initialBps = 12 * mbps});
    Time now{};
    const auto step = [&] {
        const auto traffic = sending(cc);
        const bool burst = now < 500ms;
        const double cap = burst ? burstCap : sustainedCap;
        auto feedback = sample(std::min(cap, traffic.sentBps), 25ms);
        const bool lost = !burst && traffic.sentBps > sustainedCap;
        if (lost) feedback.lostPackets = feedback.maxLossRun = 8;
        now += 25ms;
        cc.onFeedback(now, feedback, traffic);
        return lost;
    };
    while (now < 500ms) step();
    require(step(), "EjyCC token bucket loses packets when burst credits run out");
    const auto inflated = cc.decision();
    require(inflated.policerDetected && inflated.policerCeilingBps > 14 * mbps,
            "EjyCC token bucket first records the inflated burst delivery");

    while (cc.decision().currentBps > sustainedCap && now < 2s) {
        now += 25ms;
        cc.tick(now, sending(cc));
    }
    const auto afterSilence = cc.decision();
    require(afterSilence.signal == CongestionSignal::FeedbackTimeout && afterSilence.currentBps <= sustainedCap
            && afterSilence.currentBps < 0.80 * inflated.policerCeilingBps
            && afterSilence.policerCeilingBps == inflated.policerCeilingBps,
            "EjyCC token bucket feedback silence enables recovery against the inflated ceiling");

    const auto recoveryDeadline = now + 10s;
    while (cc.decision().pacingBps <= sustainedCap && now < recoveryDeadline) step();
    require(cc.decision().state == State::Probe && step(),
            "EjyCC token bucket fast recovery exceeds the sustained quota");
    const auto calibrated = cc.decision();
    require(calibrated.state == State::Drain && calibrated.policerDetected
            && calibrated.policerCeilingBps >= 9.5 * mbps && calibrated.policerCeilingBps <= 12 * mbps
            && calibrated.currentBps >= 0.80 * calibrated.policerCeilingBps
            && calibrated.currentBps <= 0.86 * calibrated.policerCeilingBps,
            "EjyCC token bucket recalibrates and returns to the slow probe range on the first recovery loss");

    int failedProbes = 0;
    double minRate = calibrated.currentBps;
    double maxRate = calibrated.currentBps;
    auto lastProbe = now;
    auto lastFailure = now;
    const auto stableUntil = now + 35s;
    while (now < stableUntil) {
        const auto before = cc.decision();
        if (step()) {
            require(before.state == State::Probe, "EjyCC token bucket steady loss is confined to probes");
            require(now - lastFailure >= 3s && cc.decision().policerDetected,
                "A renewed quota loss must re-enable protection without rapid probe retries");
            lastFailure = now;
            ++failedProbes;
        }
        const auto after = cc.decision();
        if (after.policerDetected && before.state != State::Probe && after.state == State::Probe) {
            const auto minGap = after.currentBps >= 0.90 * after.policerCeilingBps - 1.0 ? 6s : 3s;
            require(now - lastProbe >= minGap, "EjyCC token bucket stays in controlled probing after recalibration");
            lastProbe = now;
        }
        minRate = std::min(minRate, after.currentBps);
        maxRate = std::max(maxRate, after.currentBps);
    }
    require(failedProbes > 0 && minRate >= 8.5 * mbps && maxRate <= sustainedCap,
            "EjyCC token bucket stays stable for 35 s without fast recovery loss cycles");
    std::cout << "EjyCC token bucket: ceiling " << inflated.policerCeilingBps / mbps << " -> "
              << calibrated.policerCeilingBps / mbps << " Mbps, immediate rate " << calibrated.currentBps / mbps
              << " Mbps, " << failedProbes << " failed probes in 35 s, steady rate "
              << minRate / mbps << " to " << maxRate / mbps << " Mbps\n";
}

void policerQuotaShrink()
{
    EjyCc cc({.userCapBps = 80 * mbps, .initialBps = 12 * mbps});
    Time now{};
    const auto feed = [&](double cap, bool loss) {
        const auto traffic = sending(cc);
        auto feedback = sample(std::min(cap, traffic.sentBps), 25ms, 20ms);
        if (loss) feedback.lostPackets = feedback.maxLossRun = 8;
        now += 20ms;
        cc.onFeedback(now, feedback, traffic);
    };
    while (now < 400ms) feed(15 * mbps, sending(cc).sentBps > 15 * mbps);
    const auto before = cc.decision();
    require(before.state == State::Cruise && before.policerCeilingBps == 15 * mbps,
        "Start from a measured 15 Mbps policer after the initial calibration cooldown");

    constexpr double quota = 9 * mbps;
    feed(quota, true);
    require(near(cc.decision().currentBps, before.currentBps)
        && near(cc.decision().policerCeilingBps, before.policerCeilingBps),
        "Quota recalibration cannot bypass the one-second loss interval");
    // Keep the stale delivery peak in the sampler until another burst can lower the quota.
    while (now < 1100ms) {
        now += 20ms;
        cc.onFeedback(now, sample(15 * mbps, 25ms, 20ms), sending(cc));
    }
    feed(quota, true);
    const auto firstLoss = cc.decision();
    const auto firstLossAt = now;
    require(firstLoss.state == State::Drain && firstLoss.deliveredBps == before.policerCeilingBps
        && near(firstLoss.policerCeilingBps, 0.95 * before.pacingBps)
        && near(firstLoss.currentBps, 0.85 * firstLoss.policerCeilingBps),
        "The losing Cruise rate bounds the stale 15 Mbps delivery peak");
    for (int i = 0; i < 10; ++i) {
        feed(quota, true);
        require(cc.decision().policerCeilingBps == firstLoss.policerCeilingBps,
            "Overlapping 200 ms loss reports cannot recalibrate the same event twice");
    }

    // A second independent loss run should measure the new quota after the old delivery peak expires.
    for (int i = 0; i < 50; ++i) {
        now += 20ms;
        cc.onFeedback(now, sample(quota, 25ms, 20ms), {.sentBps = quota, .appLimited = false});
    }
    require(near(cc.decision().deliveredBps, quota), "Only the 9 Mbps delivery remains before pacing above quota");
    double excessBits = 0;
    while (now - firstLossAt < 5s) {
        const auto traffic = sending(cc);
        excessBits = std::max(0.0, excessBits + (traffic.sentBps - quota) * 0.020);
        const bool burstLoss = excessBits >= 8 * 1200 * 8;
        if (burstLoss) {
            require(cc.decision().state == State::Cruise && traffic.sentBps > quota && now + 20ms - firstLossAt >= 300ms,
                "Fresh non-probe traffic exceeds the shrunken quota after the cooldown");
        }
        feed(quota, burstLoss);
        if (burstLoss) break;
    }
    const auto calibrated = cc.decision();
    const auto recalibrationDelay = now - firstLossAt;
    require(calibrated.signal == CongestionSignal::LossCongestion && calibrated.policerCeilingBps >= 8.5 * mbps
        && calibrated.policerCeilingBps <= quota && calibrated.pacingBps < quota,
        "An independent loss run recalibrates the sustained quota");
    const auto stableUntil = now + 15s;
    while (now < stableUntil) {
        const bool loss = sending(cc).sentBps > quota;
        require(!loss || cc.decision().state == State::Probe, "Only a probe may exceed the shrunken quota");
        feed(quota, loss);
        require(cc.decision().currentBps <= quota && (!loss || cc.decision().policerDetected),
            "Remain below the new quota and recognize fresh probe losses");
    }
    std::cout << "EjyCC quota shrink: ceiling " << before.policerCeilingBps / mbps << " -> "
              << firstLoss.policerCeilingBps / mbps << " (10 repeated reports) -> " << calibrated.policerCeilingBps / mbps
              << " Mbps after " << recalibrationDelay / 1ms << " ms, then 15 s below quota outside probes\n";
}

constexpr auto framePeriod30Fps = 33'333us;

Traffic encodedTraffic(const EjyCc& cc)
{
    const auto rate = cc.decision();
    const double overhead = 64.0 / 1200 + rate.fecM / (10.0 + rate.fecM);
    return {.sentBps = std::min(rate.pacingBps, rate.encoderBps / (1 - overhead)), .appLimited = false};
}

void raiseCapOnTokenBucketStaysStable()
{
    constexpr auto period = 20ms;
    constexpr double bucketBits = 96'000;
    for (const double quota : {11.5 * mbps, 20 * mbps}) {
        EjyCc cc({.userCapBps = 10 * mbps, .initialBps = 10 * mbps, .targetFps = 30});
        Time now{};
        double tokens = bucketBits;
        std::array<double, 10> sentWindow{};
        std::size_t nextSlot = 0;
        std::optional<Time> hitAt;
        double wallRate = 0, initialCeiling = 0, rolledBack = 0, peakPacing = 0;
        double sentAtLoss = 0, sentAtWindowEnd = 0;
        double windowMin = std::numeric_limits<double>::max(), stableMin = windowMin;
        unsigned repeated = 0;
        const auto feed = [&](double offered) {
            now += period;
            sentWindow[nextSlot] = offered;
            nextSlot = (nextSlot + 1) % sentWindow.size();
            auto traffic = encodedTraffic(cc);
            traffic.sentBps = std::accumulate(sentWindow.begin(), sentWindow.end(), 0.0) / sentWindow.size();
            const double delivered = std::min(offered, quota + tokens / 0.020);
            tokens = std::clamp(tokens + (quota - delivered) * 0.020, 0.0, bucketBits);
            auto feedback = sample(delivered, 35ms, period);
            const auto before = cc.decision();
            const bool lost = delivered < offered;
            const bool repeatedLoss = hitAt && now - *hitAt <= 200ms;
            if (lost || repeatedLoss) feedback.lostPackets = feedback.maxLossRun = 8;
            cc.onFeedback(now, feedback, traffic);
            const auto after = cc.decision();
            if (lost && !hitAt) {
                hitAt = now;
                wallRate = before.pacingBps;
                sentAtLoss = traffic.sentBps;
                rolledBack = after.currentBps;
                initialCeiling = after.policerCeilingBps;
                require(before.state == State::Probe && after.state == State::Drain && after.policerDetected
                    && near(rolledBack, 0.92 * before.currentBps) && after.deliveredBps > wallRate
                    && near(initialCeiling, 0.95 * wallRate), "Bound the first failed probe despite the stale burst peak");
            } else if (repeatedLoss) {
                ++repeated;
                require(after.policerCeilingBps == initialCeiling && initialCeiling >= 9.5 * mbps,
                    "The same loss window cannot ratchet down the policer ceiling");
                windowMin = std::min(windowMin, after.currentBps);
                sentAtWindowEnd = traffic.sentBps;
            } else if (hitAt && now - *hitAt >= 3s) {
                stableMin = std::min(stableMin, after.currentBps);
            }
            require(after.state != State::Startup, "A cap raise keeps using progressive probes");
            if (after.state == State::Probe) require(cc.burstBudget(true, 100'000, 1'000).burstCapBytes == 0,
                "A probe cannot spend a burst budget");
            peakPacing = std::max(peakPacing, after.pacingBps);
        };

        while (now < 1s) feed(encodedTraffic(cc).sentBps);
        feed(14.5 * mbps);
        require(cc.decision().deliveredBps == 14.5 * mbps && cc.decision().state == State::Cruise,
            "Start at the 10 Mbps cap with a recent token-funded 14.5 Mbps frame");
        const auto raisedAt = now;
        cc.updateConfig(20 * mbps, 30, now);
        const bool constrained = quota < 20 * mbps;
        while (now - raisedAt < (constrained ? 6s : 2500ms)) {
            feed(encodedTraffic(cc).sentBps);
            if (!constrained && cc.decision().currentBps >= 19 * mbps) break;
        }
        if (constrained) {
            require(repeated == 10 && sentAtWindowEnd < sentAtLoss && peakPacing < 20 * mbps
                && stableMin >= 9 * mbps && stableMin <= quota
                && cc.decision().currentBps <= quota, "The 11.5 Mbps link recovers to a usable steady rate");
            std::cout << "EjyCC 11.5 Mbps token bucket: 14.5 Mbps burst, probe " << wallRate / mbps
                      << " -> " << rolledBack / mbps << " Mbps, ceiling " << initialCeiling / mbps
                      << " Mbps over 10 repeated reports, rolling send " << sentAtLoss / mbps << " -> "
                      << sentAtWindowEnd / mbps << " Mbps, transient minimum " << windowMin / mbps
                      << " Mbps, steady minimum " << stableMin / mbps << " Mbps\n";
        } else {
            require(!hitAt && cc.decision().currentBps >= 19 * mbps && now - raisedAt <= 2500ms,
                "The same controller reaches the real 20 Mbps quota within 2.5 seconds");
            std::cout << "EjyCC 20 Mbps control: 10 -> " << cc.decision().currentBps / mbps << " Mbps in "
                      << (now - raisedAt) / 1ms << " ms, zero loss\n";
        }
    }
}

void probeDrivenByEncoderBudget()
{
    EjyCc ordinary({.userCapBps = 12 * mbps, .initialBps = 12 * mbps, .targetFps = 30});
    auto bufferLoss = sample(12 * mbps, 35ms);
    bufferLoss.lostPackets = bufferLoss.maxLossRun = 4;
    ordinary.onFeedback(25ms, bufferLoss, encodedTraffic(ordinary));
    const auto ordinaryStart = ordinary.decision().currentBps;
    auto now = 25'000us;
    while (ordinary.decision().currentBps <= ordinaryStart && now < 2s) {
        const auto traffic = encodedTraffic(ordinary);
        now += framePeriod30Fps;
        ordinary.onFeedback(now, sample(traffic.sentBps, 35ms, framePeriod30Fps), traffic);
    }
    require(near(ordinary.decision().currentBps, 1.12 * ordinaryStart),
        "EjyCC 30 FPS encoder budget fills the ordinary 1.12x probe");
    while (ordinary.decision().state != State::Probe && now < 8s) {
        const auto traffic = encodedTraffic(ordinary);
        now += framePeriod30Fps;
        ordinary.onFeedback(now, sample(traffic.sentBps, 35ms, framePeriod30Fps), traffic);
    }
    const auto ordinaryProbe = ordinary.decision();
    require(ordinaryProbe.state == State::Probe && ordinary.burstBudget(true, 100'000, 1'000).burstCapBytes == 0,
        "EjyCC uses the probe pacing rate for an IDR during the probe");
    auto sparseLoss = sample(encodedTraffic(ordinary).sentBps, 35ms);
    sparseLoss.lostPackets = sparseLoss.maxLossRun = 1;
    ordinary.onFeedback(now + framePeriod30Fps, sparseLoss, encodedTraffic(ordinary));
    const auto rejected = ordinary.decision();
    require(rejected.state == State::Cruise && rejected.signal == CongestionSignal::None
        && near(rejected.currentBps, ordinaryProbe.currentBps) && near(rejected.pacingBps, ordinaryProbe.currentBps),
        "One lost packet cancels the probe without cutting the sustained rate");

    constexpr double oldQuota = 1.08 * mbps;
    EjyCc policed({.userCapBps = 3 * mbps, .targetFps = 30});
    auto quotaLoss = sample(oldQuota, 35ms);
    quotaLoss.lostPackets = quotaLoss.maxLossRun = 8;
    policed.onFeedback(25ms, quotaLoss, encodedTraffic(policed));
    policed.updateConfig(0.78 * mbps, 30, 25ms);
    policed.updateConfig(3 * mbps, 30, 25ms);
    require(near(policed.decision().policerCeilingBps, oldQuota), "EjyCC learns the old 1.08 Mbps quota");

    now = 25ms;
    while (policed.decision().state != State::Probe && now < 2s) {
        const auto traffic = encodedTraffic(policed);
        now += framePeriod30Fps;
        policed.onFeedback(now, sample(traffic.sentBps, 35ms, framePeriod30Fps), traffic);
    }
    const auto probe = policed.decision();
    require(probe.state == State::Probe && near(probe.pacingBps, 1.12 * probe.currentBps),
        "The encoder starts a quota recovery probe at 1.12x");
    const auto probeStart = now;
    while (policed.decision().state == State::Probe && now - probeStart < 1s) {
        const auto traffic = encodedTraffic(policed);
        now += framePeriod30Fps;
        policed.onFeedback(now, sample(traffic.sentBps, 35ms, framePeriod30Fps), traffic);
    }
    require(!policed.decision().policerDetected && near(policed.decision().currentBps, probe.pacingBps)
        && now - probeStart >= 9 * framePeriod30Fps, "A clean nine-frame probe releases the old quota at 30 FPS");
    std::cout << "EjyCC encoder-driven probes: 0.78 -> " << policed.decision().currentBps / mbps
              << " Mbps with policer released in " << now / 1ms << " ms\n";
}

void coeBlackoutPreservesCapacityAndRecovers()
{
    constexpr double delivered = 10.6 * mbps;
    for (const auto gap : {581ms, 1131ms}) {
        EjyCc cc({.userCapBps = 30 * mbps, .initialBps = 12 * mbps, .targetFps = 30});
        Time now{};
        while (now < 2s) {
            now += 35ms;
            const auto traffic = encodedTraffic(cc);
            cc.onFeedback(now, sample(now < 500ms ? traffic.sentBps : delivered, 35ms), traffic);
        }
        const auto sustained = cc.decision();
        require(sustained.currentBps == 30 * mbps && sustained.deliveredBps == delivered,
            "EjyCC starts COE blackout with a 30 Mbps target and 10.6 Mbps measured ceiling");
        const auto lastFeedback = now;
        for (now += 5ms; now < lastFeedback + gap; now += 5ms) cc.tick(now, encodedTraffic(cc));
        const auto timedOut = cc.decision();
        require(timedOut.signal == CongestionSignal::FeedbackTimeout && timedOut.currentBps < sustained.currentBps,
            "EjyCC reduces its rate during the COE blackout");

        auto damaged = sample(1.08 * mbps, 91'432us, gap);
        damaged.receivedPackets = 31;
        damaged.lostPackets = 33;
        damaged.maxLossRun = 12;
        now = lastFeedback + gap;
        cc.onFeedback(now, damaged, encodedTraffic(cc));
        const auto first = cc.decision();
        require(first.signal == CongestionSignal::LossCongestion && first.policerCeilingBps == 0
            && !first.policerDetected && first.queueDelay == 7054us
            && first.currentBps >= 0.70 * timedOut.currentBps
            && first.deliveredBps == (gap == 581ms ? delivered : 0),
            "EjyCC rejects the 51.6 percent loss sample and expires only stale delivery history");
        if (gap == 581ms) require(first.currentBps >= 7 * mbps, "EjyCC short COE blackout preserves a usable rate");
        const auto recoveryDeadline = now + 12s;
        do {
            const auto traffic = encodedTraffic(cc);
            now += framePeriod30Fps;
            cc.onFeedback(now, sample(traffic.sentBps, 35ms, framePeriod30Fps), traffic);
        } while ((cc.decision().state == State::Drain || cc.decision().currentBps < 8 * mbps) && now < recoveryDeadline);
        require(cc.decision().state == State::Cruise && cc.decision().currentBps >= 8 * mbps
            && !cc.decision().policerDetected, "EjyCC resumes usable delivery without pinning a fake policer ceiling");
        std::cout << "EjyCC COE blackout " << gap.count() << " ms: delivery window " << first.deliveredBps / mbps
                  << " Mbps, first feedback rate " << first.currentBps / mbps << " Mbps, recovered to "
                  << cc.decision().currentBps / mbps << " Mbps\n";
    }

    EjyCc cc({.userCapBps = 12 * mbps, .initialBps = 12 * mbps, .targetFps = 30});
    auto loss = sample(delivered, 35ms);
    loss.lostPackets = loss.maxLossRun = 8;
    cc.onFeedback(25ms, loss, encodedTraffic(cc));
    const auto learned = cc.decision().policerCeilingBps;
    cc.tick(600ms, encodedTraffic(cc));
    loss = sample(1.08 * mbps, 35ms, 581ms);
    loss.receivedPackets = 31;
    loss.lostPackets = 33;
    loss.maxLossRun = 12;
    cc.onFeedback(606ms, loss, encodedTraffic(cc));
    require(learned == delivered && cc.decision().policerCeilingBps == learned,
        "EjyCC preserves an established policer ceiling on the first feedback after a blackout");
}

void reverseAckBunchingDoesNotCauseQueueOverload()
{
    constexpr double rate = 6 * mbps;
    EjyCc cc({.userCapBps = rate, .initialBps = rate, .targetFps = 30});
    const auto active = sending(cc);
    Time now{};
    const auto checkRate = [&] {
        require(cc.decision().state == State::Cruise && cc.decision().signal == CongestionSignal::None
                && cc.decision().currentBps >= rate, "EjyCC reverse ACK bunching must not reduce the rate");
    };
    cc.onFeedback(now, sample(rate, 30ms, 20ms), active);
    for (int i = 0; i < 50; ++i) {
        now += 20ms;
        cc.onFeedback(now, sample(rate, 36ms, 20ms), active);
    }
    const auto before = cc.decision();
    require(before.minRtt == 30ms && before.smoothedRtt > 35'900us && before.smoothedRtt <= 36ms,
            "EjyCC ACK batch starts from a 30 ms minimum and approximately 36 ms SRTT");
    checkRate();
    now += 145ms;
    cc.tick(now, active);
    checkRate();

    const auto batchStart = now;
    for (int i = 0; i < 7; ++i) {
        const auto arrival = batchStart + 80us * i / 6;
        cc.onFeedback(arrival, sample(rate, 170ms - i * 20ms, 20ms), active);
        checkRate();
    }
    const auto batched = cc.decision();
    require(batched.smoothedRtt == before.smoothedRtt + (50ms - before.smoothedRtt) / 8
            && batched.queueDelay < 15ms, "EjyCC uses the batch-minimum RTT for one EWMA step");

    now = batchStart + 80us;
    for (int i = 0; i < 25; ++i) {
        now += 20ms;
        cc.onFeedback(now, sample(rate, 32ms + i % 5 * 1ms, 20ms), active);
        checkRate();
    }
    std::cout << "EjyCC reverse ACK bunching: 145 ms silence, 7 feedbacks in 80 us, queue "
              << batched.queueDelay.count() << " us, held 6 Mbps\n";
}

void splitFeedbackAfterSilence()
{
    constexpr double rate = 6 * mbps;
    EjyCc cc({.userCapBps = rate, .initialBps = rate});
    const auto traffic = sending(cc);
    Time now{};
    const auto observe = [&](Time gap, Time rtt) {
        now += gap;
        cc.onFeedback(now, sample(rate, rtt, 20ms), traffic);
        require(cc.decision().signal == CongestionSignal::None && cc.decision().currentBps == rate,
            "A reverse feedback gap must not confirm queue overload on its first wakeup");
    };
    observe(0ms, 22ms);
    for (int i = 0; i < 50; ++i) observe(20ms, 36ms);
    observe(20ms, 45ms);
    require(cc.decision().queueDelay > 15ms, "The jitter sample starts overload timing before silence");
    observe(95ms, 129ms);
    observe(4ms, 36ms);
    std::cout << "EjyCC split ACKs: 45 ms jitter, 95 ms silence, 129/36 ms RTT 4 ms apart, held 6 Mbps\n";
}

void sustainedQueueAtFeedbackCadence()
{
    EjyCc cc({.userCapBps = 6 * mbps, .initialBps = 6 * mbps});
    auto traffic = sending(cc);
    cc.onFeedback(0ms, sample(6 * mbps, 25ms), traffic);
    traffic.inBurstDrainWindow = true;
    for (auto now = 20ms; now < 200ms; now += 20ms)
        cc.onFeedback(now, sample(6 * mbps, 65ms), traffic);
    traffic.inBurstDrainWindow = false;
    for (auto offset = 0ms; offset <= 80ms; offset += 20ms) {
        cc.onFeedback(200ms + offset, sample(6 * mbps, 65ms), traffic);
        const auto expected = offset == 80ms ? CongestionSignal::QueueOverload : CongestionSignal::None;
        require(cc.decision().signal == expected, "Five high RTT batches at 20 ms confirm a queue at exactly 80 ms");
    }
    require(near(cc.decision().currentBps, 4.5 * mbps) && near(cc.decision().pacingBps, 0.85 * 4.5 * mbps),
        "Queue overload cuts the rate by 25 percent and paces at 85 percent during drain");
    std::cout << "EjyCC forward queue: 5 batches at 20 ms, first overload at 80 ms\n";
}

void ordinaryProbeBackoff()
{
    EjyCc cc({.userCapBps = 4 * mbps, .targetFps = 60});
    cc.updateConfig(30 * mbps, 60, 0us);
    Time now{};
    const auto feed = [&](unsigned lost = 0, bool missing = false) {
        const auto traffic = sending(cc);
        auto feedback = sample(missing ? 0 : traffic.sentBps, 25ms, 10ms);
        feedback.receivedPackets = 100 - lost;
        feedback.lostPackets = feedback.maxLossRun = lost;
        cc.onFeedback(now += 10ms, feedback, traffic);
    };
    const auto awaitProbe = [&](Time wait, double gain) {
        const auto start = now;
        const auto rate = cc.decision().currentBps;
        while (cc.decision().state == State::Cruise && now - start <= wait) feed();
        const auto probe = cc.decision();
        require(probe.state == State::Probe && now - start == wait && near(probe.pacingBps, rate * gain),
            "Ordinary probe follows the expected backoff and gain");
    };
    awaitProbe(110ms, 1.12);
    for (const auto wait : {500ms, 1000ms, 2000ms, 3000ms, 3000ms}) {
        feed(1);
        require(cc.decision().state == State::Cruise && near(cc.decision().currentBps, 4 * mbps)
            && cc.decision().probeBackoffRemaining == wait, "Rejected trials preserve the sustained rate");
        awaitProbe(wait, 1.12);
    }
    for (const double gain : {1.20, 1.30, 1.45, 1.45}) {
        const auto target = cc.decision().pacingBps;
        for (int i = 0; i < 15; ++i) feed();
        require(near(cc.decision().currentBps, target), "Delivered probes clear the failure count");
        awaitProbe(110ms, gain);
    }
    const auto stable = cc.decision().currentBps;
    for (int i = 0; i < 15; ++i) feed(0, true);
    require(near(cc.decision().currentBps, stable), "Missing delivery samples do not raise pacing");
    awaitProbe(110ms, 1.12);
    cc.onFeedback(now += 10ms, sample(50'000, 25ms), {.sentBps = 50'000, .appLimited = true});
    awaitProbe(110ms, 1.12);
    feed(1);
    awaitProbe(500ms, 1.12);
    cc.tick(now + 120ms, sending(cc));
    require(cc.decision().signal == CongestionSignal::FeedbackTimeout && cc.decision().state == State::Drain
        && cc.decision().probeBackoffRemaining == 1s, "A probe timeout drains and advances backoff once");
    std::cout << "EjyCC ordinary retries: 500/1000/2000/3000/3000 ms, clean gains up to 45%, no idle penalty\n";
}

void ordinaryProbeLossWindow()
{
    for (bool newLoss : {false, true}) {
        EjyCc cc({.userCapBps = 4 * mbps, .targetFps = 60});
        cc.updateConfig(8 * mbps, 60, 0us);
        const auto expected = newLoss ? 1075ms : 625ms;
        for (auto now = 0ms; now <= expected; now += 25ms) {
            auto feedback = sample(cc.decision().pacingBps, 25ms);
            // The same loss appears in every report until it leaves the 200 ms window.
            if (now >= 125ms && now < 325ms) feedback.latestLostSeq = 42;
            if (newLoss && now == 325ms) feedback.latestLostSeq = 43;
            if (feedback.latestLostSeq) feedback.lostPackets = feedback.maxLossRun = 1;
            cc.onFeedback(now, feedback, sending(cc));
            const bool probing = now == 100ms || now == expected;
            require(cc.decision().state == (probing ? State::Probe : State::Cruise),
                "Only fresh loss during backoff starts the 750 ms FEC quiet window");
        }
    }
}

void ordinaryCapacityRecovery()
{
    constexpr double bottleneck = 4.8 * mbps;
    EjyCc cc({.userCapBps = 4.4 * mbps, .initialBps = 4.4 * mbps, .targetFps = 60});
    cc.updateConfig(8 * mbps, 60, 0us);
    unsigned rejections = 0;
    Time now{}, restoredAt{};
    while (now < 6s && cc.decision().currentBps < 8 * mbps) {
        const auto before = cc.decision();
        const auto capacity = rejections < 3 ? bottleneck : 8 * mbps;
        auto feedback = sample(std::min(capacity, before.pacingBps), 35ms, 20ms);
        if (before.pacingBps > capacity) feedback.lostPackets = feedback.maxLossRun = 1;
        cc.onFeedback(now += 20ms, feedback, sending(cc));
        const auto after = cc.decision();
        require(!after.policerDetected && after.signal == CongestionSignal::None && after.currentBps <= capacity,
            "A single lost packet rejects the trial without a formal congestion cut");
        if (feedback.lostPackets) {
            require(after.state == State::Cruise && near(after.currentBps, 4.4 * mbps)
                && near(after.pacingBps, after.currentBps) && near(after.burstCeilingBps, bottleneck),
                "Keep the sustained rate and the burst reference while constrained");
            if (++rejections == 3) restoredAt = now;
        }
    }
    require(rejections == 3 && near(cc.decision().currentBps, 8 * mbps) && now - restoredAt <= 3500ms
        && near(cc.decision().burstCeilingBps, bottleneck) && near(cc.burstBudget(true, 250 * 1024, 1024).peakBps, 1.35 * 8 * mbps),
        "Open probes cross a former bottleneck while large frames keep their peak limit");
    std::cout << "EjyCC ordinary path: 4.4 Mbps held on 4.8 Mbps, restored 8 Mbps in "
              << (now - restoredAt) / 1ms << " ms after three rejections\n";
}

void recoverRaisedCapAtLowUtilization()
{
    constexpr double capacity = 8 * mbps;
    EjyCc cc({.userCapBps = 1.4 * mbps, .targetFps = 30});
    cc.updateConfig(2 * mbps, 30, 0us);
    auto loss = sample(987'500, 27ms, 32ms);
    loss.lostPackets = loss.maxLossRun = 4;
    cc.onFeedback(0us, loss, sending(cc));
    constexpr auto raisedAt = 100ms;
    cc.onFeedback(raisedAt, sample(550'000, 27ms), sending(cc));
    const auto start = cc.decision();
    require(start.state == State::Cruise && near(start.currentBps, 790'000)
        && !start.policerDetected, "Set up the 0.79 Mbps ordinary recovery at a 2 Mbps user cap");
    cc.updateConfig(10 * mbps, 30, raisedAt);

    Time elapsed{}, firstProbeAt{};
    unsigned completedInFiveSeconds = 0;
    double fiveSecondRate = 0;
    while (elapsed < 12s && cc.decision().currentBps < 0.90 * capacity) {
        const auto before = cc.decision();
        elapsed += 20ms;
        // Each feedback interval carries 14 ms of paced packets and 6 ms of idle time.
        const Traffic traffic{.sentBps = 0.70 * before.pacingBps, .appLimited = false};
        // Refresh the minimum within its 10 s window and keep the smoothed RTT at 38 ms otherwise.
        const Time rtt = elapsed % 8s == 0us ? 27ms : 38ms + 7 * (38ms - before.smoothedRtt);
        auto feedback = sample(std::min(before.pacingBps, capacity), rtt, 14ms);
        if (before.pacingBps > capacity) feedback.lostPackets = feedback.maxLossRun = 1;
        cc.onFeedback(raisedAt + elapsed, feedback, traffic);
        const auto after = cc.decision();
        require(after.minRtt == 27ms && after.signal == CongestionSignal::None,
            "The 8 Mbps link has no loss or queue overload during recovery");
        if (elapsed <= 6s)
            require(after.queueDelay == 11ms, "Keep an 11 ms forward queue during ordinary recovery");
        if (!firstProbeAt.count() && after.state == State::Probe) firstProbeAt = elapsed;
        if (before.state == State::Probe && after.state == State::Cruise) {
            require(near(after.currentBps, before.pacingBps) && near(after.currentBps, 1.12 * before.currentBps),
                "Each recovery probe admits the delivered 12 percent increase");
            if (elapsed <= 5s) ++completedInFiveSeconds;
        }
        if (elapsed == 5s) fiveSecondRate = after.currentBps;
    }
    const auto result = cc.decision();
    require(firstProbeAt == 180ms && completedInFiveSeconds >= 10 && result.currentBps >= 0.90 * capacity,
        "Use four smoothed RTTs even after a cut, and recover at 70 percent utilization");
    std::cout << "EjyCC 2 -> 10 Mbps cap, 8 Mbps link, 27 ms minimum RTT, 11 ms queue, 70% utilization: 0.79 -> "
        << fiveSecondRate / mbps << " Mbps in 5 s (" << completedInFiveSeconds << " probes), first probe at "
        << firstProbeAt / 1ms << " ms, reached " << result.currentBps / mbps << " Mbps in " << elapsed / 1ms << " ms.\n";
}

void amfCbrProbeAtRaisedCap()
{
    EjyCc cc({.userCapBps = 1.4 * mbps, .targetFps = 30});
    cc.updateConfig(2 * mbps, 30, 0us);
    auto loss = sample(1'180'800, 26ms);
    loss.lostPackets = loss.maxLossRun = 4;
    cc.onFeedback(0us, loss, sending(cc));

    Time now{};
    const auto feed = [&](double bps) {
        now += 25ms;
        // Hold the smoothed RTT at 33 ms above a 26 ms minimum.
        const auto srtt = cc.decision().smoothedRtt;
        cc.onFeedback(now, sample(bps, srtt + 8 * (33ms - srtt)), sending(cc));
    };
    while (cc.decision().currentBps < 1.05 * mbps && now < 4s) feed(cc.decision().pacingBps);
    const auto before = cc.decision();
    require(std::abs(before.currentBps - 1.058 * mbps) < 200,
        "Establish the second COE cap raise at 1.058 Mbps");
    cc.updateConfig(10 * mbps, 30, now);
    const auto raisedAt = now;
    while (cc.decision().state == State::Cruise && now - raisedAt < 1s) feed(before.currentBps);
    const auto probe = cc.decision();
    require(probe.state == State::Probe && near(probe.pacingBps, 1.12 * before.currentBps),
        "The cap raise starts a fresh 12 percent trial at 1.185 Mbps");
    const auto probeAt = now;
    for (int batch = 0; batch < 12; ++batch) {
        if (batch > 0) require(cc.decision().state == State::Probe, "30 FPS probe spans nine frames");
        feed(batch < 3 ? 980'000 : 1'030'000);
    }
    require(cc.decision().state == State::Cruise && near(cc.decision().currentBps, probe.pacingBps)
        && cc.decision().queueDelay == 7ms, "Accept 87 percent AMF delivery with zero loss and 7 ms of queue");
    std::cout << "EjyCC AMF CBR: " << before.currentBps / mbps << " -> " << cc.decision().currentBps / mbps
              << " Mbps at 1.03 Mbps delivery in " << (now - probeAt) / 1ms << " ms\n";
}

void partiallyDeliveredOpenProbe()
{
    for (const auto [targetGain, deliveredGain] : {std::pair{1.30, 1.10}, std::pair{1.45, 1.10},
                                                std::pair{1.30, 1.02}}) {
        EjyCc cc({.userCapBps = 2 * mbps});
        cc.updateConfig(20 * mbps, 60, 0us);
        Time now{};
        const auto nextProbe = [&] {
            while (cc.decision().state == State::Cruise && now < 3s) {
                now += 25ms;
                cc.onFeedback(now, sample(cc.decision().currentBps, 1ms), sending(cc));
            }
            require(cc.decision().state == State::Probe, "Start the next open-headroom probe");
            return cc.decision();
        };
        auto probe = nextProbe();
        while (!near(probe.pacingBps, targetGain * probe.currentBps)) {
            for (int i = 0; i < 6; ++i)
                cc.onFeedback(now += 25ms, sample(probe.pacingBps, 1ms), sending(cc));
            require(cc.decision().state == State::Cruise && near(cc.decision().currentBps, probe.pacingBps),
                "Full delivery accepts the preceding gain before the underfilled probe");
            probe = nextProbe();
        }
        const auto partial = sample(deliveredGain * probe.currentBps, 1ms);
        const double delivered = partial.delivery.bytes * 320.0; // 25 ms sample in bits per second.
        for (int i = 0; i < 6; ++i) cc.onFeedback(now += 25ms, partial, sending(cc));
        const double expected = deliveredGain >= 1.03 ? delivered : probe.currentBps;
        require(cc.decision().state == State::Cruise && near(cc.decision().currentBps, expected)
            && cc.decision().probeBackoffRemaining == 0us,
            "An underfilled probe needs three percent growth to advance and does not add backoff");
        probe = nextProbe();
        require(near(probe.pacingBps, 1.12 * expected), "Underfilled probes reset the next gain to 12 percent");
        std::cout << "EjyCC " << targetGain << "x probe, " << deliveredGain << "x delivery: target "
                  << expected / mbps << " Mbps, next gain 1.12x\n";
    }
}

void lowRateSaturation()
{
    EjyCc cc({.userCapBps = 2 * mbps, .targetFps = 30});
    auto loss = sample(408'750, 33ms, 32ms);
    loss.lostPackets = loss.maxLossRun = 4;
    cc.onFeedback(0us, loss, sending(cc));
    cc.onFeedback(100ms, sample(250'000, 33ms), sending(cc));
    require(cc.decision().state == State::Cruise && near(cc.decision().currentBps, 327'000),
        "Establish the 327 kbps ordinary recovery rate");
    Traffic traffic{.sentBps = 110'000, .sustainedSentBps = 250'000, .appLimited = false};
    for (auto now = 125ms; now < 1s; now += 25ms) {
        cc.onFeedback(now, sample(traffic.sentBps, 33ms), traffic);
        require(cc.decision().state == State::Cruise, "A 200 ms window below 35 percent ignores older traffic");
    }
    for (auto elapsed = 0ms; elapsed <= 150ms; elapsed += 25ms) {
        traffic.sentBps = elapsed % 50ms == 0ms ? 185'000 : 285'000;
        cc.onFeedback(1s + elapsed, sample(traffic.sentBps, 33ms), traffic);
        require(cc.decision().state == (elapsed < 150ms ? State::Cruise : State::Probe),
            "A six-frame trough with sustained 250 kbps preserves the four-RTT saturation interval");
    }
    for (auto now = 1175ms; now <= 1450ms; now += 25ms)
        cc.onFeedback(now, sample(cc.decision().pacingBps, 33ms), traffic);
    require(near(cc.decision().currentBps, 327'000 * 1.12), "The saturated low-rate probe raises the target");
    std::cout << "EjyCC 185-285 kbps sawtooth, 500 ms mean 250 kbps: 327 -> "
              << cc.decision().currentBps / 1000 << " kbps, probe at 150 ms\n";
}

void lossThresholdAndInterval()
{
    EjyCc cc({.userCapBps = 8 * mbps, .initialBps = 8 * mbps});
    const auto report = [&](Time now, unsigned received, unsigned lost, unsigned run) {
        auto feedback = sample(cc.decision().pacingBps, 25ms);
        feedback.receivedPackets = received;
        feedback.lostPackets = lost;
        feedback.maxLossRun = run;
        cc.onFeedback(now, feedback, sending(cc));
        return cc.decision();
    };
    for (const auto& d : {report(0ms, 96, 4, 4), report(25ms, 91, 9, 6), report(50ms, 8, 2, 2),
                          report(60ms, 28, 3, 3)})
        require(d.signal == CongestionSignal::None && d.state == State::Cruise && !d.policerDetected
            && near(d.currentBps, 8 * mbps), "Loss below 10 percent or three packets cannot reduce the rate");

    constexpr auto firstAt = 75ms;
    const auto first = report(firstAt, 27, 3, 3);
    require(first.signal == CongestionSignal::LossCongestion && near(first.currentBps, 5.6 * mbps),
        "Exactly three lost packets out of thirty trigger congestion");
    for (auto elapsed = 25ms; elapsed <= 750ms; elapsed += 25ms)
        cc.onFeedback(firstAt + elapsed, sample(50'000, 25ms), {.sentBps = 50'000, .appLimited = true});
    for (auto elapsed = 775ms; elapsed <= 875ms; elapsed += 25ms)
        report(firstAt + elapsed, 30, 0, 0);
    require(cc.decision().state == State::Probe, "Start a trial during the loss cooldown");
    const auto interrupted = report(firstAt + 900ms, 27, 3, 3);
    require(interrupted.state == State::Cruise && near(interrupted.currentBps, first.currentBps)
        && near(interrupted.pacingBps, first.currentBps), "Probe loss cannot bypass the one-second interval");
    const auto early = report(firstAt + 999ms, 27, 3, 3);
    require(near(early.currentBps, first.currentBps), "Do not cut again at 999 ms");
    const auto next = report(firstAt + 1s, 27, 3, 3);
    require(next.signal == CongestionSignal::LossCongestion && near(next.currentBps, 0.70 * first.currentBps),
        "New loss can reduce the rate again at exactly one second");
    std::cout << "EjyCC loss threshold: 3/30 cuts, 4/100 and 9/100 bursts held, 999 ms held, 1 s cuts\n";
}

void repeatedTimeoutBackoff()
{
    EjyCc cc({.userCapBps = 2 * mbps});
    cc.onFeedback(0us, sample(2 * mbps, 47ms), sending(cc));
    constexpr auto timeout = 4 * 47ms + 20ms;
    cc.tick(timeout - 1ms, sending(cc));
    require(cc.decision().currentBps == 2 * mbps, "Wait four 47 ms RTTs and one feedback period");
    cc.tick(timeout, sending(cc));
    const double first = cc.decision().currentBps;
    require(near(first, 1.4 * mbps) && cc.decision().signal == CongestionSignal::FeedbackTimeout,
        "The first timeout in a silence immediately reduces by 30 percent");
    for (auto offset : {151ms, 450ms, 499ms, 500ms}) {
        cc.tick(timeout + offset, sending(cc));
        require(near(cc.decision().currentBps, offset < 500ms ? first : 0.70 * first),
            "The same silence can only reduce the rate again after 500 ms");
    }
    cc.onFeedback(timeout + 501ms, sample(first, 47ms), sending(cc));
    cc.tick(2 * timeout + 501ms, sending(cc));
    require(near(cc.decision().currentBps, 0.70 * 0.70 * first),
        "Fresh feedback starts a separate silence with an immediate first timeout");
    std::cout << "EjyCC 47 ms SRTT: first timeout at " << timeout / 1ms << " ms, repeat at +500 ms\n";
}

void repeatedQueueBackoff()
{
    EjyCc cc({.userCapBps = 2 * mbps});
    cc.onFeedback(0ms, sample(2 * mbps, 25ms), sending(cc));
    cc.onFeedback(20ms, sample(2 * mbps, 265ms), sending(cc)); // Smoothed RTT reaches 55 ms.
    for (auto now = 40ms; now <= 100ms; now += 20ms)
        cc.onFeedback(now, sample(2 * mbps, 55ms), sending(cc));
    const auto first = cc.decision();
    require(first.signal == CongestionSignal::QueueOverload && near(first.currentBps, 1.5 * mbps)
        && first.smoothedRtt == 55ms, "A sustained queue at 55 ms SRTT triggers the first reduction");
    for (auto offset : {40ms, 80ms, 120ms, 163ms, 200ms, 249ms, 250ms}) {
        cc.onFeedback(100ms + offset, sample(2 * mbps, 55ms), sending(cc));
        require(cc.decision().signal == CongestionSignal::QueueOverload
            && near(cc.decision().currentBps, offset < 250ms ? first.currentBps : 0.75 * first.currentBps),
            "Persistent queue overload waits 250 ms before the second reduction");
    }
    std::cout << "EjyCC 55 ms SRTT queue: 1.5 Mbps held at +163 ms, "
              << cc.decision().currentBps / mbps << " Mbps at +250 ms\n";
}

void queueBlocksProbe()
{
    constexpr auto base = 6 * mbps;
    EjyCc cc({.userCapBps = base, .initialBps = base, .targetFps = 60});
    Time now{};
    const auto feed = [&](Time gap, Time rtt) {
        now += gap;
        const auto traffic = sending(cc);
        cc.onFeedback(now, sample(traffic.sentBps, rtt), traffic);
    };
    feed(0ms, 28ms);
    cc.updateConfig(10 * mbps, 60, now);
    feed(20ms, 28ms);
    feed(200ms, 160ms);
    const auto blocked = cc.decision();
    require(blocked.queueDelay == 16'500us && blocked.state == State::Cruise && blocked.currentBps == base,
        "A saturated cruise refuses a probe at 16.5 ms queue delay");
    const auto awaitProbe = [&] {
        for (int i = 0; i < 40 && cc.decision().state == State::Cruise; ++i) feed(20ms, 28ms);
        require(cc.decision().state == State::Probe && cc.decision().queueDelay <= 12ms,
            "Resume probing once the forward queue drains");
    };
    awaitProbe();
    const auto srtt = cc.decision().smoothedRtt;
    feed(250ms, srtt + 8 * (44'700us - srtt));
    const auto rejected = cc.decision();
    require(rejected.queueDelay == 16'700us && rejected.state == State::Cruise && rejected.currentBps == base
        && rejected.deliveredBps >= 1.12 * base - 400 && rejected.probeBackoffRemaining == 500ms,
        "Back off an adequately delivered probe ending at 16.7 ms queue delay");
    awaitProbe();
    for (int i = 0; i < 6; ++i) feed(25ms, 28ms);
    require(cc.decision().state == State::Cruise && near(cc.decision().currentBps, 1.12 * base),
        "A clean probe after the queue drains raises the rate");
    std::cout << "EjyCC queued probes: " << blocked.queueDelay.count() << " / " << rejected.queueDelay.count()
              << " us held 6 Mbps, drained queue accepted " << cc.decision().currentBps / mbps << " Mbps\n";
}

void rejectIdleMicrobursts()
{
    EjyCc cc({.userCapBps = 6 * mbps, .initialBps = 6 * mbps});
    cc.onFeedback(0ms, sample(6 * mbps, 28ms), sending(cc));
    const auto idle = Traffic{.appLimited = true};
    Feedback feedback{.rtt = 28ms, .delivery = {1600, 17us, 17us}};
    cc.onFeedback(20ms, feedback, idle);
    require(cc.decision().deliveredBps == 6 * mbps, "Discard the 753 Mbps idle microburst");
    feedback.delivery = {3200, 17us, 17us};
    cc.onFeedback(40ms, feedback, sending(cc));
    require(cc.decision().deliveredBps == 6 * mbps, "Discard microbursts even during active sending");
    feedback.delivery = {8000, 8ms, 8ms};
    cc.onFeedback(10min, feedback, idle);
    require(cc.decision().deliveredBps == 6 * mbps, "Sparse idle delivery cannot raise or age out the active estimate");
    std::cout << "EjyCC delivery: 1600 B / 17 us and 8000 B / 8 ms left estimate at "
              << cc.decision().deliveredBps / mbps << " Mbps after 10 min\n";
}

void appLimitedSpikeAndTransientRttRecovery()
{
    constexpr double rate = 6 * mbps;
    constexpr double idleRate = 52'000;
    EjyCc cc({.userCapBps = rate, .initialBps = rate, .targetFps = 30});
    const auto active = sending(cc);
    const auto idle = Traffic{.sentBps = idleRate, .appLimited = true};
    Time now{};
    const auto activeFeedback = [&](Time rtt) {
        now += 20ms;
        cc.onFeedback(now, sample(rate, rtt, 20ms), active);
        require(cc.decision().signal == CongestionSignal::None && cc.decision().currentBps == rate,
                "EjyCC transient RTT changes must not reduce the active rate");
    };
    cc.onFeedback(now, sample(rate, 30ms, 20ms), active);
    for (int i = 0; i < 50; ++i) activeFeedback(36ms);
    now += 20ms;
    cc.onFeedback(now, sample(idleRate, 141ms, 20ms), idle);
    require(cc.decision().signal == CongestionSignal::None && cc.decision().currentBps == rate,
            "EjyCC app-limited RTT spike must not reduce the rate");
    for (int i = 0; i < 10; ++i) activeFeedback(33ms);

    for (int i = 0; i < 3; ++i) activeFeedback(120ms);
    activeFeedback(35ms);
    const auto recoveredQueue = cc.decision().queueDelay;
    require(recoveredQueue > 15ms, "Recovered RTT still leaves the smoothed queue above its threshold");
    for (int i = 0; i < 10; ++i) activeFeedback(35ms);

    // Idle feedback must clear an active queue timer even when its RTT stays high.
    for (int i = 0; i < 3; ++i) activeFeedback(120ms);
    now += 40ms;
    cc.onFeedback(now, sample(idleRate, 141ms, 20ms), idle);
    require(cc.decision().signal == CongestionSignal::None && cc.decision().currentBps == rate,
            "EjyCC app-limited feedback clears a pending queue overload");
    activeFeedback(33ms);
    std::cout << "EjyCC RTT recovery: held 6 Mbps through an app-limited 141 ms spike and recovery with "
              << recoveredQueue.count() << " us of smoothed queue delay\n";
}

void feedbackSilence()
{
    EjyCc cc({.userCapBps = 8 * mbps, .initialBps = 8 * mbps});
    const auto active = sending(cc);
    cc.onFeedback(10ms, sample(8 * mbps, 40ms), active);
    cc.tick(189ms, active);
    require(cc.decision().state == State::Cruise, "EjyCC allows four smoothed RTTs plus the feedback period");
    cc.tick(190ms, active);
    const auto decision = cc.decision();
    require(decision.state == State::Drain && decision.signal == CongestionSignal::FeedbackTimeout
            && near(decision.currentBps, 5.6 * mbps), "EjyCC no-feedback timeout cuts rate immediately");
    cc.tick(191ms, active);
    require(near(cc.decision().currentBps, decision.currentBps), "EjyCC reduction cooldown");
    EjyCc idle({.userCapBps = 8 * mbps, .initialBps = 8 * mbps});
    idle.tick(1s, {});
    idle.tick(2s, active);
    require(idle.decision().state == State::Cruise, "EjyCC idle silence cannot trigger a timeout on wake");
    idle.tick(2120ms, active);
    require(idle.decision().signal == CongestionSignal::FeedbackTimeout, "EjyCC uses the 120 ms minimum");
    std::cout << "EjyCC feedback silence: 180 ms at 40 ms SRTT, 8 -> "
              << decision.currentBps / mbps << " Mbps; idle wake timeout 120 ms\n";
}

void randomLoss()
{
    EjyCc cc({.userCapBps = 8 * mbps, .initialBps = 8 * mbps, .pathMtu = 1360});
    const auto cruise = cc.decision();
    require(cruise.pacingBps == 8 * mbps && near(cruise.encoderBps, 8 * mbps * 1296 / 1360),
        "EjyCC 8 Mbps cruise with IPv4 MTU 1360 uses the full 1296-byte payload");
    const auto active = sending(cc);
    auto feedback = sample(8 * mbps, 10ms);
    const auto expect = [&](unsigned m) {
        const auto d = cc.decision();
        require(d.state == State::Cruise && d.currentBps == 8 * mbps && d.fecK == 10 && d.fecM == m,
                "EjyCC sparse random loss changes FEC without rate reduction");
        require(near(d.encoderBps, 8 * mbps * (1 - 64.0 / 1360 - m / (10.0 + m))),
                "EjyCC accounts for FEC exactly once");
    };
    expect(0);
    feedback.receivedPackets = 99;
    feedback.lostPackets = feedback.maxLossRun = 1;
    cc.onFeedback(25ms, feedback, active);
    expect(1);
    feedback.receivedPackets = 98;
    feedback.lostPackets = feedback.maxLossRun = 2;
    cc.onFeedback(50ms, feedback, active);
    expect(2);
    feedback = sample(8 * mbps, 10ms);
    for (auto now = 75ms; now < 5050ms; now += 25ms) cc.onFeedback(now, feedback, active);
    cc.onFeedback(5049ms, feedback, active);
    expect(2);
    cc.onFeedback(5050ms, feedback, active);
    expect(0);
    std::cout << "EjyCC random loss: 1% -> 10:1, 2% -> 10:2, 5 s clean -> 10:0 at 8 Mbps, IPv4 MTU 1360 budget "
              << cruise.encoderBps / mbps << " Mbps\n";
}

void debtAndOverhead()
{
    EjyCc cc({.userCapBps = 12 * mbps, .initialBps = 12 * mbps});
    const auto base = cc.decision();
    auto traffic = sending(cc);
    cc.onFeedback(25ms, sample(12 * mbps, 25ms), traffic);
    require(cc.burstBudget(false, 30'000, 20'000).burstCapBytes == 0
            && cc.burstBudget(false, 30'001, 20'000).burstCapBytes == 96 * 1024, "EjyCC large frame threshold");
    cc.onFeedback(50ms, sample(12 * mbps, 75ms), traffic);
    require(cc.decision().queueDelay == 6250us, "EjyCC observed queue pressure for frame payback");
    cc.recordBurst(20'000);
    const auto taxed = cc.decision();
    require(near(taxed.alphaPayback, 0.84) && near(taxed.encoderBps, taxed.alphaPayback * base.encoderBps),
            "EjyCC charges for a burst only under pressure");
    for (int frame = 0; frame < 5; ++frame) {
        const auto previous = cc.decision().burstDebtBytes;
        cc.onFrameEncoded(cc.decision());
        require(cc.decision().burstDebtBytes < previous, "EjyCC progressively consumes burst debt");
    }
    require(cc.decision().burstDebtBytes == 0 && cc.decision().alphaPayback == 1, "EjyCC clears debt in five frames");
    cc.recordBurst(100'000);
    require(cc.decision().alphaPayback == 0.60, "EjyCC payback lower bound");
    auto feedback = sample(12 * mbps, 25ms);
    feedback.maxLossRun = feedback.lostPackets = 4;
    cc.onFeedback(75ms, feedback, traffic);
    const auto drained = cc.decision();
    require(drained.state == State::Drain && drained.burstDebtBytes == 0 && drained.alphaPayback == 1
            && near(drained.wireTargetBps / drained.currentBps * drained.alphaPayback, 0.80)
            && near(drained.encoderBps, drained.currentBps * 0.80 * (1 - 64.0 / 1200)),
            "EjyCC DRAIN clears debt and applies only the 0.80 reduction to wire target");
    EjyCc ipv6({.userCapBps = 12 * mbps, .initialBps = 12 * mbps, .ipv6 = true});
    const auto ipv6Budget = ipv6.decision().encoderBps;
    require(near(ipv6Budget, 12 * mbps * (1 - 84.0 / 1200)), "EjyCC IPv6 overhead");
    ipv6.setPathMtu(1440);
    require(near(ipv6.decision().encoderBps, 12 * mbps * (1 - 84.0 / 1440)), "EjyCC updates PMTU");
    std::cout << "EjyCC debt: alpha=" << taxed.alphaPayback << ", 20000 -> 0 B in 5 frames, DRAIN alpha="
              << drained.alphaPayback << ", wire/current=0.80; IPv4 encoder " << base.encoderBps
              << " bps, IPv6 " << ipv6Budget << " bps at MTU 1200\n";
}

void appLimitedAndCapture()
{
    EjyCc cc({.userCapBps = 1.75 * mbps});
    auto active = sending(cc);
    cc.onFeedback(25ms, sample(1.75 * mbps, 25ms), active);
    const auto delivered = cc.decision().deliveredBps;
    for (auto now = 50ms; now <= 1500ms; now += 25ms)
        cc.onFeedback(now, sample(100'000, 25ms), Traffic{.sentBps = 100'000});
    require(cc.decision().deliveredBps == delivered, "EjyCC app-limited delivery survives max-filter window");
    auto loss = sample(1.75 * mbps, 25ms);
    loss.lostPackets = loss.maxLossRun = 4;
    cc.onFeedback(1525ms, loss, active);
    // Keep the budget low for the cadence test even when clean probes can now recover in seconds.
    cc.updateConfig(1.3 * mbps, 60, 1525ms);
    const auto nominal = cc.decision().captureInterval;
    const auto feed = [&](Time now) {
        active.sentBps = cc.decision().pacingBps;
        cc.onFeedback(now, sample(active.sentBps, 25ms), active);
    };
    for (auto now = 1550ms; now <= 3750ms; now += 25ms) feed(now);
    require(cc.decision().encoderBps < 1.5 * mbps && cc.decision().captureInterval == nominal,
            "EjyCC DRS above minimum preserves frame rate");
    active.drsAtLowestTier = true;
    for (auto now = 3775ms; now <= 5775ms; now += 25ms) feed(now);
    require(cc.decision().captureInterval == nominal, "EjyCC holds frame rate through exactly two seconds");
    feed(5800ms);
    const auto slowed = cc.decision().captureInterval;
    require(slowed > nominal, "EjyCC low-tier sustained low bitrate extends capture interval");
    cc.updateConfig(1.75 * mbps, 60, 5800ms);
    auto now = 5825ms;
    while (now < 50s && cc.decision().encoderBps < 1.5 * mbps) { feed(now); now += 25ms; }
    require(cc.decision().captureInterval > nominal, "EjyCC capture recovery is gradual");
    // A temporary encoder budget during Probe can cross the threshold before Cruise sustains it.
    for (; now < 51s; now += 25ms) {
        const auto rate = cc.decision();
        if (rate.state == State::Cruise && rate.encoderBps >= 1.5 * mbps && rate.captureInterval == nominal) break;
        feed(now);
    }
    require(cc.decision().encoderBps >= 1.5 * mbps && cc.decision().captureInterval == nominal,
            "EjyCC capture recovers to target fps");
    std::cout << "EjyCC app-limited: retained " << delivered << " bps; capture interval "
              << nominal.count() << " -> " << slowed.count() << " -> " << nominal.count() << " us\n";
}

void lightDesktopThenMotion()
{
    constexpr double base = 10 * mbps;
    EjyCc cc({.userCapBps = base, .initialBps = base, .targetFps = 90});
    cc.updateConfig(50 * mbps, 90, 0us);
    const Traffic desktop{.sentBps = 200'000, .appLimited = true};
    Time last{};
    for (int frame = 1; frame <= 90 * 600; ++frame) {
        const auto phase = frame % 180;
        const Time delay = 1ms * std::clamp(std::min(phase - 75, 105 - phase), 0, 15);
        const auto at = frame * 11111us + delay;
        const PacketGroup group{at, 11111us, at - last, false};
        last = at;
        auto feedback = sample(desktop.sentBps, 4ms + delay);
        feedback.groups = std::span(&group, 1);
        cc.onFeedback(at, feedback, desktop);
        require(cc.decision().currentBps == base && cc.decision().burstCeilingBps == 0
            && cc.decision().state == State::Cruise, "A light desktop jitter cycle cannot spend path capacity");
    }
    for (auto elapsed = 20ms; elapsed <= 3s; elapsed += 20ms) {
        const auto traffic = sending(cc);
        cc.onFeedback(last + elapsed, sample(traffic.sentBps, 4ms, 20ms), traffic);
    }
    require(cc.decision().currentBps >= 40 * mbps, "Motion after a ten-minute light desktop immediately opens headroom");

    auto loss = sample(desktop.sentBps, 4ms);
    loss.lostPackets = loss.maxLossRun = 4;
    cc.onFeedback(last + 3100ms, loss, desktop);
    require(cc.decision().signal == CongestionSignal::LossCongestion && cc.decision().state == State::Drain,
        "Application-limited traffic still reacts to real congestion loss");
    std::cout << "EjyCC desktop: 600 s, 300 transient delays, motion restored >=40 Mbps, loss still drains\n";
}

void interruptedDelayTrend()
{
    // The transport omits transitions between burst and ordinary packets. Also test explicit burst groups.
    for (bool explicitBurst : {false, true}) {
        for (bool light : {false, true}) {
            const double rate = light ? 10 * mbps : 500'000;
            EjyCc cc({.userCapBps = rate, .initialBps = rate, .targetFps = 90});
            const Traffic traffic{.sentBps = 432'000, .appLimited = light};
            std::vector<PacketGroup> groups;
            Time last{};
            for (int frame = 1; frame <= 180; ++frame) {
                const auto delay = frame == 90 ? 10ms : 0ms;
                const auto at = frame * 11111us + delay;
                if (frame == 91)
                    require(cc.burstBudget(false, 1200, 600).burstCapBytes > 0, "One larger frame qualifies for burst");
                if (explicitBurst || (frame != 91 && frame != 92))
                    groups.push_back({at, 11111us, at - last, frame == 91});
                last = at;
                if (frame % 2) continue;
                auto feedback = sample(traffic.sentBps, 4ms + delay);
                feedback.groups = groups;
                cc.onFeedback(at, feedback, traffic);
                groups.clear();
                require(cc.decision().currentBps == rate && cc.decision().signal == CongestionSignal::None,
                    "A late ordinary packet followed by a burst must not manufacture a persistent delay");
            }
        }
    }

    EjyCc cc({.userCapBps = 6 * mbps});
    Time now{};
    const auto feed = [&](Time sent, Time received) {
        now += received;
        const PacketGroup group{now, sent, received, false};
        auto feedback = sample(6 * mbps, 5ms);
        feedback.groups = std::span(&group, 1);
        cc.onFeedback(now, feedback, sending(cc));
    };
    for (int i = 0; i < 60; ++i) feed(5ms, 5ms);
    feed(5ms, 20ms);
    feed(1s, 1s);
    for (int i = 0; i < 30; ++i) feed(5ms, 5ms);
    require(cc.decision().currentBps == 6 * mbps, "An idle interval breaks the earlier delay history");
    for (int i = 0; i < 25 && cc.decision().state != State::Drain; ++i) feed(5ms, 20ms);
    require(cc.decision().signal == CongestionSignal::DelayOveruse,
        "A new continuous delay trend still cuts an active stream without waiting for loss");
    std::cout << "EjyCC delay: no false burst cuts, fresh positive slope detected\n";
}

void recoveryAfterQueue()
{
    for (const auto fps : {30u, 60u, 90u}) {
        for (const auto utilization : {1.0, 0.80}) {
            EjyCc cc({.userCapBps = 529'280, .pathMtu = 1440, .targetFps = fps});
            Time now{};
            cc.onFeedback(now, sample(496'000, 1ms, 20ms), sending(cc));
            cc.updateConfig(30 * mbps, fps, now);
            while (now < 500ms && cc.decision().state != State::Drain)
                cc.onFeedback(now += 20ms, sample(496'000, 50ms, 20ms), sending(cc));
            while (now < 1s && cc.decision().state == State::Drain)
                cc.onFeedback(now += 20ms, sample(396'960, 5ms, 20ms), sending(cc));
            require(cc.decision().state == State::Cruise && near(cc.decision().currentBps, 396'960)
                && near(cc.decision().burstCeilingBps, 496'000), "Retain the burst reference after real queue overload");
            const auto start = now;
            Time reachedTen{};
            while (now - start < 15s && cc.decision().currentBps < 30 * mbps) {
                const auto before = cc.decision();
                const auto sent = utilization * before.pacingBps;
                cc.onFeedback(now += 20ms, sample(sent, 5ms, 20ms), {.sentBps = sent, .appLimited = false});
                const auto after = cc.decision();
                require(after.pacingBps <= 30 * mbps && after.encoderBps <= 30 * mbps && !after.policerDetected,
                    "Clean recovery respects the configured limit");
                if (after.currentBps >= 10 * mbps && !reachedTen.count()) reachedTen = now - start;
            }
            std::cout << "EjyCC queue recovery: " << fps << " FPS, " << utilization * 100 << "% supply, 10 Mbps in "
                      << reachedTen / 1ms << " ms, " << cc.decision().currentBps / mbps << " Mbps after "
                      << (now - start) / 1ms << " ms\n";
            const auto burst = cc.burstBudget(true, 250 * 1024, 1024);
            require(near(cc.decision().burstCeilingBps, 496'000) && near(burst.peakBps, 1.35 * cc.decision().currentBps),
                "Recovery retains the large-frame peak limit");
            require(reachedTen > 0us && reachedTen <= 10s && cc.decision().currentBps == 30 * mbps,
                "A clean path recovers from 397 kbps to 10 Mbps within ten seconds");
        }
    }
}

void idleBurstAndPacingRecovery()
{
    constexpr double base = 726'366;
    const Traffic light{.sentBps = 100'000, .appLimited = true};
    const Traffic burst{.sentBps = 613'040, .appLimited = false};
    EjyCc cc({.userCapBps = base, .targetFps = 90});
    cc.updateConfig(30 * mbps, 90, 0us);
    const auto feed = [&](Time now, const Traffic& traffic) {
        cc.onFeedback(now, sample(traffic.sentBps, 6ms, 10ms), traffic);
    };
    for (auto now = 0ms; now <= 6s; now += 10ms)
        feed(now, now == 2500ms || now == 2510ms ? burst : light);
    const double saved = base * 1.5 * 1.5 * 1.5 * 1.5;
    require(near(cc.decision().wireTargetBps, saved), "Two large frames cannot restart the three-second idle wait");
    for (auto now = 6010ms; now <= 6090ms; now += 10ms) feed(now, burst);
    require(cc.decision().state == State::Probe && near(cc.decision().pacingBps, base * 1.12)
        && near(cc.decision().wireTargetBps, saved), "Probe pacing stays bounded while the idle budget is retained");
    feed(6100ms, light);
    require(cc.decision().state == State::Cruise && near(cc.decision().wireTargetBps, saved)
        && near(cc.decision().currentBps, base), "A clean short probe restores the idle budget without claiming capacity");
    for (auto now = 6110ms; now <= 7s; now += 10ms) feed(now, light);
    require(near(cc.decision().wireTargetBps, 1.5 * saved), "Idle growth resumes on the original schedule");
    for (auto now = 7010ms; now <= 7400ms; now += 10ms) feed(now, burst);
    require(near(cc.decision().wireTargetBps, 1.5 * saved), "Sustained motion keeps the restored budget");
    for (auto now = 7410ms; now < 10410ms; now += 10ms) feed(now, light);
    require(near(cc.decision().wireTargetBps, 1.5 * saved), "Sustained motion restarts the idle growth wait");
    feed(10410ms, light);
    require(near(cc.decision().wireTargetBps, 2.25 * saved), "Fresh idle time grows the retained budget");

    EjyCc recovery({.userCapBps = 2 * mbps, .targetFps = 90});
    for (auto now = 0ms; now <= 500ms; now += 20ms)
        recovery.onFeedback(now, sample(2 * mbps, 6ms, 20ms), sending(recovery));
    recovery.updateConfig(30 * mbps, 90, 500ms);
    for (auto now = 510ms; now <= 1800ms; now += 10ms) recovery.tick(now, sending(recovery));
    const auto reduced = recovery.decision().currentBps;
    require(reduced < mbps, "Reproduce the low pacing rate after repeated timeouts");
    for (auto now = 1810ms; now <= 6s; now += 10ms)
        recovery.tick(now, {.appLimited = true, .awaitingAck = false});
    require(near(recovery.decision().currentBps, reduced), "Silence alone cannot restore sustained pacing");
    for (auto now = 6100ms; now <= 16s; now += 100ms) {
        const auto before = recovery.decision().currentBps;
        recovery.onFeedback(now, sample(light.sentBps, 6ms, 100ms), light);
        const auto after = recovery.decision().currentBps;
        require(after <= 1.25 * before + 1 && after <= 2 * mbps, "Clean recovery is gradual and bounded by past delivery");
        if (now < 9100ms) require(near(after, reduced), "Wait for three seconds of fresh ACKs");
        if (now == 9100ms) require(near(after, 1.25 * reduced), "Low traffic can restore sustained pacing");
    }
    require(near(recovery.decision().currentBps, 2 * mbps), "Return to the earlier confirmed rate");
    // A single lost packet interrupts recovery even though it does not cause a congestion cut.
    for (auto now = 16010ms; now <= 17s; now += 10ms) recovery.tick(now, sending(recovery));
    const auto cut = recovery.decision().currentBps;
    require(cut < 2 * mbps, "A new timeout still cuts the recovered rate");
    for (auto now = 17100ms; now <= 20s; now += 100ms)
        recovery.onFeedback(now, sample(light.sentBps, 6ms, 100ms), light);
    auto lost = sample(light.sentBps, 6ms, 100ms);
    lost.lostPackets = lost.maxLossRun = 1;
    recovery.onFeedback(20100ms, lost, light);
    for (auto now = 20200ms; now <= 23s; now += 100ms)
        recovery.onFeedback(now, sample(light.sentBps, 6ms, 100ms), light);
    require(near(recovery.decision().currentBps, cut), "A single loss restarts clean pacing recovery");
    recovery.updateConfig(cut, 90, 23s);
    recovery.updateConfig(30 * mbps, 90, 23s);
    for (auto now = 23100ms; now <= 28s; now += 100ms)
        recovery.onFeedback(now, sample(light.sentBps, 6ms, 100ms), light);
    require(near(recovery.decision().currentBps, cut), "Raising a cap cannot revive discarded pacing history");
    std::cout << "EjyCC idle burst and pacing recovery:" << reduced << " -> 2000000 bps passed.\n";
}

void idleBudgetRecovery()
{
    constexpr double base = 800'000;
    const Traffic light{.sentBps = 200'000, .appLimited = true};
    const Traffic silent{.appLimited = true, .awaitingAck = false};
    for (const bool quiet : {false, true}) {
        EjyCc cc({.userCapBps = base, .pathMtu = 1360});
        cc.updateConfig(8 * mbps, 60, 0us);
        constexpr std::array<double, 9> targets{base, base, base, 1'200'000, 1'800'000,
            2'700'000, 4'050'000, 6'075'000, 8'000'000};
        for (auto now = 0ms; now <= 9s; now += 25ms) {
            if (quiet) cc.tick(now, silent);
            else cc.onFeedback(now, sample(light.sentBps, 25ms), light);
            const auto d = cc.decision();
            const double expected = targets[std::min<std::size_t>(now / 1s, targets.size() - 1)];
            require(d.state == State::Cruise && d.signal == CongestionSignal::None
                && near(d.currentBps, base) && near(d.pacingBps, base) && d.burstCeilingBps == 0,
                "An unconfirmed idle budget cannot increase sustained pacing or alter burst limits");
            require(near(d.wireTargetBps, expected) && near(d.encoderBps, expected * 1296 / 1360),
                "EjyCC idle budget grows 50 percent after three clean seconds, then once a second up to the cap");
        }
        const auto idle = cc.decision();
        cc.tick(9010ms, sending(cc));
        require(near(cc.decision().wireTargetBps, idle.wireTargetBps) && near(cc.decision().pacingBps, base),
            "Brief motion preserves the idle budget but cannot directly increase pacing");
        for (auto now = 9020ms; now <= 13s; now += 10ms) {
            const auto before = cc.decision();
            cc.onFeedback(now, sample(before.pacingBps, 25ms, 10ms), sending(cc));
            const auto after = cc.decision();
            require(near(after.wireTargetBps, idle.wireTargetBps) && near(after.encoderBps, idle.encoderBps),
                "Clean motion preserves the entire idle budget throughout pacing recovery");
            if (after.currentBps > before.currentBps)
                require(before.state == State::Probe && near(after.currentBps, before.pacingBps),
                    "Only a delivered trial confirms more capacity after idle");
        }
        require(near(cc.decision().currentBps, 8 * mbps), "Motion completes ordinary recovery to the cap");
        std::cout << "EjyCC idle budget: " << (quiet ? "silent" : "200 kbps") << ", "
                  << idle.wireTargetBps / mbps << " Mbps target, " << idle.encoderBps / mbps
                  << " Mbps encoder, " << idle.pacingBps / mbps << " Mbps pacing, verified 8 Mbps on motion\n";
    }
}

void gameAfterIdle()
{
    EjyCc cc({.userCapBps = 12 * mbps, .initialBps = 12 * mbps, .pathMtu = 1440, .targetFps = 90});
    cc.updateConfig(30 * mbps, 90, 0us);
    require(cc.reserveWireRate(230'400), "Reserve standard audio during the idle transition");
    for (auto now = 0ms; now <= 5s; now += 20ms)
        cc.onFeedback(now, sample(40'000, 5ms, 20ms), {.sentBps = 40'000, .appLimited = true});
    const auto restored = cc.decision();
    require(near(restored.wireTargetBps, 29'769'600) && near(restored.encoderBps, 29'769'600.0 * 1376 / 1440),
        "A quiet 30 Mbps desktop restores the video budget after audio and packet overhead");

    const Traffic game{.sentBps = 10 * mbps, .pending = 4ms, .appLimited = false};
    for (auto now = 5020ms; now <= 7s; now += 20ms) {
        cc.onFeedback(now, sample(game.sentBps, 6ms, 20ms), game);
        const auto rate = cc.decision();
        require(near(rate.encoderBps, restored.encoderBps) && near(rate.currentBps, restored.currentBps),
            "Continuous motion with prompt ACKs retains the encoder budget without inventing capacity");
    }
    auto peak = game;
    peak.pending = 20ms;
    for (auto now = 7020ms; now <= 7500ms; now += 20ms) {
        cc.onFeedback(now, sample(game.sentBps, 6ms, 20ms), peak);
        cc.tick(now + 10ms, game);
    }
    require(near(cc.decision().encoderBps, restored.encoderBps),
        "ACKs coinciding with frame peaks do not imply continuous backlog");
    auto loss = sample(game.sentBps, 6ms, 20ms);
    loss.lostPackets = loss.maxLossRun = 4;
    cc.onFeedback(7520ms, loss, game);
    require(cc.decision().signal == CongestionSignal::LossCongestion
        && cc.decision().wireTargetBps < restored.currentBps, "Congestion still revokes the game budget");
}

void idleBudgetInterruptions()
{
    constexpr double base = 800'000;
    const Traffic light{.sentBps = 200'000, .appLimited = true};
    const Traffic silent{.appLimited = true, .awaitingAck = false};
    const auto warm = [&](EjyCc& cc) {
        cc.updateConfig(8 * mbps, 60, 0us);
        for (auto now = 0ms; now <= 3s; now += 25ms)
            cc.onFeedback(now, sample(light.sentBps, 25ms), light);
        require(near(cc.decision().wireTargetBps, 1.5 * base), "Start with a provisional idle budget");
    };

    EjyCc loss({.userCapBps = base});
    warm(loss);
    auto report = sample(light.sentBps, 25ms);
    report.lostPackets = report.maxLossRun = 1;
    loss.onFeedback(3025ms, report, light);
    require(near(loss.decision().wireTargetBps, 1.5 * base) && loss.decision().signal == CongestionSignal::None,
        "One lost packet cannot revoke the restored wire budget");
    for (auto now = 3050ms; now < 6050ms; now += 25ms) {
        loss.onFeedback(now, sample(light.sentBps, 25ms), light);
        require(near(loss.decision().wireTargetBps, 1.5 * base), "Restart the three-second wait after loss");
    }
    loss.onFeedback(6050ms, sample(light.sentBps, 25ms), light);
    require(near(loss.decision().wireTargetBps, 2.25 * base), "Clean traffic increases the retained budget");
    report.lostPackets = report.maxLossRun = 4;
    loss.onFeedback(6075ms, report, light);
    require(loss.decision().state == State::Drain && near(loss.decision().currentBps, 0.70 * base)
        && near(loss.decision().wireTargetBps, 0.80 * 0.70 * base),
        "Real congestion cuts the sustained rate, never the provisional target");

    EjyCc queued({.userCapBps = base});
    warm(queued);
    queued.onFeedback(3025ms, sample(light.sentBps, 97ms), light);
    require(queued.decision().queueDelay == 9ms && near(queued.decision().wireTargetBps, 1.5 * base),
        "One RTT spike without overload preserves the restored budget");

    // Sending one 1000-byte frame at 400 kbps alone accounts for 20 ms of local work.
    EjyCc sparse({.userCapBps = 400'000});
    sparse.updateConfig(8 * mbps, 60, 0us);
    const Traffic tiny{.sentBps = 80'000, .appLimited = true, .awaitingAck = false};
    for (auto now = 0ms; now <= 3s; now += 100ms) {
        sparse.onFeedback(now, sample(tiny.sentBps, 25ms, 100ms), tiny);
        if (now < 3s) sparse.tick(now + 50ms, {.sentBps = tiny.sentBps, .pending = 20ms, .appLimited = false});
    }
    require(near(sparse.decision().wireTargetBps, 600'000),
        "Short local frame transmissions cannot prevent idle recovery on a clean path");
    for (auto now = 3010ms; now <= 3500ms; now += 10ms)
        sparse.onFeedback(now, sample(tiny.sentBps, 25ms), {.sentBps = tiny.sentBps, .pending = 20ms, .appLimited = false});
    require(near(sparse.decision().wireTargetBps, 400'000), "Persistent local backlog cancels idle recovery");

    EjyCc waiting({.userCapBps = base});
    warm(waiting);
    waiting.tick(3120ms, light);
    require(near(waiting.decision().wireTargetBps, base), "Missing ACKs revoke the idle budget at timeout");
    for (auto now = 3150ms; now < 8s; now += 25ms)
        waiting.onFeedback(now, {.receivedPackets = 10}, light);
    require(near(waiting.decision().wireTargetBps, base), "Old packet counts cannot prove delivery progress");

    EjyCc paused({.userCapBps = base});
    warm(paused);
    auto stopped = silent;
    stopped.videoPaused = true;
    for (auto now = 3025ms; now <= 8s; now += 25ms) paused.tick(now, stopped);
    require(near(paused.decision().wireTargetBps, base), "Explicit video pause cannot accumulate idle increases");
    paused.tick(8025ms, silent);
    paused.tick(11025ms, silent);
    paused.updateConfig(900'000, 60, 11025ms);
    require(paused.decision().wireTargetBps <= 900'000, "A cap cut immediately bounds the idle target");

    EjyCc quota({.userCapBps = base});
    warm(quota);
    report.lostPackets = report.maxLossRun = 8;
    quota.onFeedback(3025ms, report, light);
    for (auto now = 3050ms; now <= 12s; now += 25ms)
        quota.onFeedback(now, sample(50'000, 25ms), {.sentBps = 50'000, .appLimited = true});
    const auto locked = quota.decision();
    require(locked.policerDetected && locked.state == State::Cruise && near(locked.wireTargetBps, locked.currentBps),
        "A detected policer never enters ordinary idle recovery");

    EjyCc startup({.userCapBps = 30 * mbps, .initialBps = 12 * mbps});
    for (auto now = 0ms; now <= 5s; now += 25ms) startup.tick(now, silent);
    require(startup.decision().state == State::Startup && near(startup.decision().currentBps, 12 * mbps)
        && near(startup.decision().wireTargetBps, 30 * mbps), "A quiet startup can restore the full encoder budget");
    std::cout << "EjyCC idle recovery: loss, queue, stale ACK, pause, cap change, policer and startup passed\n";
}

void limitedDeliveryCannotReopenCapacity()
{
    for (int pattern : {0, 1, 2}) {
        EjyCc cc({.userCapBps = 2 * mbps, .targetFps = 60});
        cc.updateConfig(30 * mbps, 60, 0us);
        auto loss = sample(1 * mbps, 5ms, 20ms);
        loss.lostPackets = loss.maxLossRun = 4;
        cc.onFeedback(0us, loss, sending(cc));
        const auto initial = cc.decision();
        for (auto now = 100ms; now <= 60s; now += 100ms)
            cc.onFeedback(now, sample(80'000, 5ms), {.sentBps = 80'000, .appLimited = true});
        const auto idle = cc.decision();
        require(near(initial.currentBps, 800'000) && near(idle.wireTargetBps, 30 * mbps)
            && idle.burstCeilingBps == initial.burstCeilingBps && idle.currentBps == initial.currentBps,
            "Idle recovery after real loss restores the budget without changing pacing or the burst reference");
        unsigned probes = 0;
        for (auto now = 60020ms; now <= 75s; now += 20ms) {
            const auto before = cc.decision();
            const bool probing = before.state == State::Probe;
            const bool peak = pattern != 0 && probing && now % 160ms == 0ms;
            const auto sent = 0.8 * initial.currentBps;
            // A missing delivery sample is distinct from a feedback timeout.
            const auto delivered = peak ? 20 * mbps : (pattern == 2 && probing ? 0.0 : sent);
            cc.onFeedback(now, sample(delivered, 5ms, 20ms), {.sentBps = sent, .appLimited = false});
            if (before.state == State::Cruise && cc.decision().state == State::Probe) ++probes;
        }
        require(near(cc.decision().wireTargetBps, idle.wireTargetBps),
            "Inconclusive probes with stable queues retain the 30 Mbps budget");
        require(probes > 0 && near(cc.decision().currentBps, initial.currentBps)
            && near(cc.decision().burstCeilingBps, initial.burstCeilingBps),
            "Flat supply and isolated delivery peaks cannot masquerade as sustained path growth");
    }
}

void intermittentMotion()
{
    EjyCc cc({.userCapBps = 2 * mbps, .targetFps = 60});
    cc.updateConfig(10 * mbps, 60, 0us);
    auto loss = sample(1.0 * mbps, 5ms, 20ms);
    loss.lostPackets = loss.maxLossRun = 4;
    cc.onFeedback(0us, loss, sending(cc));
    const auto reduced = cc.decision().currentBps;
    // Every 700 ms one short window underfills, while the half-second mean stays high.
    for (auto now = 20ms; now <= 8s && cc.decision().currentBps < 5 * mbps; now += 20ms) {
        const auto before = cc.decision();
        const bool trough = now % 700ms == 0ms;
        const double sent = (trough ? 0.3 : 0.9) * before.pacingBps;
        cc.onFeedback(now, sample(sent, 5ms, 20ms),
            {.sentBps = sent, .sustainedSentBps = 0.85 * before.currentBps, .appLimited = trough});
        if (trough) require(cc.decision().state != State::Probe, "Do not probe into an underfilled interval");
    }
    require(cc.decision().currentBps >= 5 * mbps, "Brief troughs cannot reset recovery indefinitely");

    EjyCc idle({.userCapBps = 2 * mbps});
    idle.updateConfig(10 * mbps, 60, 0us);
    idle.onFeedback(0us, loss, sending(idle));
    for (auto now = 20ms; now <= 5s; now += 20ms) {
        const bool quiet = now % 160ms < 120ms;
        const double sent = (quiet ? 0.3 : 0.9) * reduced;
        idle.onFeedback(now, sample(sent, 5ms, 20ms),
            {.sentBps = sent, .sustainedSentBps = 0.75 * reduced, .appLimited = quiet});
        require(idle.decision().state != State::Probe && idle.decision().currentBps == reduced,
            "Persistent underfill resets the saturation timer despite the older half-second window");
    }
    std::cout << "EjyCC intermittent demand: 20 ms troughs recovered to "
              << cc.decision().currentBps / mbps << " Mbps, 120 ms troughs held\n";
}

void extendedSilenceAndCapChange()
{
    EjyCc cc({.userCapBps = 2 * mbps});
    cc.onFeedback(0us, sample(2 * mbps, 5ms), sending(cc));
    for (auto now = 10ms; now <= 8s; now += 10ms) cc.tick(now, sending(cc));
    require(cc.decision().currentBps >= 100'000 && cc.decision().pacingBps >= 100'000,
        "Repeated feedback timeouts cannot shrink pacing below the encoder floor");
    Time now = 8s;
    while (now < 14s && cc.decision().state != State::Probe) {
        const auto traffic = sending(cc);
        cc.onFeedback(now += 20ms, sample(traffic.sentBps, 5ms, 20ms), traffic);
    }
    require(cc.decision().state == State::Probe, "A long feedback blackout still permits fresh probes");
    cc.updateConfig(1 * mbps, 90, now);
    while (now < 18s && cc.decision().currentBps < 1 * mbps) {
        const auto traffic = sending(cc);
        cc.onFeedback(now += 20ms, sample(traffic.sentBps, 5ms, 20ms), traffic);
        require(cc.decision().pacingBps <= 1 * mbps, "In-flight probes obey the reduced cap");
    }
    require(cc.decision().currentBps == 1 * mbps, "The blackout does not prevent subsequent recovery");

    cc.updateConfig(30 * mbps, 60, now);
    while (now < 19s && cc.decision().state != State::Probe)
        cc.onFeedback(now += 20ms, sample(1 * mbps, 5ms), sending(cc));
    require(cc.decision().state == State::Probe, "Enter an upward probe before applying a smaller cap");
    cc.updateConfig(700'000, 30, now);
    const auto reduced = cc.decision();
    require(reduced.state == State::Cruise && reduced.currentBps == 700'000
        && reduced.pacingBps == 700'000 && reduced.encoderBps < 700'000,
        "A cap below the current rate cancels the old probe immediately");
}

void laggedHighFpsProbeRecovery()
{
    EjyCc cc({.userCapBps = 529'280, .pathMtu = 1440, .targetFps = 90});
    Time now{};
    cc.onFeedback(0us, sample(496'000, 1ms, 20ms), sending(cc));
    cc.updateConfig(30 * mbps, 90, 0us);
    while (now < 500ms && cc.decision().state != State::Drain)
        cc.onFeedback(now += 20ms, sample(496'000, 50ms, 20ms), sending(cc));
    while (now < 1s && cc.decision().state == State::Drain)
        cc.onFeedback(now += 20ms, sample(396'960, 5ms, 20ms), sending(cc));
    const auto start = now;
    std::deque<std::pair<Time, double>> inFlight;
    const auto wireOut = [](const RateDecision& d) {
        return std::min(d.pacingBps, d.encoderBps / (1.0 - 64.0 / 1440.0) * 0.80);
    };
    inFlight.emplace_back(now, wireOut(cc.decision()));
    Time reachedTen{};
    for (now += 10ms; now - start <= 10s && cc.decision().currentBps < 30 * mbps; now += 10ms) {
        const auto before = cc.decision();
        const double sent = wireOut(before);
        inFlight.emplace_back(now, sent);
        while (inFlight.size() > 1 && inFlight[1].first <= now - 45ms) inFlight.pop_front();
        double sum = 0;
        int count = 0;
        for (auto it = inFlight.rbegin(); it != inFlight.rend() && now - it->first <= 200ms; ++it) {
            sum += it->second;
            ++count;
        }
        const double sent200 = sum / count;
        const Traffic traffic{.sentBps = sent200, .sustainedSentBps = sent200, .appLimited = sent200 < 0.60 * before.currentBps};
        if ((now - start) % 20ms == 0ms) cc.onFeedback(now, sample(inFlight.front().second, 4ms, 20ms), traffic);
        else cc.tick(now, traffic);
        if (!reachedTen.count() && cc.decision().currentBps >= 10 * mbps) reachedTen = now - start;
    }
    require(reachedTen > 0us && reachedTen <= 8s && cc.decision().currentBps == 30 * mbps,
        "90 FPS probe warmup absorbs 45 ms pipeline lag and still reaches 30 Mbps at 80 percent encoder fill");

    EjyCc nearCap({.userCapBps = 29 * mbps, .initialBps = 12 * mbps, .targetFps = 60});
    Time t{};
    while (nearCap.decision().state == State::Startup || nearCap.decision().currentBps < 29 * mbps) {
        t += 25ms;
        const auto d = nearCap.decision();
        nearCap.onFeedback(t, sample(d.pacingBps, 5ms, 25ms), sending(nearCap));
    }
    nearCap.updateConfig(30 * mbps, 60, t);
    for (int i = 0; i < 60 && nearCap.decision().currentBps < 30 * mbps; ++i) {
        const double sent = 0.80 * nearCap.decision().pacingBps;
        nearCap.onFeedback(t += 20ms, sample(sent, 5ms, 20ms), {.sentBps = sent, .sustainedSentBps = sent, .appLimited = false});
    }
    require(nearCap.decision().currentBps == 30 * mbps,
        "Cap-clamped probes accept proportional 80 percent follower growth up to the configured cap");
}

void congestionDuringOrdinaryBackoff()
{
    EjyCc cc({.userCapBps = 4 * mbps, .targetFps = 60});
    cc.updateConfig(8 * mbps, 60, 0us);
    const auto feed = [&](Time now, unsigned lost) {
        auto feedback = sample(cc.decision().pacingBps, 25ms);
        feedback.lostPackets = feedback.maxLossRun = lost;
        cc.onFeedback(now, feedback, sending(cc));
    };
    for (auto now = 0ms; now <= 100ms; now += 25ms) feed(now, 0);
    require(cc.decision().state == State::Probe, "Start a trial before the first congestion event");
    feed(125ms, 1);
    feed(225ms, 4);
    const auto cut = cc.decision();
    require(cut.state == State::Drain && near(cut.currentBps, 2.8 * mbps) && cut.probeBackoffRemaining == 400ms,
        "A rejected trial cannot delay a real congestion cut or double-count a cruise loss");
    for (auto now = 250ms; now <= 625ms; now += 25ms) feed(now, 0);
    require(cc.decision().state == State::Probe, "Resume after the remainder of the original wait");
    feed(650ms, 4);
    require(cc.decision().state == State::Cruise && cc.decision().probeBackoffRemaining == 1s
        && near(cc.decision().currentBps, cut.currentBps), "Loss cooldown keeps the rate, but rejects the probe once");
    for (auto now = 675ms; now <= 1650ms; now += 25ms) feed(now, 0);
    require(cc.decision().state == State::Probe, "Retry the rejected probe after one second");
    feed(1675ms, 4);
    require(cc.decision().state == State::Drain && cc.decision().probeBackoffRemaining == 2s
        && near(cc.decision().currentBps, 0.92 * cut.currentBps), "A formal probe cut also advances backoff once");
}

void probeDipAndSawtoothSupply()
{
    EjyCc cc({.userCapBps = 4 * mbps, .initialBps = 4 * mbps, .targetFps = 60});
    cc.onFeedback(0us, sample(4 * mbps, 5ms, 20ms), {.sentBps = 4 * mbps, .sustainedSentBps = 4 * mbps, .appLimited = false});
    cc.updateConfig(50 * mbps, 60, 0us);
    Time now{};
    const auto fullStep = [&] {
        now += 20ms;
        const auto d = cc.decision();
        cc.onFeedback(now, sample(d.pacingBps, 5ms, 20ms),
                      {.sentBps = d.pacingBps, .sustainedSentBps = d.pacingBps, .appLimited = false});
    };
    for (int done = 0; done < 2;) {
        const auto before = cc.decision();
        fullStep();
        if (before.state == State::Probe && cc.decision().state == State::Cruise) ++done;
    }
    while (cc.decision().state != State::Probe) fullStep();
    require(near(cc.decision().pacingBps, 1.30 * cc.decision().currentBps), "Reach 1.30x open-headroom probe");
    // A 40 ms (two-tick) trough aborts the probe and spans one Cruise tick without resetting cleanProbes.
    for (int k = 0; k < 2; ++k) {
        now += 20ms;
        const auto d = cc.decision();
        cc.onFeedback(now, sample(0.30 * d.currentBps, 5ms, 20ms),
                      {.sentBps = 0.30 * d.currentBps, .sustainedSentBps = 0.85 * d.currentBps, .appLimited = true});
    }
    while (cc.decision().state != State::Probe) fullStep();
    require(near(cc.decision().pacingBps, 1.30 * cc.decision().currentBps),
        "A 40 ms trough across probe abort preserves validated cleanProbes");

    EjyCc saw({.userCapBps = 2 * mbps, .targetFps = 60});
    saw.updateConfig(20 * mbps, 60, 0us);
    auto loss = sample(1 * mbps, 5ms, 20ms);
    loss.lostPackets = loss.maxLossRun = 4;
    saw.onFeedback(0us, loss, sending(saw));
    Time t{};
    while (saw.decision().state == State::Drain)
        saw.onFeedback(t += 20ms, sample(saw.decision().currentBps, 5ms, 20ms), sending(saw));
    while (saw.decision().state != State::Probe) {
        const auto d = saw.decision();
        saw.onFeedback(t += 20ms, sample(0.80 * d.currentBps, 5ms, 20ms),
                       {.sentBps = 0.50 * d.currentBps, .sustainedSentBps = 0.80 * d.currentBps, .appLimited = false});
    }
    const auto probe = saw.decision();
    while (saw.decision().state == State::Probe) {
        const double deliv = 0.80 * probe.pacingBps;
        saw.onFeedback(t += 20ms, sample(deliv, 5ms, 20ms), {.sentBps = deliv, .sustainedSentBps = deliv, .appLimited = false});
    }
    require(near(saw.decision().currentBps, probe.pacingBps),
        "Sawtooth entry uses the same effective send rate baseline for follower probe acceptance");
}

void trendlineTailGroupsAndBriefDip()
{
    const auto detect = [](int tailMode, int burstStep) {
        EjyCc cc({.userCapBps = 6 * mbps});
        Time t{};
        for (int i = 0; i < 20; ++i) {
            t += 10ms;
            const PacketGroup g{t, 10ms, 10ms, false};
            auto fb = sample(6 * mbps, 5ms, 10ms);
            fb.groups = std::span(&g, 1);
            cc.onFeedback(t, fb, {.sentBps = 6 * mbps, .appLimited = false});
        }
        int triggerStep = -1;
        for (int i = 0; i < 30 && cc.decision().state != State::Drain; ++i) {
            t += 13ms;
            std::vector<PacketGroup> gs{{t, 10ms, 13ms, false}};
            if (tailMode == 1) gs.push_back({t, 10ms, 10ms, false});
            else if (tailMode == 2 && i == burstStep) gs.push_back({t + 5ms, 5ms, 5ms, true});
            auto fb = sample(6 * mbps, 5ms, 13ms);
            fb.groups = gs;
            cc.onFeedback(t, fb, {.sentBps = 6 * mbps, .appLimited = false});
            if (cc.decision().signal == CongestionSignal::DelayOveruse) triggerStep = i;
        }
        return triggerStep;
    };
    const int baseStep = detect(0, -1);
    require(baseStep >= 0 && detect(1, -1) == baseStep && detect(2, baseStep) == baseStep,
        "A trailing duplicate or burst group cannot mask a DelayOveruse triggered earlier in the same feedback");

    EjyCc dip({.userCapBps = 6 * mbps});
    Time t{};
    bool drained = false;
    for (int i = 1; i <= 80 && !drained; ++i) {
        t += 13ms;
        const PacketGroup g{t, 10ms, 13ms, false};
        const bool brief = i % 15 == 0;
        auto fb = sample(brief ? 2 * mbps : 6 * mbps, 5ms, 13ms);
        fb.groups = std::span(&g, 1);
        dip.onFeedback(t, fb, {.sentBps = brief ? 2 * mbps : 6 * mbps,
                               .sustainedSentBps = 5.5 * mbps, .appLimited = brief});
        drained = dip.decision().signal == CongestionSignal::DelayOveruse;
    }
    require(drained, "A single-frame brief dip during sustained load does not blind delay overuse detection");
}

void jitteryTunnelWithPolicer()
{
    // Reproduces the 2026-12-14 COE tunnel (MTU 1420, 27 ms minRTT, 30-88 ms RTT jitter,
    // 9.8 Mbps policer, idle-to-active transitions, 175-210 ms jittered feedback gaps,
    // and deep blackout recovery with DRS lowest-tier slowdown + 80% follower supply).
    constexpr double quota = 9.8 * mbps;
    EjyCc cc({.userCapBps = 14 * mbps, .initialBps = 8 * mbps, .pathMtu = 1420, .targetFps = 60});
    Time now{};
    const auto tunnelRtt = [](int step) -> Time {
        constexpr std::array<int, 24> pattern{
            27, 34, 38, 46, 31, 58, 76, 33, 36, 44, 86, 32,
            29, 39, 52, 68, 35, 31, 49, 72, 34, 37, 61, 28};
        return std::chrono::milliseconds(pattern[static_cast<std::size_t>(step) % pattern.size()]);
    };

    // Establish the 9.8 Mbps policer during the initial calmer phase (minRtt 27 ms, srtt ~35 ms,
    // priorQueue < 10 ms, matching 11:15:18/35 in the real log) before heavy jitter starts.
    int step = 0;
    cc.onFeedback(now, sample(8 * mbps, 27ms, 20ms), sending(cc));
    for (int i = 0; i < 20; ++i) {
        now += 20ms;
        const auto traffic = sending(cc);
        cc.onFeedback(now, sample(std::min(quota, traffic.sentBps), 35ms, 20ms), traffic);
    }
    auto burstLoss = sample(quota, 36ms, 20ms);
    burstLoss.lostPackets = burstLoss.maxLossRun = 8;
    now += 20ms;
    cc.onFeedback(now, burstLoss, {.sentBps = 11.6 * mbps, .sustainedSentBps = 10.5 * mbps, .appLimited = false});
    const auto detected = cc.decision();
    require(detected.policerDetected && detected.policerCeilingBps >= 9.0 * mbps
        && detected.policerCeilingBps <= 10.0 * mbps,
        "Jittery tunnel learns the 9.8 Mbps policer ceiling");
    // Drop once below quota (matching 11:15:35 recalibration to ~7.5 Mbps) before starting heavy jitter.
    if (detected.currentBps > 0.85 * quota) {
        for (int i = 0; i < 49; ++i) {
            now += 20ms;
            cc.onFeedback(now, sample(quota, 35ms, 20ms), {.sentBps = quota, .appLimited = false});
        }
        now += 20ms;
        cc.onFeedback(now, burstLoss, {.sentBps = quota, .sustainedSentBps = quota, .appLimited = false});
    }
    require(cc.decision().currentBps <= 0.85 * quota,
        "Start heavy jitter phase cruising below the 9.8 Mbps policer quota");
    while (cc.decision().state == State::Drain) {
        now += 20ms;
        const auto traffic = sending(cc);
        cc.onFeedback(now, sample(traffic.sentBps, tunnelRtt(step++), 20ms), traffic);
    }

    // Phase 1: 60 s alternating 5 s idle jitter (<= 220 kbps, RTT up to 88 ms) and 2 s active motion,
    // including 175 ms and 210 ms loss-free feedback gaps. Neither QueueOverload nor FeedbackTimeout
    // should snowball the rate down into DRS territory.
    const auto phase1Start = now;
    double phase1MinRate = cc.decision().currentBps;
    for (int cycle = 0; cycle < 8; ++cycle) {
        // 5 s static screen with strong unloaded tunnel RTT spikes (32..88 ms).
        for (int i = 0; i < 250; ++i) {
            now += 20ms;
            const auto rtt = (i % 15 >= 11 && i % 15 <= 13) ? 84ms : tunnelRtt(step++);
            cc.onFeedback(now, sample(200'000, rtt, 20ms),
                          {.sentBps = 200'000, .sustainedSentBps = 200'000, .appLimited = true});
            require(cc.decision().signal == CongestionSignal::None,
                "Unloaded tunnel jitter must not raise congestion signals");
        }
        // 2 s active motion immediately after idle high-RTT jitter.
        for (int i = 0; i < 100; ++i) {
            const auto d = cc.decision();
            const double sent = 0.85 * d.pacingBps;
            const Traffic active{.sentBps = sent, .sustainedSentBps = sent, .appLimited = false};
            // Inject 175 ms / 210 ms loss-free reverse feedback jitter gaps on cycles 2 and 5.
            if ((cycle == 2 && i == 25) || (cycle == 5 && i == 50)) {
                const auto gap = cycle == 2 ? 175ms : 210ms;
                for (auto t = 10ms; t < gap; t += 10ms) {
                    cc.tick(now + t, active);
                    require(cc.decision().signal == CongestionSignal::None,
                        "Loss-free tunnel feedback jitter up to 210 ms must not trigger FeedbackTimeout");
                }
                now += gap;
                cc.onFeedback(now, sample(std::min(quota, sent), 36ms, gap), active);
            } else {
                now += 20ms;
                auto fb = sample(std::min(quota, sent), tunnelRtt(step++), 20ms);
                if (sent > quota) fb.lostPackets = fb.maxLossRun = 8;
                cc.onFeedback(now, fb, active);
            }
            const auto after = cc.decision();
            require(after.signal != CongestionSignal::QueueOverload
                && after.signal != CongestionSignal::FeedbackTimeout,
                "Active motion after idle jitter must not snowball via QueueOverload or FeedbackTimeout");
            phase1MinRate = std::min(phase1MinRate, after.currentBps);
        }
    }
    require(phase1MinRate >= 6.0 * mbps && phase1MinRate <= quota && cc.decision().encoderBps >= 5.0 * mbps,
        "High-jitter 9.8 Mbps tunnel holds >= 6 Mbps across 60 s of idle/active jitter without DRS collapse");

    // Phase 2: A real blackout cuts the rate below 1.0 Mbps and engages DRS lowest-tier capture slowdown.
    // Recovery under jitter + 80% follower supply + brief 20 ms troughs must climb back cleanly without
    // exceeding the 9.8 Mbps policer quota.
    while (cc.decision().currentBps >= 1.0 * mbps) {
        now += 20ms;
        cc.tick(now, sending(cc));
    }
    const auto nominalInterval = cc.decision().captureInterval;
    // Sustain low rate at DRS lowest tier for >2 s so captureInterval extends toward 1.5x.
    for (int i = 0; i < 120; ++i) {
        now += 20ms;
        const auto d = cc.decision();
        const double sent = 0.45 * d.currentBps;
        cc.onFeedback(now, sample(sent, tunnelRtt(step++), 20ms),
                      {.sentBps = sent, .sustainedSentBps = sent, .appLimited = true, .drsAtLowestTier = true});
    }
    const auto slowedInterval = cc.decision().captureInterval;
    require(slowedInterval > nominalInterval && cc.decision().currentBps < 1.0 * mbps,
        "Verify DRS lowest-tier capture interval slowdown before recovery");

    const auto recoveryStart = now;
    bool probeEasedInterval = false;
    while (now - recoveryStart < 15s && cc.decision().currentBps < 6.5 * mbps) {
        now += 20ms;
        const auto before = cc.decision();
        const bool trough = (now - recoveryStart) % 700ms == 0ms;
        const double sent = trough ? 0.30 * before.currentBps : std::min(quota, 0.80 * before.pacingBps);
        const double sustained = std::min(quota, 0.80 * before.currentBps);
        const bool lowestTier = before.encoderBps < 1.5 * mbps;
        cc.onFeedback(now, sample(sent, tunnelRtt(step++), 20ms),
                      {.sentBps = sent, .sustainedSentBps = sustained, .appLimited = trough,
                       .drsAtLowestTier = lowestTier});
        const auto after = cc.decision();
        require(after.pacingBps <= quota, "Recovery stays below the 9.8 Mbps quota");
        if (before.state == State::Probe && lowestTier && after.captureInterval < before.captureInterval)
            probeEasedInterval = true;
    }
    const auto recoveryDuration = now - recoveryStart;
    require(probeEasedInterval && cc.decision().currentBps >= 6.5 * mbps && recoveryDuration < 15s,
        "Jittery policer tunnel recovers from <1.0 Mbps with 80% follower supply and brief troughs within 15 s");

    // Phase 3: Genuine sustained bufferbloat queue on the same jittery tunnel must still trigger QueueOverload.
    const auto queueStart = now;
    const auto rateBeforeQueue = cc.decision().currentBps;
    bool overloaded = false;
    while (now - queueStart < 500ms && !overloaded) {
        now += 20ms;
        const auto traffic = sending(cc);
        cc.onFeedback(now, sample(traffic.sentBps, 115ms, 20ms), traffic);
        overloaded = cc.decision().signal == CongestionSignal::QueueOverload;
    }
    require(overloaded && cc.decision().state == State::Drain && cc.decision().currentBps < rateBeforeQueue,
        "Sustained real queue buildup still triggers QueueOverload on a jittery tunnel");
    std::cout << "EjyCC jittery tunnel: 60 s phase1 min " << phase1MinRate / mbps << " Mbps (elapsed "
              << (now - phase1Start) / 1ms << " ms), blackout recovery to >=6.5 Mbps in "
              << recoveryDuration / 1ms << " ms, real 115 ms queue detected in "
              << (now - queueStart) / 1ms << " ms\n";
}

void appLimitedLossAndRandomLossFloor()
{
    // 1. Loss immediately after an app-limited idle period must not collapse by 0.80 * app-limited delivery.
    EjyCc cc({.userCapBps = 14 * mbps, .initialBps = 6.87 * mbps, .pathMtu = 1360, .targetFps = 60});
    Time now{};
    cc.onFeedback(now, sample(6.87 * mbps, 28ms, 20ms), sending(cc));
    for (int i = 0; i < 60; ++i) {
        now += 100ms;
        cc.onFeedback(now, sample(1.76 * mbps, 34ms, 50ms),
                      {.sentBps = 500'000, .sustainedSentBps = 500'000, .appLimited = true});
    }
    now += 20ms;
    auto postIdleLoss = sample(1.76 * mbps, 45ms, 50ms);
    postIdleLoss.receivedPackets = 20;
    postIdleLoss.lostPackets = 5;
    postIdleLoss.maxLossRun = 4;
    cc.onFeedback(now, postIdleLoss, {.sentBps = 4.5 * mbps, .sustainedSentBps = 2.0 * mbps, .appLimited = false});
    const auto afterIdleCut = cc.decision();
    require(afterIdleCut.signal == CongestionSignal::LossCongestion && afterIdleCut.state == State::Drain
        && afterIdleCut.currentBps >= 0.69 * 6.87 * mbps,
        "Loss right after app-limited traffic reduces by 0.70 instead of collapsing to 0.80 * app-limited delivery");

    // 2. Low-queue scattered random loss keeps FEC enabled and does not crush the rate below verified delivery.
    EjyCc noisy({.userCapBps = 14 * mbps, .initialBps = 3.0 * mbps, .pathMtu = 1360, .targetFps = 60});
    Time t{};
    for (int i = 0; i < 5; ++i) {
        t += 25ms;
        noisy.onFeedback(t, sample(3.0 * mbps, 30ms, 25ms), sending(noisy));
    }
    for (int i = 0; i < 400; ++i) {
        t += 25ms;
        const auto d = noisy.decision();
        auto fb = sample(3.0 * mbps, 35ms, 25ms);
        fb.receivedPackets = 20;
        fb.lostPackets = 4;
        fb.maxLossRun = 2;
        noisy.onFeedback(t, fb, {.sentBps = d.pacingBps, .sustainedSentBps = d.pacingBps, .appLimited = false});
        require(noisy.decision().fecM == 3 && noisy.decision().currentBps >= 2.05 * mbps,
            "Low-queue scattered random loss keeps 10:3 FEC active and preserves verified delivery floor");
    }

    // 3. Slow pacing accounts for packet spacing in feedbackTimeout.
    EjyCc slow({.userCapBps = 150'000, .initialBps = 150'000, .minEncoderBps = 100'000, .pathMtu = 1360, .targetFps = 30});
    slow.onFeedback(0ms, sample(150'000, 35ms, 100ms), sending(slow));
    slow.tick(250ms, sending(slow));
    require(slow.decision().signal == CongestionSignal::None && slow.decision().state == State::Cruise,
        "Slow pacing extends feedbackTimeout by packet spacing before timing out");
    slow.tick(320ms, sending(slow));
    require(slow.decision().signal == CongestionSignal::FeedbackTimeout,
        "Slow pacing still detects genuine feedback silence beyond packet-spacing slack");
    // 4. Second feedback right after a blackout carries the same 200 ms loss window and must not crush policerCeiling.
    EjyCc blackedOut({.userCapBps = 14 * mbps, .initialBps = 8 * mbps, .pathMtu = 1360, .targetFps = 60});
    Time bt{};
    for (int i = 0; i < 10; ++i) {
        bt += 20ms;
        blackedOut.onFeedback(bt, sample(8.87 * mbps, 32ms, 20ms), sending(blackedOut));
    }
    auto initPol = sample(8.87 * mbps, 32ms, 20ms);
    initPol.lostPackets = initPol.maxLossRun = 8;
    bt += 20ms;
    blackedOut.onFeedback(bt, initPol, sending(blackedOut));
    require(blackedOut.decision().policerDetected && near(blackedOut.decision().policerCeilingBps, 8.87 * mbps),
        "Establish the 8.87 Mbps policer before a brief blackout");
    for (int i = 0; i < 20; ++i) {
        bt += 20ms;
        const auto traffic = sending(blackedOut);
        blackedOut.onFeedback(bt, sample(traffic.sentBps, 34ms, 20ms), traffic);
    }
    // 320 ms blackout triggers FeedbackTimeout, then two consecutive feedbacks report the same 19 lost packets.
    const auto blackoutStart = bt;
    for (auto dt = 20ms; dt <= 300ms; dt += 20ms) blackedOut.tick(blackoutStart + dt, sending(blackedOut));
    require(blackedOut.decision().signal == CongestionSignal::FeedbackTimeout,
        "Brief 320 ms blackout triggers FeedbackTimeout");
    auto residue = sample(8.5 * mbps, 39ms, 20ms);
    residue.receivedPackets = 64;
    residue.lostPackets = 19;
    residue.maxLossRun = 10;
    bt = blackoutStart + 320ms;
    blackedOut.onFeedback(bt, residue, {.sentBps = 5.16 * mbps, .sustainedSentBps = 5.16 * mbps, .appLimited = false});
    bt += 21ms;
    residue.receivedPackets = 78;
    blackedOut.onFeedback(bt, residue, {.sentBps = 5.16 * mbps, .sustainedSentBps = 5.16 * mbps, .appLimited = false});
    require(near(blackedOut.decision().policerCeilingBps, 8.87 * mbps),
        "Blackout tail loss window must not recalibrate policerCeiling down to post-timeout sentBps");

    // 5. Policer near-band slow probe pauses across brief (<5 s) idle periods instead of resetting to zero.
    EjyCc paused({.userCapBps = 14 * mbps, .initialBps = 4.9 * mbps, .pathMtu = 1360, .targetFps = 60});
    Time pt{};
    paused.onFeedback(pt, sample(4.9 * mbps, 30ms, 20ms), sending(paused));
    auto polHit = sample(4.9 * mbps, 30ms, 20ms);
    polHit.lostPackets = polHit.maxLossRun = 8;
    pt += 20ms;
    paused.onFeedback(pt, polHit, sending(paused));
    require(paused.decision().policerDetected && near(paused.decision().policerCeilingBps, 4.9 * mbps),
        "Establish a 4.9 Mbps policer to test intermittent slow-probe progress");
    // Alternate 3 s active motion and 1.5 s idle pause: a clean probe should release the estimate before expiry.
    const auto pauseStart = pt;
    while (paused.decision().policerDetected && pt - pauseStart < 40s) {
        for (int i = 0; i < 150 && paused.decision().policerDetected; ++i) {
            pt += 20ms;
            const auto traffic = sending(paused);
            paused.onFeedback(pt, sample(traffic.sentBps, 32ms, 20ms), traffic);
        }
        for (int i = 0; i < 75 && paused.decision().policerDetected; ++i) {
            pt += 20ms;
            paused.onFeedback(pt, sample(200'000, 32ms, 20ms),
                {.sentBps = 200'000, .sustainedSentBps = 200'000, .appLimited = true});
        }
    }
    require(!paused.decision().policerDetected && paused.decision().currentBps >= 0.50 * 4.9 * mbps && pt - pauseStart < 10s,
        "Policer slow probe accumulates active time across brief idle pauses and escapes an outdated ceiling");

    // A loss near the quota must still back off if the next probe loses packets too.
    EjyCc wall({.userCapBps = 12 * mbps, .initialBps = 12 * mbps});
    auto wt = 20ms;
    auto wallLoss = sample(8.5 * mbps, 27ms, 20ms);
    wallLoss.lostPackets = wallLoss.maxLossRun = 8;
    wall.onFeedback(wt, wallLoss, {.sentBps = 6 * mbps, .appLimited = true});
    require(near(wall.decision().policerCeilingBps, 8.5 * mbps) && near(wall.decision().currentBps, 8.4 * mbps),
        "Start just below the measured quota without an intervening successful probe");
    std::vector<Time> wallProbes;
    while (wt < 29s && wallProbes.size() < 2) {
        wt += 20ms;
        const auto before = wall.decision();
        auto fb = sample(before.pacingBps, 27ms, 20ms);
        if (before.state == State::Probe) fb = wallLoss;
        wall.onFeedback(wt, fb, sending(wall));
        const auto after = wall.decision();
        require(after.policerDetected, "A lossy probe must retain the quota");
        if (before.state != State::Probe && after.state == State::Probe) wallProbes.push_back(wt);
    }
    require(wallProbes.size() == 2 && wallProbes[0] >= 6s && wallProbes[1] - wallProbes[0] >= 15s,
        "Policer wall probes back off to >= 15 s after hitting the real quota wall");

    std::cout << "EjyCC loss hardening: post-idle cut " << afterIdleCut.currentBps / mbps
              << " Mbps, scattered loss held " << noisy.decision().currentBps / mbps
              << " Mbps with 10:" << noisy.decision().fecM << " FEC, slow-rate timeout at 320 ms, "
              << "blackout ceiling preserved at " << blackedOut.decision().policerCeilingBps / mbps
              << " Mbps, intermittent policer released in " << (pt - pauseStart) / 1ms
              << " ms, wall backoff gap " << (wallProbes[1] - wallProbes[0]) / 1s << " s\n";
}

void delayAndSampler()
{
    require(EjyCc::adjustedRtt({1000, std::numeric_limits<std::uint32_t>::max() - 999, 1000}) == 1ms
            && EjyCc::adjustedRtt({1, 2, 1000}) == 100us, "EjyCC RTT wrap removes feedback hold time");
    EjyCc queue({.userCapBps = 10 * mbps, .initialBps = 10 * mbps});
    auto active = sending(queue);
    auto compressed = sample(10 * mbps, 25ms, 100ms);
    compressed.delivery.ackElapsed = 20ms;
    queue.onFeedback(0ms, compressed, active);
    require(near(queue.decision().deliveredBps, 10 * mbps), "EjyCC sender duration bounds ACK compression");
    active.inBurstDrainWindow = true;
    for (auto now = 10ms; now <= 300ms; now += 10ms) {
        queue.onFeedback(now, sample(10 * mbps, 65ms), active);
        require(queue.decision().signal == CongestionSignal::None, "EjyCC burst drain window suppresses queue signal");
    }
    active.inBurstDrainWindow = false;
    for (auto now = 310ms; now <= 390ms; now += 10ms)
        queue.onFeedback(now, sample(10 * mbps, 65ms), active);
    require(queue.decision().signal == CongestionSignal::QueueOverload && queue.decision().minRtt == 25ms,
            "EjyCC absolute queue overload after 80 ms");
    queue.onFeedback(9999ms, sample(10 * mbps, 65ms), {});
    require(queue.decision().minRtt == 25ms, "EjyCC minRTT retains an unexpired sample");
    queue.onFeedback(10s, sample(10 * mbps, 65ms), {});
    require(queue.decision().minRtt == 65ms, "EjyCC minRTT expires the old sample at 10 seconds");

    EjyCc trend({.userCapBps = 10 * mbps, .initialBps = 10 * mbps});
    Time now{};
    for (int i = 0; i < 60; ++i) {
        const auto recvDelta = i < 20 ? 5ms : 20ms;
        now += recvDelta;
        const PacketGroup group{now, 5ms, recvDelta, false};
        auto feedback = sample(10 * mbps, 25ms, recvDelta);
        feedback.groups = std::span(&group, 1);
        trend.onFeedback(now, feedback, active);
        if (trend.decision().signal == CongestionSignal::DelayOveruse) break;
    }
    require(trend.decision().signal == CongestionSignal::DelayOveruse && trend.decision().state == State::Drain,
            "EjyCC positive sustained slope triggers DRAIN without RTT buildup or loss");
    std::cout << "EjyCC detectors: queue overload after 80 ms, min RTT expired at 10 s, "
              << "trendline entered DRAIN at " << now / 1ms << " ms without loss\n";
}

void lossFenceDedupAndLowSupplyDrainProtection()
{
    EjyCc cc({.userCapBps = 7.2 * mbps, .initialBps = 7.2 * mbps, .pathMtu = 1360, .targetFps = 60});
    Time now{};
    std::uint32_t seq = 100;
    for (int i = 0; i < 4; ++i) {
        now += 20ms;
        seq += 5;
        auto fb = sample(7.2 * mbps, 40ms, 20ms);
        fb.highestSentSeq = seq;
        cc.onFeedback(now, fb, sending(cc));
    }
    cc.updateConfig(20 * mbps, 60, now);
    require(near(cc.decision().currentBps, 7.2 * mbps) && near(cc.decision().deliveredBps, 7.2 * mbps),
        "Establish 7.2 Mbps Cruise at 40 ms RTT before burst loss");

    // Wave 1 burst loss at seq 105..110 while highestSentSeq is 125.
    now += 20ms;
    const std::uint32_t wave1LostSeq = 110;
    seq = 125;
    auto wave1 = sample(7.2 * mbps, 40ms, 20ms);
    wave1.lostPackets = 6;
    wave1.maxLossRun = 6;
    wave1.latestLostSeq = wave1LostSeq;
    wave1.highestSentSeq = seq;
    cc.onFeedback(now, wave1, sending(cc));
    const auto firstCut = cc.decision();
    require(firstCut.signal == CongestionSignal::LossCongestion && firstCut.state == State::Drain
        && firstCut.currentBps >= 5.0 * mbps && near(firstCut.currentBps, 0.70 * 7.2 * mbps),
        "First wave cuts 7.2 Mbps once to >= 5.0 Mbps and fences pre-cut sequences");

    // Repeat the same 200 ms sliding-window loss across 10 feedbacks (20 ms each), including a brief low-supply pause.
    for (int i = 1; i <= 10; ++i) {
        now += 20ms;
        seq += 5;
        const bool briefLowSupply = i <= 3;
        const double rate = briefLowSupply ? 1.5 * mbps : firstCut.currentBps;
        auto repeated = sample(rate, 40ms, 20ms);
        repeated.lostPackets = 6;
        repeated.maxLossRun = 6;
        repeated.latestLostSeq = wave1LostSeq;
        repeated.highestSentSeq = seq;
        cc.onFeedback(now, repeated, {.sentBps = rate, .sustainedSentBps = rate, .appLimited = false});
        require(cc.decision().signal == CongestionSignal::None && cc.decision().currentBps >= 5.0 * mbps
            && near(cc.decision().policerCeilingBps, 7.2 * mbps),
            "200 ms sliding-window residue at fenced seq cannot trigger a second cut or crush policerCeiling");
    }

    // Advance past reduction & policer cooldowns with clean feedbacks, verify a stale seq past cooldown is still ignored,
    // then lose a newer packet after the fence.
    for (int i = 0; i < 40; ++i) {
        now += 20ms;
        seq += 5;
        auto clean = sample(firstCut.currentBps, 40ms, 20ms);
        clean.highestSentSeq = seq;
        cc.onFeedback(now, clean, {.sentBps = 1.5 * mbps, .appLimited = true});
    }
    now += 20ms;
    seq += 5;
    auto lateStale = sample(firstCut.currentBps, 40ms, 20ms);
    lateStale.lostPackets = 6;
    lateStale.maxLossRun = 6;
    lateStale.latestLostSeq = wave1LostSeq;
    lateStale.highestSentSeq = seq;
    cc.onFeedback(now, lateStale, sending(cc));
    require(cc.decision().signal == CongestionSignal::None && cc.decision().currentBps >= 5.0 * mbps,
        "A stale lost seq remains ignored even after the time cooldown expires");

    now += 20ms;
    const std::uint32_t wave2LostSeq = seq + 5;
    seq += 10;
    auto wave2 = sample(4.0 * mbps, 40ms, 20ms);
    wave2.lostPackets = 6;
    wave2.maxLossRun = 6;
    wave2.latestLostSeq = wave2LostSeq;
    wave2.highestSentSeq = seq;
    cc.onFeedback(now, wave2, sending(cc));
    require(cc.decision().signal == CongestionSignal::LossCongestion
        && cc.decision().currentBps < firstCut.currentBps,
        "A newer lost packet past the cooldown triggers a normal second reduction");

    // Verify 0.75 * old sent-rate guard prevents low post-recovery deliveredBps from crushing Drain target.
    EjyCc guarded({.userCapBps = 7.2 * mbps, .initialBps = 7.2 * mbps, .pathMtu = 1360, .targetFps = 60});
    guarded.onFeedback(20ms, sample(1.2 * mbps, 40ms, 20ms), {.sentBps = 0.65 * 7.2 * mbps, .appLimited = false});
    auto lowSupplyLoss = sample(1.2 * mbps, 40ms, 20ms);
    lowSupplyLoss.lostPackets = 4;
    lowSupplyLoss.maxLossRun = 4;
    guarded.onFeedback(40ms, lowSupplyLoss, {.sentBps = 0.65 * 7.2 * mbps, .sustainedSentBps = 0.65 * 7.2 * mbps, .appLimited = false});
    require(guarded.decision().signal == CongestionSignal::LossCongestion
        && guarded.decision().currentBps >= 5.0 * mbps,
        "Drain ignores low deliveredBps when sentBps is below 0.75 * old");

    // Verify fenced old loss still permits scattered random loss FEC calculation.
    EjyCc fecCc({.userCapBps = 10 * mbps, .initialBps = 10 * mbps, .pathMtu = 1360, .targetFps = 60});
    auto initLoss = sample(10 * mbps, 20ms, 20ms);
    initLoss.lostPackets = 4;
    initLoss.maxLossRun = 4;
    initLoss.latestLostSeq = 50;
    initLoss.highestSentSeq = 60;
    fecCc.onFeedback(20ms, initLoss, sending(fecCc));
    auto fencedRandom = sample(7.0 * mbps, 20ms, 20ms);
    fencedRandom.receivedPackets = 98;
    fencedRandom.lostPackets = 2;
    fencedRandom.maxLossRun = 2;
    fencedRandom.latestLostSeq = 55;
    fencedRandom.highestSentSeq = 80;
    fecCc.onFeedback(40ms, fencedRandom, sending(fecCc));
    require(fecCc.decision().signal == CongestionSignal::None && fecCc.decision().fecM == 2,
        "Fenced loss window still maintains scattered random loss FEC");

    std::cout << "EjyCC fence dedup: wave1 cut 7.2 -> " << firstCut.currentBps / mbps
              << " Mbps (held across 10 sliding-window feedbacks), wave2 cut -> "
              << cc.decision().currentBps / mbps << " Mbps, low-supply guard held "
              << guarded.decision().currentBps / mbps << " Mbps\n";
}
}

void checkV2EjyCc()
{
    idleBurstAndPacingRecovery();
    gameAfterIdle();
    idleBudgetRecovery();
    idleBudgetInterruptions();
    policerBelowUserCapOnly();
    policerExpiry();
    policerProbeThreshold();
    ordinaryProbeBackoff();
    ordinaryProbeLossWindow();
    lossThresholdAndInterval();
    interruptedDelayTrend();
    lightDesktopThenMotion();
    recoveryAfterQueue();
    limitedDeliveryCannotReopenCapacity();
    intermittentMotion();
    extendedSilenceAndCapChange();
    laggedHighFpsProbeRecovery();
    congestionDuringOrdinaryBackoff();
    probeDipAndSawtoothSupply();
    trendlineTailGroupsAndBriefDip();
    amfCbrProbeAtRaisedCap();
    partiallyDeliveredOpenProbe();
    lowRateSaturation();
    repeatedTimeoutBackoff();
    repeatedQueueBackoff();
    queueBlocksProbe();
    recoverRaisedCapAtLowUtilization();
    rejectIdleMicrobursts();
    lan();
    updateConfigPreservesRateAndRampsOnCapRaise();
    startupIgnoresStaleBurstPeak();
    policer();
    policerAfterFeedbackTimeout();
    policerTokenBucketRecalibration();
    policerQuotaShrink();
    probeDrivenByEncoderBudget();
    raiseCapOnTokenBucketStaysStable();
    coeBlackoutPreservesCapacityAndRecovers();
    feedbackSilence();
    reverseAckBunchingDoesNotCauseQueueOverload();
    splitFeedbackAfterSilence();
    sustainedQueueAtFeedbackCadence();
    ordinaryCapacityRecovery();
    appLimitedSpikeAndTransientRttRecovery();
    randomLoss();
    debtAndOverhead();
    appLimitedAndCapture();
    jitteryTunnelWithPolicer();
    appLimitedLossAndRandomLossFloor();
    lossFenceDedupAndLowSupplyDrainProtection();
    delayAndSampler();
}
}
