module;
#include <QHostAddress>
#include <QJsonObject>
#include <QSslSocket>

module kivovik.session;

import :state;
import :stream_log;
import kivovik.transport;
import kivovik.stream_transport;
import std;

namespace kivovik {

void session_detail::Context::configureCongestion(const VideoSettings& settings, Clock::time_point now)
{
    const auto fps = static_cast<unsigned>(settings.frameRate);
    const auto nowUs = std::chrono::duration_cast<congestion::Time>(now.time_since_epoch());
    if (congestionControl) {
        if (congestionConfig.userCapBps == settings.bitrate && congestionConfig.targetFps == fps) return;
        congestionControl->updateConfig(double(settings.bitrate), fps, nowUs);
        congestionConfig.userCapBps = settings.bitrate;
        congestionConfig.targetFps = fps;
    } else {
        congestionConfig = {.userCapBps = double(settings.bitrate), .initialBps = 12'000'000.0,
            .minEncoderBps = double(minEncoderBitrate), .pathMtu = videoSender->mtu(), .targetFps = fps,
            .ipv6 = localAddress().protocol() == QAbstractSocket::IPv6Protocol};
        congestionControl.emplace(congestionConfig, nowUs);
        previousCongestionDecision = congestionControl->decision();
    }
    applyCongestionDecision();
}

void session_detail::Context::applyCongestionDecision()
{
    const auto decision = congestionControl->decision();
    videoSender->setPacingRate(decision.pacingBps);
    videoSender->setFec(decision.fecK, decision.fecM);

    const auto previous = std::exchange(previousCongestionDecision, decision);
    const bool probeTransition = (previous.state == congestion::State::Probe) != (decision.state == congestion::State::Probe);
    const bool ceilingChanged = std::abs(decision.policerCeilingBps - previous.policerCeilingBps)
        > 0.01 * previous.policerCeilingBps;
    const bool enteredDrain = previous.state != congestion::State::Drain && decision.state == congestion::State::Drain;
    const bool congested = decision.signal != congestion::CongestionSignal::None;
    const bool congestionReduction = congested && decision.currentBps < previous.currentBps;
    const bool logTransition = probeTransition || previous.policerDetected != decision.policerDetected
        || ceilingChanged || enteredDrain || congestionReduction;
    // At the video floor a fresh overload cannot lower the encoder budget any further.
    const bool congestedAtFloor = congested && decision.state == congestion::State::Drain
        && decision.currentBps <= std::min(congestionConfig.minEncoderBps, congestionConfig.userCapBps);
    if (logTransition || congestedAtFloor) {
        const auto traffic = videoSender->traffic(previous.currentBps);
        if ((congestionReduction || congestedAtFloor) && !videoPaused && !traffic.appLimited)
            videoBackoffAt = Clock::now();
        if (!logTransition) return;
        recordStreamEvent(true, view.traceId, {{"event", "cc_transition"},
            {"fromState", std::to_underlying(previous.state)}, {"toState", std::to_underlying(decision.state)},
            {"signal", std::to_underlying(decision.signal)}, {"currentBps", qint64(decision.currentBps)},
            {"pacingBps", qint64(decision.pacingBps)}, {"wireTargetBps", qint64(decision.wireTargetBps)},
            {"encoderBudgetBps", qint64(decision.encoderBps)},
            {"deliveredBps", qint64(decision.deliveredBps)}, {"burstCeilingBps", qint64(decision.burstCeilingBps)},
            {"probeBackoffMs", qint64(decision.probeBackoffRemaining.count() / 1000)},
            {"policerDetected", decision.policerDetected}, {"policerCeilingBps", qint64(decision.policerCeilingBps)},
            {"rttMs", qint64(mediaRtt.count())}, {"minRttMs", qint64(decision.minRtt.count() / 1000)},
            {"srttMs", qint64(decision.smoothedRtt.count() / 1000)}, {"queueDelayUs", qint64(decision.queueDelay.count())},
            {"appLimited", videoPaused || traffic.appLimited}, {"awaitingAck", traffic.awaitingAck}});
    }
}

congestion::Traffic session_detail::Context::videoTraffic() const
{
    const auto videoTarget = std::max(1.0, congestionControl->decision().currentBps - view.audioReservedBps);
    auto traffic = videoSender->traffic(videoTarget);
    // Preserve the video-only appLimited/awaitingAck decisions on a static desktop.
    traffic.sentBps += audioMetrics.sentBps;
    traffic.sustainedSentBps += audioMetrics.sustainedBps;
    traffic.videoPaused = videoPaused;
    if (videoPaused) traffic.appLimited = true;
    traffic.drsAtLowestTier = drsAtLowestTier;
    return traffic;
}

void session_detail::Context::readMediaReport(const stream::SenderFeedback& feedback)
{
    const auto now = Clock::now();
    const auto& report = feedback.wire;
    if (report.lastCompletedFrame && (!confirmedFrameId ||
        stream::wrappedDifference(report.lastCompletedFrame, confirmedFrameId) > 0))
        confirmedFrameId = report.lastCompletedFrame;
    lastFeedback = now;
    if (feedback.rtt) mediaRtt = std::chrono::ceil<std::chrono::milliseconds>(*feedback.rtt);
    const auto count = feedback.receivedPackets + feedback.lostPackets;
    if (count) view.videoPacketLossPercent = 100.0 * feedback.lostPackets / count;
    const auto traffic = videoTraffic();
    auto delivery = feedback.delivery;
    if (delivery.bytes && !traffic.appLimited && audioMetrics.deliveredBps > 0) {
        // Project the latest receiver byte delta onto the video delivery span.
        // Never feed an audio-only sample, RTT, loss sequence or ACK into video.
        const auto span = std::max(delivery.ackElapsed, delivery.sendElapsed);
        delivery.bytes += std::uint64_t(audioMetrics.deliveredBps * span.count() / 8'000'000.);
    }
    congestionControl->onFeedback(std::chrono::duration_cast<congestion::Time>(now.time_since_epoch()),
        {.rtt = feedback.rtt, .delivery = delivery, .groups = feedback.groups,
         .receivedPackets = feedback.receivedPackets, .lostPackets = feedback.lostPackets,
         .maxLossRun = feedback.maxLossRun, .latestLostSeq = feedback.latestLostSeq,
         .highestSentSeq = feedback.highestSentSeq}, traffic);
    congestionControl->recordBurst(videoSender->takeBurstExcess());
    applyCongestionDecision();
    if (udpTimings) udpTimings->add("feedback_window", udpTimings->us(feedback.receivedAt),
        200'000, count, feedback.lostPackets, report.totalRepaired);
}

void session_detail::Context::onVideoLoss(stream::LossRecoverPayload loss)
{
    if (videoPaused) return;
    if (!recoveryRequest || recoveryRequest->lastCompletedFrame || !loss.lastCompletedFrame)
        recoveryRequest = loss;
    recordStreamEvent(true, view.traceId, {{"event", "key_request"},
        {"lostFrame", qint64(loss.lostFrameId)}, {"lastCompletedFrame", qint64(loss.lastCompletedFrame)}});
}
}
