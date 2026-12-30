module;
#include <QJsonObject>

module kivovik.session;

import :state;
import std;

namespace kivovik {
using namespace std::chrono_literals;

void session_detail::Context::sampleVideo(Clock::time_point now)
{
    if (!videoReceiver) return;
    if (videoPaused) {
        while (videoReceiver->takeFrame()) {}
    }
    const auto interval = std::chrono::duration_cast<std::chrono::microseconds>(now - videoSampleStart);
    if (outstandingVideoPing && now - lastVideoPing >= controlTimeout) {
        outstandingVideoPing = 0;
        view.videoRoundTrip.reset();
    }
    if (interval < keepAliveInterval) return;
    const auto stats = videoReceiver->stats();
    view.receivedVideoBitsPerSecond = std::exchange(receivedVideoBytes, 0) * 8'000'000 / interval.count();
    wireBps = static_cast<unsigned>((stats.wireBytes - std::exchange(previousRxBytes, stats.wireBytes)) * 8'000'000 / interval.count());
    const auto settled = stats.settledPackets - std::exchange(previousSettled, stats.settledPackets);
    const auto lost = stats.lostPackets - std::exchange(previousLost, stats.lostPackets);
    if (settled) view.videoPacketLossPercent = 100.0 * lost / settled;
    else view.videoPacketLossPercent.reset();
    videoSampleStart = now;
    if (!outstandingVideoPing) {
        lastVideoPing = now;
        outstandingVideoPing = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
        sendControl({{"type", "ping"}, {"probe", outstandingVideoPing}});
    }
}

bool session_detail::Context::updateVideoTransport(Clock::time_point now)
{
    videoReady = videoSender ? videoSender->videoReady() : videoReceiver && videoReceiver->videoReady();
    if (videoReceiver)
        view.videoReceiveState = videoReady ? VideoReceiveState::ready : VideoReceiveState::connecting;
    if (desktopStarted && !videoReady && now >= videoSetupDeadline) {
        transportLost(L"视频 UDP 连接超时，请检查两端防火墙。");
        return false;
    }
    if (videoSender && videoReady) {
        congestionControl->setPathMtu(videoSender->mtu());
        const auto traffic = videoTraffic();
        congestionControl->tick(std::chrono::duration_cast<congestion::Time>(now.time_since_epoch()), traffic);
        congestionControl->recordBurst(videoSender->takeBurstExcess());
        sentBps = std::max(0., traffic.sentBps - audioMetrics.sentBps);
        if (now - lastFeedback >= 2s) view.videoPacketLossPercent.reset();
        applyCongestionDecision();

        // No successor will expose a completely lost final picture on a still desktop.
        // Allow for pacing and the 20 ms feedback interval before sending one control hint.
        if (!unconfirmedVideoTail) return true;
        if (videoPaused || recoveryRequest || unconfirmedVideoTail == confirmedFrameId) {
            unconfirmedVideoTail = 0;
        } else if (traffic.pending > 0us) {
            videoDrainedAt = {};
        } else if (videoDrainedAt == Clock::time_point{}) {
            videoDrainedAt = now;
        } else if (now - videoDrainedAt >= std::max(80ms, mediaRtt * 2 + 25ms)) {
            const auto tail = std::exchange(unconfirmedVideoTail, 0u);
            if (udpTimings) udpTimings->add("video_tail", tail, udpTimings->us(now));
            sendControl({{"type", "ping"}, {"videoTail", qint64(tail)}});
            return transport != nullptr;
        }
    }
    return true;
}
}
