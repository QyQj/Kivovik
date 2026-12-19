module;
#include <QJsonObject>

module kivovik.session;

import :state;
import :stream_log;
import kivovik.audio_transport;
import std;

namespace kivovik {
using namespace std::chrono_literals;

void session_detail::Context::sendAudioMark(const EncodedVideoFrame& frame, std::uint32_t number, Clock::time_point now)
{
    if (now - lastAudioMark < 1s || !sound) return;
    auto captured = Clock::time_point{};
    if (frame.pipelineTiming && frame.pipelineTiming->reused) return;
    if (frame.pipelineTiming && frame.pipelineTiming->sourceUs > 0)
        captured = Clock::time_point{std::chrono::microseconds(frame.pipelineTiming->sourceUs)};
    else if (frame.encodeTiming)
        captured = frame.encodeTiming->captured;
    // Capture maps samples to this host's steady clock before they reach the session.
    const auto at = audioMetrics.deviceTime;
    if (at == Clock::time_point{} || captured == Clock::time_point{} || now - captured > 250ms
        || captured > now || std::chrono::abs(now - at) > 250ms) return;
    const auto deltaUs = std::chrono::duration_cast<std::chrono::microseconds>(captured - at).count();
    const auto sample = qint64(audioMetrics.deviceSample) + deltaUs * 48 / 1000;
    if (sample < 0) return;
    // Transmit a correspondence, never compare clock epochs across machines.
    sendControl({{"type", "audioMark"}, {"id", int(audioSequence)}, {"frame", qint64(number)}, {"sample", sample}});
    lastAudioMark = now;
}

void session_detail::Context::sampleAudio(Clock::time_point now)
{
    audioMetrics = sound->metrics();
    view.audioPlaying = now - audioMetrics.lastAudible < 150ms;
    view.audioParity = audioMetrics.parity;
    if (view.audioSync) {
        view.audioOffsetMs = view.audioSync->measure(now, audioMetrics.deviceSample, audioMetrics.deviceTime);
        sound->setBufferTarget(view.audioSync->targetMs());
    }
    const auto& r = audioMetrics.received;
    if (audioSampleAt == Clock::time_point{}) audioSampleAt = now;
    const auto elapsed = now - audioSampleAt;
    if (elapsed < 250ms) return;
    view.audioBufferMs = audioMetrics.bufferMs;
    view.audioCorrectionPpm = audioMetrics.correctionPpm;
    view.audioSettled = r.settled;
    view.audioMissing = r.missing;
    view.audioRecovered = r.recovered;
    view.audioPlcMs = r.plcMs;
    view.audioLate = r.late;
    view.audioUnderruns = r.underruns;
    const auto bytes = r.dataBytes + r.parityBytes;
    view.audioWireKbps = unsigned((bytes - lastAudioBytes) * 8 / (elapsed / 1ms));
    lastAudioBytes = bytes;
    audioSampleAt = now;
}

void session_detail::Context::retryAudio(bool notify, const QString& reason)
{
    // A temporary failure must not change the user's playback choice.
    audioRetryDelay = std::clamp(audioRetryDelay * 2, 500ms, 4000ms);
    recordStreamEvent(false, view.traceId, {{"event", "audio_retry"}, {"audioStream", int(audioSequence)},
        {"reason", reason}, {"delayMs", int(audioRetryDelay.count())}});
    stopAudio(notify, reason == "device" ? L"声音设备暂不可用，正在重试…" :
              reason == "budget" ? L"带宽不足，正在等待恢复…" : L"正在重新连接声音…");
    audioRetryAt = Clock::now() + audioRetryDelay;
}
}
