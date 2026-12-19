module;
#include <QJsonObject>

module kivovik.session;

import :state;
import kivovik.audio_transport;
import kivovik.congestion;
import kivovik.stream_transport;
import std;

namespace kivovik {
using namespace std::chrono_literals;

bool session_detail::Context::adjustAudio(Clock::time_point now)
{
    if (!view.adaptiveAudio) return congestionControl->reserveWireRate(view.audioReservedBps);
    const auto previous = audioMetrics.received.sequence;
    audioMetrics = sound->metrics();
    const auto& report = audioMetrics.received;
    const auto decision = congestionControl->decision();
    const auto current = audio::Allocation{view.audioQuality, view.audioParity};
    auto next = current;
    const auto reserve = [&](audio::Allocation choice) {
        return audio::wireRate(sound->ipv6(), choice.quality, choice.parity);
    };
    if (previous != report.sequence && now - audioMetrics.receivedAt <= 1s) {
        const bool congested = decision.state == congestion::State::Drain || decision.policerDetected
            || decision.queueDelay > 25ms || videoSender->pendingMs() > 25;
        const bool room = !congested && decision.signal == congestion::CongestionSignal::None
            && decision.queueDelay < 12ms && videoSender->pendingMs() < 12;
        next = audioAdaptation.update(report, current, hostAudioTarget, congested, room);
    }
    // Check availability on every tick, including a reduction of the video cap
    // between reports. An unsuccessful upgrade leaves the prior budget intact.
    if (!congestionControl->reserveWireRate(reserve(next))) {
        next = current;
        while (!congestionControl->reserveWireRate(reserve(next))) {
            if (next.parity) --next.parity;
            else if (next.quality > audio::Quality::smooth)
                next.quality = audio::Quality(std::to_underlying(next.quality) - 1);
            else return false;
        }
    }
    if (next.quality != current.quality) {
        restartAudio(next.quality);
        return true;
    }
    // A reduction takes effect at the next group. Keep the last transmitted
    // level reserved until then, provided the path still accommodates it.
    auto rate = reserve(next);
    if (audioMetrics.parity > next.parity) {
        const auto pending = reserve({next.quality, audioMetrics.parity});
        if (congestionControl->reserveWireRate(pending)) rate = pending;
    }
    if (view.audioReservedBps != rate) {
        view.audioReservedBps = rate;
        applyCongestionDecision();
    }
    if (next.parity != current.parity) {
        view.audioParity = next.parity;
        sound->setParity(next.parity);
    }
    return true;
}
}
