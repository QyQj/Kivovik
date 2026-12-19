module kivovik.congestion;

import :idle_budget;
import :sampler;
import :trendline;
import std;

namespace kivovik::congestion {
using namespace std::chrono_literals;

struct EjyCc::Impl {
    Config config;
    double reservedBps{};
    BandwidthSampler sampler;
    IdleBudget idleBudget;
    TrendlineDetector trendline;
    Traffic traffic;
    State state{State::Startup};
    CongestionSignal signal{};
    Time now, stateSince, lastStartupRound, lastFeedback;
    std::optional<Time> activeSince, lastReduction, lastLoss, lowRateSince, lastTimeoutReduction;
    std::optional<Time> saturatedSince, underfilledSince, appLimitedSince, lastAppLimitedAt, lastBlackoutAt;
    std::optional<Time> policerSlowIdleSince;
    std::optional<Time> lastPolicerCalibrated;
    Time policerExpiresAt{};
    std::optional<std::uint32_t> latestHighestSentSeq, lossCutFenceSeq, rejectedProbeLossSeq;
    Time policerSlowProgress{};
    Time lastOrdinaryFailure{}, ordinaryRetryDelay{}, fecProbeAfter{};
    double current, burstCeiling{}, policerCeiling{}, recoveryCeiling{};
    double probeRate{}, policerProbePeak{};
    double previousStartupDelivery{}, startupRoundDelivery{};
    double debt{}, intervalUs{};
    int stagnantRounds{}, debtFrames{}, cleanProbes{}, policerWallHits{};
    unsigned fec{};
    bool probeSawLoss{};

    Impl(Config settings, Time start)
        : config(settings), now(start), stateSince(start), lastStartupRound(start), lastFeedback(start),
          current(std::clamp(config.initialBps, std::min(config.userCapBps, 4'000'000.0),
                             std::min(config.userCapBps, 12'000'000.0))),
          intervalUs(1'000'000.0 / config.targetFps)
    {
        if (current >= config.userCapBps) enter(State::Cruise);
    }

    void enter(State next)
    {
        state = next;
        stateSince = now;
        resetDemand();
        policerSlowProgress = 0us;
        policerSlowIdleSince.reset();
        if (next == State::Startup) startupRoundDelivery = 0;
        if (next == State::Drain) {
            cleanProbes = 0;
            debt = 0;
            debtFrames = 0;
        }
    }

    double minimumRate() const { return std::min(config.minEncoderBps, config.userCapBps); }

    bool policerActive() const { return policerCeiling > 0 && policerCeiling < config.userCapBps; }

    void clearPolicer()
    {
        if (policerActive()) {
            cleanProbes = 0;
            if (state == State::Cruise) resetDemand();
        }
        policerCeiling = 0;
        policerWallHits = 0;
        lastPolicerCalibrated.reset();
    }

    void expirePolicer(Time time)
    {
        if (policerCeiling <= 0 || time < policerExpiresAt) return;
        now = std::max(now, time);
        if (policerActive() && state == State::Probe) enter(State::Cruise);
        clearPolicer();
    }

    bool nearPolicerCeiling() const { return policerCeiling > 0 && current >= 0.80 * policerCeiling; }

    bool atPolicerWall() const { return policerCeiling > 0 && current >= 0.90 * policerCeiling - 1.0; }

    Time policerWallWait() const
    {
        constexpr std::array waits{6s, 15s, 30s, 60s};
        return waits[static_cast<std::size_t>(std::clamp(policerWallHits, 0, static_cast<int>(waits.size()) - 1))];
    }

    Time probeQueueLimit() const
    {
        return std::max(12'000us, sampler.minRtt() * 45 / 100) + sampler.jitterMargin();
    }

    Time lowQueueLimit() const { return 8ms + sampler.jitterMargin(); }

    Time probeDuration() const
    {
        const auto frameUs = Time{static_cast<Time::rep>(1'000'000.0 / config.targetFps)};
        return std::max(3 * sampler.srtt(), std::clamp(9 * frameUs, 150'000us, 300'000us));
    }

    double effectiveSentBps() const
    {
        return traffic.sentBps >= 0.35 * current
            ? std::max(traffic.sentBps, traffic.sustainedSentBps) : traffic.sentBps;
    }

    bool lossReductionDue() const
    {
        return !lastReduction || now - *lastReduction >= std::max(3 * sampler.srtt(), 1'000'000us);
    }

    void rejectCongestedProbe()
    {
        cleanProbes = 0;
        if (policerActive()) return;
        lastOrdinaryFailure = now;
        ordinaryRetryDelay = std::clamp(2 * ordinaryRetryDelay, 500'000us, 3'000'000us);
    }

    Time probeBackoffRemaining() const
    {
        return ordinaryRetryDelay > 0us ? std::max(0us, lastOrdinaryFailure + ordinaryRetryDelay - now) : 0us;
    }

    void rememberBurstCeiling(double old, bool failedProbe, bool scatteredRandomLoss)
    {
        const auto delivery = sampler.deliveredBps();
        if (failedProbe && scatteredRandomLoss && delivery > 0 && old <= 0.70 * delivery) return;
        burstCeiling = std::max(delivery, 0.92 * old);
    }

    void drain(CongestionSignal reason, bool policerRecalibrated, bool majorPolicerTighten,
               bool wasPolicer, bool damagedDelivery, bool scatteredRandomLoss, Time feedbackTimeout)
    {
        if (reason == CongestionSignal::LossCongestion && !lossReductionDue()) return;
        const bool failedProbe = state == State::Probe;
        if (failedProbe) rejectCongestedProbe();
        const bool timeout = reason == CongestionSignal::FeedbackTimeout;
        const bool repeatedTimeout = lastTimeoutReduction && *lastTimeoutReduction >= lastFeedback;
        const bool canReduce = timeout
            ? !repeatedTimeout || now - *lastTimeoutReduction >= std::max(feedbackTimeout, 500'000us)
            : policerRecalibrated || failedProbe || !lastReduction
                || now - *lastReduction >= std::max(3 * sampler.srtt(), 250'000us);
        if (canReduce) {
            const auto old = current;
            const auto delivery = sampler.deliveredBps();
            const bool delay = reason == CongestionSignal::DelayOveruse || reason == CongestionSignal::QueueOverload;
            const double rateFactor = delay ? 0.75 : 0.70;
            const double deliveryFactor = delay ? 0.85 : 0.80;
            const bool appLimitedDelivery = traffic.appLimited
                || effectiveSentBps() < 0.60 * old
                || (lastAppLimitedAt && now - *lastAppLimitedAt < std::max(2 * sampler.srtt(), 100'000us));
            if (policerRecalibrated) {
                current = std::min(0.92 * old, 0.85 * policerCeiling);
            } else {
                current = failedProbe ? 0.92 * old : rateFactor * old;
                // A timeout has no fresh delivery measurement, and an app-limited sender measures its own low output.
                if (!failedProbe && !timeout && !damagedDelivery && !appLimitedDelivery
                    && effectiveSentBps() >= 0.75 * old && delivery > 0)
                    current = std::min(current, deliveryFactor * delivery);
                if (!timeout && !damagedDelivery && scatteredRandomLoss && delivery > 0)
                    current = std::max(current, std::min(old, 0.70 * delivery));
            }
            current = std::max(minimumRate(), current);
            if (current < old && latestHighestSentSeq) lossCutFenceSeq = *latestHighestSentSeq;
            if (timeout) lastTimeoutReduction = now;
            else rememberBurstCeiling(old, failedProbe, scatteredRandomLoss);
            if (wasPolicer && !majorPolicerTighten && (reason == CongestionSignal::LossCongestion || timeout)
                && (old >= 0.90 * policerCeiling - 1.0
                    || (failedProbe && probeRate >= 0.90 * policerCeiling - 1.0))) {
                policerWallHits = std::min(3, policerWallHits + 1);
            }
            lastReduction = now;
        }
        if (state != State::Drain) enter(State::Drain);
    }

    CongestionSignal observe(const Feedback& feedback, bool postBlackout, bool& damagedDelivery,
                             bool& scatteredRandomLoss)
    {
        const auto priorQueue = sampler.queueDelay();
        auto rtt = feedback.rtt;
        if (!rtt && feedback.rttEcho) rtt = EjyCc::adjustedRtt(*feedback.rttEcho);
        const bool queueOverload = rtt
            && sampler.updateRtt(now, *rtt, traffic.inBurstDrainWindow, traffic.appLimited);
        bool delayOveruse = false;
        const bool briefDip = traffic.appLimited && shortWindowDip()
            && appLimitedSince && now - *appLimitedSince <= 50ms;
        if ((traffic.appLimited && !briefDip) || postBlackout) {
            trendline.reset();
        } else {
            for (const auto& group : feedback.groups) delayOveruse |= trendline.update(group);
        }

        const double packets = static_cast<double>(feedback.receivedPackets) + feedback.lostPackets;
        const double loss = packets > 0 ? feedback.lostPackets / packets : 0;
        const bool rawLossCongestion = feedback.lostPackets >= 3 && loss >= 0.10;
        const bool staleLossWindow = state != State::Probe && feedback.latestLostSeq && lossCutFenceSeq
            && static_cast<std::int32_t>(*feedback.latestLostSeq - *lossCutFenceSeq) <= 0;
        const bool lossCongestion = !staleLossWindow && rawLossCongestion;
        const bool anyLoss = feedback.lostPackets != 0 || feedback.maxLossRun != 0;
        damagedDelivery = postBlackout && rawLossCongestion && loss > 0.25;
        if (damagedDelivery) sampler.expireDelivery(now);
        const auto sample = damagedDelivery ? 0.0 : sampler.updateDelivery(now, feedback.delivery, traffic.appLimited);
        // Remember only rates supported by active delivery before a cut. Never learn from idle ACKs.
        if (!policerActive() && !anyLoss && !postBlackout && !queueOverload && !delayOveruse
            && !traffic.appLimited && state != State::Drain && sampler.queueDelay() < lowQueueLimit()
            && effectiveSentBps() >= 0.60 * current && sample >= 0.85 * current)
            recoveryCeiling = std::max(recoveryCeiling, std::min(current, sample));
        if (state == State::Startup && sample > 0 && !traffic.appLimited)
            startupRoundDelivery = std::max(startupRoundDelivery, sample);
        if (anyLoss) {
            lastLoss = now;
            // A settled loss can recur for 200 ms. Only new losses need a separate FEC quiet period.
            if (state == State::Probe) {
                rejectedProbeLossSeq = feedback.latestLostSeq;
            } else if (!rejectedProbeLossSeq || feedback.latestLostSeq != rejectedProbeLossSeq) {
                rejectedProbeLossSeq.reset();
                fecProbeAfter = now + 750ms;
            }
        }
        // Settled loss spans 200 ms. Allow blackout residue or a previous rate change to clear first.
        const auto policerCooldown = std::max(2 * sampler.srtt() + 200'000us, 300'000us);
        const bool inBlackoutTail = lastBlackoutAt && now - *lastBlackoutAt < policerCooldown;
        if (lossCongestion && lossReductionDue() && priorQueue < 10ms && !damagedDelivery
            && !(policerActive() && (postBlackout || inBlackoutTail))) {
            const auto delivered = sampler.deliveredBps();
            const auto sent = traffic.sentBps > 0 ? traffic.sentBps : current;
            const bool burstLoss = feedback.maxLossRun >= 6;
            const bool probing = state == State::Probe;
            const bool canRecalibrate = probing || !lastPolicerCalibrated
                || now - *lastPolicerCalibrated >= policerCooldown;
            const auto observedCap = probing ? probeRate : sent;
            const auto fallback = !probing && delivered == 0 ? 0.75 * sent : 0.95 * observedCap;
            const auto boundedDelivery = delivered > 0 && delivered < observedCap ? delivered : fallback;
            if (!policerActive() && burstLoss) {
                const auto candidate = probing ? boundedDelivery : (delivered > 0 ? delivered : 0.75 * sent);
                policerCeiling = std::max(minimumRate(), candidate);
                if (policerActive()) ordinaryRetryDelay = 0us;
                policerWallHits = 0;
                lastPolicerCalibrated = now;
            } else if (policerActive() && canRecalibrate
                       && (probing ? !nearPolicerCeiling() || probeRate <= policerCeiling : burstLoss)) {
                const auto tightened = std::min(policerCeiling, std::max(minimumRate(), boundedDelivery));
                if (tightened < 0.90 * policerCeiling) policerWallHits = 0;
                policerCeiling = tightened;
                lastPolicerCalibrated = now;
            }
        }

        scatteredRandomLoss = !policerActive() && feedback.maxLossRun <= 2 && priorQueue <= lowQueueLimit();
        if (policerActive() || (lossCongestion && !scatteredRandomLoss)) fec = 0;
        else if (scatteredRandomLoss && loss >= 0.002) fec = loss > 0.05 ? 3 : (loss > 0.015 ? 2 : 1);

        if (state == State::Probe) {
            probeSawLoss |= anyLoss;
            if (sample > 0 && !traffic.appLimited) {
                sampler.sampleProbe(now, sample, probeRate, probeDuration() / 3);
                if (policerActive()) policerProbePeak = std::max(policerProbePeak, sample);
            }
        }
        const bool verifiedBelowDelivery = scatteredRandomLoss && state != State::Probe && !damagedDelivery
            && sampler.deliveredBps() > 0 && current <= 0.70 * sampler.deliveredBps();
        if (lossCongestion && !verifiedBelowDelivery) return CongestionSignal::LossCongestion;
        if (queueOverload) return CongestionSignal::QueueOverload;
        if (delayOveruse) return CongestionSignal::DelayOveruse;
        return CongestionSignal::None;
    }

    void advance(Time time, const Traffic& activity, const Feedback* feedback)
    {
        if (time < now) return;
        const auto elapsed = time - now;
        now = time;
        expirePolicer(now);
        traffic = activity;
        if (traffic.appLimited || !traffic.awaitingAck) activeSince.reset();
        else if (!activeSince) activeSince = now;
        if (!traffic.appLimited) appLimitedSince.reset();
        else {
            if (!appLimitedSince) appLimitedSince = now;
            lastAppLimitedAt = now;
        }
        if (traffic.inBurstDrainWindow) sampler.resetQueueTimer();
        const bool wasPolicer = policerActive();
        const auto previousPolicerCeiling = policerCeiling;
        signal = CongestionSignal::None;
        // Include the receiver's feedback aggregation period, observed path jitter, and slow-rate packet spacing.
        const auto packetInterval = Time{static_cast<Time::rep>(
            config.pathMtu * 8'000'000.0 / std::max(1.0, pacingBps()))};
        const auto pacingSlack = packetInterval > 20ms ? 2 * packetInterval : 0us;
        const auto feedbackTimeout = std::max(
            4 * sampler.srtt() + 4 * sampler.jitterMargin() + 20'000us + pacingSlack, 120'000us);
        bool damagedDelivery = false;
        bool scatteredRandomLoss = false;
        if (feedback) {
            if (feedback->highestSentSeq && (!latestHighestSentSeq
                || static_cast<std::int32_t>(*feedback->highestSentSeq - *latestHighestSentSeq) > 0))
                latestHighestSentSeq = feedback->highestSentSeq;
            const bool postBlackout = now - lastFeedback >= feedbackTimeout;
            if (postBlackout) lastBlackoutAt = now;
            lastFeedback = now;
            signal = observe(*feedback, postBlackout, damagedDelivery, scatteredRandomLoss);
        }
        if (activeSince && now - std::max(*activeSince, lastFeedback) >= feedbackTimeout
            && signal == CongestionSignal::None) {
            signal = CongestionSignal::FeedbackTimeout;
            lastBlackoutAt = now;
        }
        if (lastLoss && now - *lastLoss >= 5s && feedback) fec = 0;

        if (signal != CongestionSignal::None) {
            if (policerCeiling > 0) policerExpiresAt = now + 30s;
            const bool policerRecalibrated = wasPolicer && policerCeiling < previousPolicerCeiling;
            const bool majorPolicerTighten = wasPolicer && policerCeiling < 0.90 * previousPolicerCeiling;
            drain(signal, policerRecalibrated, majorPolicerTighten, wasPolicer,
                  damagedDelivery, scatteredRandomLoss, feedbackTimeout);
        }
        switch (state) {
        case State::Startup:
            if (feedback) startup();
            break;
        case State::Drain:
            if (now - stateSince >= 500ms ||
                (now - stateSince >= std::max(2 * sampler.minRtt(), 100'000us)
                 && sampler.queueDelay() <= std::max(8'000us, sampler.minRtt() / 4)))
                enter(State::Cruise);
            break;
        case State::Cruise:
            if (signal == CongestionSignal::None) cruise(elapsed);
            break;
        case State::Probe:
            finishProbe(scatteredRandomLoss);
            break;
        }

        if (state == State::Drain || policerActive() || traffic.videoPaused
            || current >= config.userCapBps || signal != CongestionSignal::None) {
            idleBudget.reset();
        } else {
            const bool busy = state == State::Probe || effectiveSentBps() >= 0.60 * current;
            const bool clean = lastLoss != now && sampler.queueDelay() < lowQueueLimit();
            current = idleBudget.update(now, traffic, feedback, feedbackTimeout, busy, clean,
                                        current, config.userCapBps, recoveryCeiling);
        }

        if (sampler.queueDelay() < 5ms && traffic.pending <= 12ms && !policerActive()) {
            debt = 0;
            debtFrames = 0;
        }
        if (traffic.drsAtLowestTier && encoderBps() < 1'500'000) {
            if (!lowRateSince) lowRateSince = now;
        } else lowRateSince.reset();
        const auto normalInterval = 1'000'000.0 / config.targetFps;
        const auto target = state != State::Probe && lowRateSince && now - *lowRateSince > 2s
            ? 1.5 * normalInterval : normalInterval;
        const auto step = normalInterval * elapsed.count() / 1'000'000.0;
        intervalUs += std::clamp(target - intervalUs, -step, step);
    }

    void startup()
    {
        if (traffic.appLimited) {
            startupRoundDelivery = 0;
            lastStartupRound = now;
            return;
        }
        if (now - lastStartupRound < std::max(sampler.srtt(), 25'000us)) return;
        lastStartupRound = now;
        const auto delivered = std::exchange(startupRoundDelivery, 0.0);
        stagnantRounds = delivered < 1.10 * previousStartupDelivery || delivered == 0 ? stagnantRounds + 1 : 0;
        previousStartupDelivery = delivered;
        if (delivered >= 0.85 * current) current = std::min(config.userCapBps, 1.5 * current);
        if (current >= config.userCapBps || stagnantRounds >= 3) enter(State::Cruise);
    }

    void resetDemand()
    {
        saturatedSince.reset();
        underfilledSince.reset();
    }

    bool shortWindowDip() const
    {
        return (!policerActive() || !nearPolicerCeiling()) && traffic.sentBps > 0
            && traffic.sustainedSentBps >= 0.60 * current;
    }

    bool sustainedDemand()
    {
        const double effectiveSent = effectiveSentBps();
        const bool eligible = current < config.userCapBps && sampler.queueDelay() <= probeQueueLimit();
        const bool loaded = !traffic.appLimited && effectiveSent >= 0.60 * current;
        if (eligible && loaded) {
            if (underfilledSince) {
                if (now - *underfilledSince <= 50ms) {
                    if (saturatedSince) *saturatedSince += now - *underfilledSince;
                } else {
                    saturatedSince.reset();
                    cleanProbes = 0;
                }
                underfilledSince.reset();
            }
            if (!saturatedSince) saturatedSince = now;
            return true;
        }

        // Pause the wait across a short frame trough, but never start a probe during it.
        if (eligible && (saturatedSince || underfilledSince) && shortWindowDip()) {
            if (!underfilledSince) underfilledSince = now;
            if (now - *underfilledSince <= 50ms) return false;
        }
        cleanProbes = 0;
        resetDemand();
        return false;
    }

    bool preparePolicerProbe(Time elapsed)
    {
        const bool recoveringPolicer = !nearPolicerCeiling();
        const bool abovePolicerCeiling = current >= policerCeiling;
        const bool policerNearBand = nearPolicerCeiling() && !abovePolicerCeiling;
        const bool approachingPolicer = policerNearBand && !atPolicerWall();
        const bool policerWallProbe = policerNearBand && atPolicerWall();
        const bool eligible = current < config.userCapBps && sampler.queueDelay() <= probeQueueLimit();
        if (!sustainedDemand()) {
            if (policerNearBand && eligible) {
                if (!policerSlowIdleSince) policerSlowIdleSince = now;
                if (now - *policerSlowIdleSince >= 5s) policerSlowProgress = 0us;
            } else {
                policerSlowProgress = 0us;
                policerSlowIdleSince.reset();
            }
            return false;
        }
        if (policerNearBand) {
            policerSlowIdleSince.reset();
            policerSlowProgress += std::min(elapsed, 200'000us);
        } else {
            policerSlowProgress = 0us;
            policerSlowIdleSince.reset();
        }
        Time wait = 750ms;
        if (policerWallProbe) wait = policerWallWait();
        else if (approachingPolicer) wait = 3s;
        else if (abovePolicerCeiling) wait = policerWallHits > 0 ? policerWallWait() : 2s;
        else if (recoveringPolicer && cleanProbes >= 2)
            wait = std::clamp(4 * sampler.srtt(), 50'000us, 750'000us);
        if ((policerNearBand ? policerSlowProgress : now - *saturatedSince) < wait) return false;
        const auto cap = (recoveringPolicer || approachingPolicer)
            ? std::min(config.userCapBps, 0.90 * policerCeiling) : config.userCapBps;
        const auto gain = policerWallProbe ? 1.06 : (approachingPolicer ? 1.08 : 1.12);
        probeRate = std::min(cap, current * gain);
        return true;
    }

    void cruise(Time elapsed)
    {
        if (policerActive()) {
            if (!preparePolicerProbe(elapsed)) return;
        } else {
            if (!sustainedDemand() || probeBackoffRemaining() > 0us) return;
            if (fec > 0 && now < fecProbeAfter) return;
            const auto wait = std::clamp(4 * sampler.srtt(), 50'000us, 750'000us);
            if (now - *saturatedSince < wait) return;
            constexpr std::array gains{1.12, 1.20, 1.30, 1.45};
            probeRate = std::min(config.userCapBps, current * gains[cleanProbes]);
        }
        sampler.beginProbe(now, effectiveSentBps());
        policerProbePeak = 0;
        probeSawLoss = false;
        enter(State::Probe);
    }

    void acceptPolicerProbe(Time duration)
    {
        const bool recovering = !nearPolicerCeiling();
        const bool lowQueue = sampler.queueDelay() <= lowQueueLimit();
        const bool followed = recovering && lowQueue
            && sampler.sustainedProbe(now, duration - duration / 3)
            && sampler.supplyFollowedProbe(current, probeRate);
        if (policerProbePeak >= 0.85 * probeRate || followed) {
            current = probeRate;
            cleanProbes = recovering && lowQueue ? std::min(3, cleanProbes + 1) : 0;
        } else if (policerProbePeak >= 1.03 * current) {
            current = std::min(probeRate, policerProbePeak);
            cleanProbes = 0;
        } else {
            cleanProbes = 0;
        }
    }

    void acceptOrdinaryProbe(Time duration)
    {
        if (!sampler.sustainedProbe(now, duration - duration / 3)) {
            cleanProbes = 0;
            return;
        }
        const auto delivered = sampler.probeDelivery();
        const bool lowQueue = sampler.queueDelay() <= lowQueueLimit();
        const bool followed = lowQueue && sampler.supplyFollowedProbe(current, probeRate);
        if (delivered < 0.85 * probeRate && !followed) {
            cleanProbes = 0;
            if (delivered < 1.03 * current) return;
            current = std::min(probeRate, delivered);
        } else {
            current = probeRate;
            cleanProbes = lowQueue ? std::min(3, cleanProbes + 1) : 0;
        }
        ordinaryRetryDelay = 0us;
    }

    void finishProbe(bool scatteredRandomLoss)
    {
        // Losing the trial alone invalidates the extra pacing, not the previously sustained rate.
        if (probeSawLoss) {
            rememberBurstCeiling(current, true, scatteredRandomLoss);
            rejectCongestedProbe();
            enter(State::Cruise);
            return;
        }
        const auto duration = probeDuration();
        if (!traffic.appLimited && now - stateSince < duration) return;
        bool pauseOnDip = false;
        if (sampler.queueDelay() > probeQueueLimit()) rejectCongestedProbe();
        else if (traffic.appLimited) {
            // Abort the trial without discarding earlier validated rounds on a single trough.
            if (shortWindowDip()) pauseOnDip = true;
            else cleanProbes = 0;
        } else if (policerActive()) acceptPolicerProbe(duration);
        else acceptOrdinaryProbe(duration);

        // Releasing the estimate does not validate a pacing increase.
        if (policerActive() && now - stateSince >= duration && policerProbePeak >= 0.50 * policerCeiling) {
            burstCeiling = std::max(burstCeiling, policerProbePeak);
            clearPolicer();
        }
        enter(State::Cruise);
        if (pauseOnDip) underfilledSince = now;
    }

    double totalPacingBps() const
    {
        switch (state) {
        case State::Startup: return 1.25 * current;
        case State::Drain: return std::max(minimumRate(), 0.85 * current);
        case State::Probe: return probeRate;
        case State::Cruise: return current;
        }
        return current;
    }

    double pacingBps() const
    {
        return reservedBps ? std::max(minimumRate(), totalPacingBps() - reservedBps) : totalPacingBps();
    }

    double alphaPayback() const
    {
        if (debtFrames == 0) return 1.0;
        const auto frameBytes = wireTarget() / (8.0 * config.targetFps);
        return std::clamp(1.0 - debt / (debtFrames * frameBytes), 0.60, 1.0);
    }

    double wireTarget() const
    {
        return reservedBps ? std::max(minimumRate(), totalWireTarget() - reservedBps) : totalWireTarget();
    }

    double totalWireTarget() const
    {
        if (state == State::Drain) return 0.80 * current;
        return std::max(state == State::Probe ? probeRate : current, idleBudget.targetBps());
    }
    double encoderBps() const
    {
        return std::max(minimumRate(), wireTarget() * payloadFraction() * alphaPayback());
    }

    double payloadFraction() const
    {
        const auto overhead = (config.ipv6 ? 84.0 : 64.0) / config.pathMtu + fec / (10.0 + fec);
        return 1 - overhead;
    }
};

EjyCc::EjyCc(Config config, Time now)
{
    if (!std::isfinite(config.userCapBps) || config.userCapBps <= 0 || !std::isfinite(config.initialBps)
        || !std::isfinite(config.minEncoderBps) || config.minEncoderBps <= 0 || config.targetFps == 0
        || config.targetFps > 1'000'000 || config.pathMtu <= (config.ipv6 ? 84u : 64u) || now < 0us)
        throw std::invalid_argument("Invalid EjyCC session configuration");
    impl_ = std::make_unique<Impl>(config, now);
}

EjyCc::~EjyCc() = default;

Time EjyCc::adjustedRtt(RttEcho echo)
{
    const auto elapsed = std::bit_cast<std::int32_t>(echo.nowUs - echo.sendUs);
    return std::max(100us, Time{static_cast<Time::rep>(elapsed) - echo.holdUs});
}

void EjyCc::onFeedback(Time now, const Feedback& feedback, const Traffic& traffic)
{
    impl_->advance(now, traffic, &feedback);
}

void EjyCc::tick(Time now, const Traffic& traffic)
{
    impl_->advance(now, traffic, nullptr);
}

void EjyCc::updateConfig(double userCapBps, unsigned targetFps, Time now)
{
    if (!std::isfinite(userCapBps) || userCapBps <= 0 || targetFps == 0 || targetFps > 1'000'000)
        throw std::invalid_argument("Invalid EjyCC session configuration");

    auto& d = *impl_;
    d.expirePolicer(now);
    const bool wasPolicer = d.policerActive();
    const auto previousCap = d.config.userCapBps;
    const auto previousFps = d.config.targetFps;
    d.config.userCapBps = userCapBps;
    d.config.targetFps = targetFps;
    if (targetFps != previousFps) {
        const auto nominalUs = 1'000'000.0 / targetFps;
        d.intervalUs = std::clamp(d.intervalUs * previousFps / targetFps, nominalUs, 1.5 * nominalUs);
    }

    if (userCapBps == previousCap) return;
    d.idleBudget.reset();
    const bool policyChanged = wasPolicer != d.policerActive();
    if (policyChanged) {
        d.policerWallHits = 0;
        d.ordinaryRetryDelay = 0us;
        if (d.policerActive()) d.fec = 0;
    }
    if (userCapBps < previousCap || policyChanged || !d.policerActive()) {
        if (userCapBps > previousCap) d.now = std::max(d.now, now);
        d.cleanProbes = 0;
        d.resetDemand();
        d.policerSlowProgress = 0us;
        d.policerSlowIdleSince.reset();
    }
    if (userCapBps < previousCap) {
        d.recoveryCeiling = std::min(d.recoveryCeiling, userCapBps);
        d.current = std::min(d.current, userCapBps);
    }
    // A probe must be evaluated under the same policy that started it.
    if ((d.state == State::Probe && (policyChanged || d.probeRate > userCapBps))
        || (d.state == State::Startup && d.current >= userCapBps)) {
        d.now = std::max(d.now, now);
        d.enter(State::Cruise);
    }
}

void EjyCc::setPathMtu(unsigned pathMtu)
{
    if (pathMtu <= (impl_->config.ipv6 ? 84u : 64u)) throw std::invalid_argument("Invalid EjyCC path MTU");
    impl_->config.pathMtu = pathMtu;
}

bool EjyCc::reserveWireRate(unsigned bitsPerSecond)
{
    auto& d = *impl_;
    const auto available = std::min({d.current, d.totalPacingBps(), d.totalWireTarget()});
    if (bitsPerSecond && (available - bitsPerSecond) * d.payloadFraction() < d.minimumRate()) return false;
    d.reservedBps = bitsPerSecond;
    return true;
}

RateDecision EjyCc::decision() const
{
    const auto& d = *impl_;
    return {d.state, d.signal, d.current, d.pacingBps(), d.sampler.deliveredBps(), d.burstCeiling,
            d.policerCeiling, d.sampler.minRtt(), d.sampler.srtt(), d.sampler.queueDelay(), d.policerActive(),
            10, d.fec, d.wireTarget(), d.encoderBps(), d.debt, d.alphaPayback(),
            Time{static_cast<Time::rep>(d.intervalUs)}, d.probeBackoffRemaining()};
}

BurstBudget EjyCc::burstBudget(bool idr, std::size_t frameWireBytes, double avgFrameWireBytes) const
{
    const auto& d = *impl_;
    const auto current = std::max(d.minimumRate(), d.current - d.reservedBps);
    if (d.state == State::Probe) return {0, d.pacingBps()};
    if (d.policerActive()) return {0, 1.05 * current};
    if (d.state == State::Drain || d.sampler.queueDelay() >= 8ms
        || (!idr && frameWireBytes <= 1.5 * avgFrameWireBytes)) return {0, d.pacingBps()};

    const auto cap = std::clamp(current * 0.040 / 8, 96.0 * 1024, 384.0 * 1024);
    const auto minRtt = d.sampler.minRtt();
    const auto peak = d.burstCeiling > 0
        ? std::min(2.5 * current, 1.35 * std::max(current, d.burstCeiling - d.reservedBps))
        : (minRtt > 0us && minRtt < 3ms ? 5.0 : 2.5) * current;
    return {static_cast<std::size_t>(cap), std::min(peak, 250'000'000.0)};
}

void EjyCc::recordBurst(std::size_t excessWireBytes)
{
    auto& d = *impl_;
    if (d.state == State::Drain || excessWireBytes == 0) return;
    if (d.sampler.queueDelay() >= 6ms || d.traffic.pending > 15ms || d.policerActive()) {
        d.debt += excessWireBytes;
        d.debtFrames = 5;
    }
}

void EjyCc::onFrameEncoded(const RateDecision& appliedBudget)
{
    auto& d = *impl_;
    if (d.debtFrames == 0 || appliedBudget.alphaPayback >= 1) return;
    const auto savedBytes = (1 - appliedBudget.alphaPayback) * appliedBudget.wireTargetBps /
        (8.0 * d.config.targetFps);
    d.debt = std::max(0.0, d.debt - savedBytes);
    // A single burst can reduce quality for at most five subsequent frames.
    if (--d.debtFrames == 0) d.debt = 0;
}
}
