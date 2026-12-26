module;
#include <QHostAddress>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QSslSocket>
#include <QUdpSocket>
#include <QUuid>

module kivovik.session;

import :state;
import :stream_log;
import std;

namespace kivovik {

void VideoDeviceInfo::record(const std::string& traceId, bool encoder, std::string_view stage, std::string_view error) const
{
    if (traceId.empty()) return;
    const auto format = settings.codec == VideoCodec::h264 ? "H.264" : settings.codec == VideoCodec::hevc ? "HEVC" : "AV1";
    QJsonObject event{{"event", "video_device"}, {"role", encoder ? "encoder" : "decoder"},
        {"stage", QString::fromLatin1(stage)}, {"adapterIndex", index}, {"adapterLuid", QString::number(luid)},
        {"vendor", QString::fromStdString(vendor)}, {"adapterName", QString::fromStdWString(name)},
        {"backend", QString::fromStdWString(backend)}, {"codecName", format},
        {"width", settings.display.width}, {"height", settings.display.height},
        {"chroma444", settings.chroma444}, {"nativeHevc444", settings.native444 && settings.codec == VideoCodec::hevc},
        {"nativeAv1High", settings.native444 && settings.codec == VideoCodec::av1},
        {"fpsLimit", settings.frameRate}, {"bitrateLimit", qint64(settings.bitrate)}};
    if (!error.empty()) event.insert("error", QString::fromUtf8(error));
    recordStreamEvent(encoder, traceId, std::move(event));
}

void session_detail::Context::startTrace(const QUuid& id)
{
    view.traceId = id.toString(QUuid::WithoutBraces).toStdString();
    lastFrame = Clock::now();
    udpTimings.emplace(incoming, view.traceId, lastFrame);
    const auto local = localAddress();
    QJsonObject start{{"event", "start"}, {"version", KIVOVIK_VERSION}, {"protocol", streamSessionVersion},
        {"localAddress", local.toString()}, {"peerAddress", peerAddress().toString()}};
    for (const auto& iface : QNetworkInterface::allInterfaces()) {
        if (std::ranges::any_of(iface.addressEntries(), [&](const auto& entry) { return entry.ip() == local; })) {
            start.insert("interface", iface.humanReadableName());
            start.insert("mtu", iface.maximumTransmissionUnit());
            break;
        }
    }
    if (const auto refresh = displayRefreshSettings(); !incoming && !refresh.isEmpty())
        start.insert("displayRefresh", refresh);
    recordStreamEvent(incoming, view.traceId, std::move(start));
}

void Session::recordCapturePickup(const CapturePickup& pickup, CaptureBackend backend)
{
    if (impl->udpTimings) impl->udpTimings->add(backend == CaptureBackend::dxgi ? "dxgi" : "wgc", impl->udpTimings->us(pickup.pickedAt), pickup.sourceUs,
                                               pickup.sourceDeltaUs, pickup.waited, pickup.replacedOlder,
                                               pickup.lastNotification == Clock::time_point{} ? -1 : impl->udpTimings->us(pickup.lastNotification),
                                               qint64(pickup.accumulatedFrames));
}

void Session::sampleStream(std::string_view hostState, int captureAgeMs, int emptyCaptures, int sessionLoopGapMs,
                           int mouseMessageAgeMs, std::optional<CapturePipelineStats> pipelineStats)
{
    auto& s = *impl;
    const auto now = Clock::now();
    QJsonObject sample{{"event", "sample"}, {"frame", s.frameNumber}, {"frameAgeMs", streamElapsedMs(s.lastFrame, now)},
        {"loopGapMs", sessionLoopGapMs}, {"pendingSendMs", s.videoSender ? s.videoSender->pendingMs() : 0.0},
        {"encrypted", s.view.videoEncrypted}, {"fpsLimit", s.view.videoSettings.frameRate},
        {"bitrateLimit", static_cast<qint64>(s.view.videoSettings.bitrate - s.view.audioReservedBps)}, {"codec", std::to_underlying(s.view.videoSettings.codec)}};
    sample.insert("transport", "ejystream-v2");
    sample.insert("inputCaptured", s.incoming ? s.remoteCaptured : s.view.capture == CaptureState::captured);
    if (s.incoming) {
        if (s.remoteCaptured) {
            sample.insert("cursorTurn", s.hostTurn == GameTurnMode::controllerCurve);
            sample.insert("rawTurn", s.hostTurn == GameTurnMode::raw);
            std::unique_lock lock(s.playbackMutex, std::try_to_lock);
            if (lock && s.mouseTimings) s.mouseTimings->flush();
        }
        const int playbackUs = s.maxInputPlaybackUs.exchange(-1);
        if (playbackUs >= 0) sample.insert("inputPlaybackMaxUs", playbackUs);
    } else {
        sample.insert("inputAcquiring", s.view.capture == CaptureState::acquiring);
        if (mouseMessageAgeMs >= 0) sample.insert("mouseMessageAgeMaxMs", mouseMessageAgeMs);
        const int queueUs = s.input.takeMaxQueueWaitUs();
        if (queueUs >= 0) sample.insert("inputQueueMaxUs", queueUs);
    }
    sample.insert("roiEnabled", s.view.videoSettings.roiEnabled);
    sample.insert("allowEncodeSkipping", s.view.videoSettings.allowEncodeSkipping);
    sample.insert("packetLossPercent", s.view.videoPacketLossPercent ? QJsonValue(*s.view.videoPacketLossPercent) : QJsonValue());
    if (s.view.audioActive) {
        sample.insert("audioStream", int(s.audioSequence));
        sample.insert("audioBitrate", int(audio::profile(s.view.audioQuality).bitrate));
        sample.insert("audioParity", int(s.audioMetrics.parity));
        if (s.incoming && s.audioMetrics.deviceTime != Clock::time_point{})
            sample.insert("audioCaptureAgeUs", qint64((now - s.audioMetrics.deviceTime) / std::chrono::microseconds(1)));
        if (s.incoming && s.audioMetrics.rawDeviceTime != Clock::time_point{})
            sample.insert("audioRawCaptureAgeUs", qint64((now - s.audioMetrics.rawDeviceTime) / std::chrono::microseconds(1)));
        if (s.incoming && s.lastAudioMark != Clock::time_point{})
            sample.insert("audioMarkAgeMs", streamElapsedMs(s.lastAudioMark, now));
        if (!s.incoming) {
            sample.insert("audioWireKbps", int(s.view.audioWireKbps));
            sample.insert("audioSettled", qint64(s.view.audioSettled));
            sample.insert("audioMissing", qint64(s.view.audioMissing));
            sample.insert("audioRecovered", qint64(s.view.audioRecovered));
            sample.insert("audioPlcMs", qint64(s.view.audioPlcMs));
            sample.insert("audioLate", qint64(s.view.audioLate));
            sample.insert("audioUnderruns", qint64(s.view.audioUnderruns));
            sample.insert("audioBufferMs", s.view.audioBufferMs);
            sample.insert("audioCorrectionPpm", s.view.audioCorrectionPpm);
            if (s.view.audioOffsetMs) sample.insert("audioEstimatedOffsetMs", *s.view.audioOffsetMs);
        }
    }
    if (s.incoming) {
        if (s.videoSender) {
            const auto stats = s.videoSender->stats();
            sample.insert("pathMtu", s.videoSender->mtu());
            sample.insert("gsoBatches", qint64(stats.gsoBatches));
            sample.insert("gsoShortTailBatches", qint64(stats.gsoShortTailBatches));
            sample.insert("retxPackets", qint64(stats.retxPackets));
            sample.insert("pmtuFallbacks", qint64(stats.pmtuFallbacks));
            sample.insert("mediaRttMs", qint64(s.mediaRtt.count()));
            if (s.congestionControl)
                sample.insert("srttMs", qint64(s.congestionControl->decision().smoothedRtt.count() / 1000));
        }
        if (s.congestionControl) {
            const auto rate = s.congestionControl->decision();
            const auto traffic = s.videoTraffic();
            sample.insert("deliveredBps", qint64(rate.deliveredBps));
            sample.insert("burstCeilingBps", qint64(rate.burstCeilingBps));
            sample.insert("probeBackoffMs", qint64(rate.probeBackoffRemaining.count() / 1000));
            sample.insert("policerDetected", rate.policerDetected);
            sample.insert("policerCeilingBps", qint64(rate.policerCeilingBps));
            sample.insert("appLimited", traffic.appLimited);
            sample.insert("awaitingAck", traffic.awaitingAck);
            sample.insert("fecParityPerGroup", int(rate.fecM));
            sample.insert("pacingBps", qint64(rate.pacingBps));
            sample.insert("wireTargetBps", qint64(rate.wireTargetBps));
            sample.insert("encoderBudgetBps", qint64(rate.encoderBps));
            sample.insert("audioReservedBps", qint64(s.view.audioReservedBps));
            if (s.view.audioReservedBps) {
                const auto& audio = s.audioMetrics;
                sample.insert("audioDataBytes", qint64(audio.sentData));
                sample.insert("audioParityBytes", qint64(audio.sentParity));
                sample.insert("audioFeedbackBytes", qint64(audio.feedbackBytes));
                sample.insert("audioDeliveredBps", qint64(audio.deliveredBps));
                sample.insert("audioMissing", qint64(audio.received.missing));
                sample.insert("audioRecovered", qint64(audio.received.recovered));
                sample.insert("audioPlcMs", qint64(audio.received.plcMs));
                sample.insert("audioLateParity", qint64(audio.received.lateParity));
            }
            sample.insert("sustainablePacingBps", qint64(rate.currentBps) - s.view.audioReservedBps);
            sample.insert("sentWireBps", qint64(s.sentBps));
            sample.insert("targetBitrate", qint64(rate.encoderBps));
            sample.insert("congestionState", std::to_underlying(rate.state));
            sample.insert("queueDelayUs", qint64(rate.queueDelay.count()));
            sample.insert("burstDebtBytes", rate.burstDebtBytes);
        }
        if (pipelineStats) {
            sample.insert("pipelinePreprocessed", qint64(pipelineStats->preprocessed));
            sample.insert("pipelineOverwritten", qint64(pipelineStats->overwritten));
            sample.insert("drsTier", int(pipelineStats->drsTier));
        }
        sample.insert("state", QString::fromLatin1(hostState));
        sample.insert("captureAgeMs", captureAgeMs);
        sample.insert("emptyCaptures", emptyCaptures);
        s.hostSample = sample;
    } else {
        if (s.videoReceiver) {
            const auto stats = s.videoReceiver->stats();
            s.view.partialFrameBytes = stats.partialFrameBytes;
            s.view.expectedFrameBytes = stats.expectedFrameBytes;
            sample.insert("pathMtu", s.videoReceiver->mtu());
            sample.insert("mediaRttMs", qint64(stats.rtt.count() / 1000));
            sample.insert("receivedPackets", qint64(stats.packets));
            sample.insert("settledPackets", qint64(stats.settledPackets));
            sample.insert("missingPackets", qint64(stats.lostPackets));
            sample.insert("authFailures", qint64(stats.authFailures));
            sample.insert("fecRecoveredPackets", qint64(stats.repaired));
            sample.insert("missingShards", qint64(stats.missingShards));
            sample.insert("lostFrames", qint64(stats.lostFrames));
        }
        sample.insert("controlRttMs", s.view.videoRoundTrip ? s.view.videoRoundTrip->count() / 1000 : -1);
        sample.insert("wireBps", static_cast<qint64>(s.wireBps));
        sample.insert("pingPendingMs", s.outstandingVideoPing ? streamElapsedMs(s.lastVideoPing, now) : 0);
        sample.insert("receivedBps", static_cast<qint64>(s.view.receivedVideoBitsPerSecond.value_or(0)));
    }
    recordStreamEvent(s.incoming, s.view.traceId, std::move(sample));
}

void Session::recordSignInSwap(std::string_view id, std::uint32_t frame, std::chrono::steady_clock::time_point at)
{
    if (impl->view.traceId == id && impl->udpTimings)
        impl->udpTimings->add("sign_in_swap", frame, impl->udpTimings->us(at));
}

void Session::reportPresentation(const PresentationTiming& timing, std::string_view eventName)
{
    auto& s = *impl;
    if (s.view.state != SessionState::controlling || s.view.traceId.empty()) return;
    const auto& frame = timing.frame;
    QJsonObject event{{"event", QString::fromLatin1(eventName)}, {"frame", frame.number},
        {"stage", QString::fromLatin1(timing.longestStage())}, {"bytes", timing.bytes}, {"encodeMs", timing.encodeMs},
        {"width", timing.width}, {"height", timing.height}, {"keyFrame", static_cast<int>(timing.keyFrame)},
        {"hardwareEncode", static_cast<int>(timing.hardwareEncode)}, {"hardwareDecode", static_cast<int>(timing.hardwareDecode)},
        {"arrivalGapMs", frame.arrivalGapMs}, {"assembleMs", frame.assembleMs}, {"receiverQueueMs", timing.receiverQueueMs},
        {"guiPickupMs", timing.guiPickupMs}, {"decoderQueueMs", timing.decoderQueueMs},
        {"decodeWorkMs", timing.decodeWorkMs}, {"uiWaitMs", timing.uiWaitMs}, {"outputGapMs", timing.outputGapMs},
        {"swapWaitMs", timing.swapWaitMs}, {"fpsLimit", s.view.videoSettings.frameRate},
        {"controlRttMs", s.view.videoRoundTrip ? s.view.videoRoundTrip->count() / 1000 : -1},
        {"encrypted", static_cast<int>(s.view.videoEncrypted)}};
    if (!timing.error.empty()) event.insert("error", QString::fromStdString(timing.error));
    event.insert("pacingBacklogMs", timing.pacingBacklogMs);
    event.insert("presentationWaitMs", timing.presentationWaitMs);
    event.insert("compressedWaitMs", timing.compressedWaitMs);
    event.insert("readyWaitMs", timing.readyWaitMs);
    event.insert("queuedFrames", timing.queuedFrames);
    event.insert("encodeUs", qint64(timing.encodeUs));
    event.insert("decodeUs", qint64(timing.decodeUs));
    if (timing.pacingSkipped) event.insert("pacingSkipped", timing.pacingSkipped);
    if (timing.skippedOutputFrames) event.insert("skippedOutputFrames", timing.skippedOutputFrames);
    if (frame.host) {
        const auto& host = *frame.host;
        event.insert("sendGapMs", host.sendGapMs);
        event.insert("captureWorkMs", host.captureWorkMs);
        event.insert("sourceGapMs", host.sourceGapMs);
        if (const int sourceGap = timing.confirmedSourceGapMs())
            event.insert("outputGapBeyondSourceMs", std::max(0, timing.outputGapMs - sourceGap));
        event.insert("sendQueueWaitMs", host.sendQueueWaitMs);
        event.insert("emptyCaptures", host.emptyCaptures);
        event.insert("imagesWithoutOutput", host.imagesWithoutOutput);
        event.insert("socketQueueBytes", host.socketQueueBytes);
    }
    recordStreamEvent(false, s.view.traceId, event);
    if (eventName == "stall" && frame.number > 0) {
        event.remove("event");
        event.insert("type", "streamStall");
        s.sendControl(std::move(event));
    }
}
}
