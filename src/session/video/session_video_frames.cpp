module;
#include <QJsonObject>

module kivovik.session;

import :state;
import :regional_rectangles;
import :stream_log;
import kivovik.transport;
import kivovik.stream_transport;
import std;

namespace kivovik {
namespace {
using namespace std::chrono_literals;
// Without the extension, wire codec 3 remains AVC444. With it, 0/1 are native AV1/HEVC
// and 2/3 are paired AV1/HEVC. Older peers never negotiate extended codec 0.
constexpr unsigned char nativeAv1WireCodec = 0;
constexpr unsigned char extended444Flag = 0x80;
constexpr unsigned char streamStartFlag = 0x40;
constexpr unsigned char codecFlags = 0x0c;
constexpr unsigned char avc444WireCodec = 3;
constexpr unsigned char hardwareFlag = 0x10;
constexpr unsigned char localCursorFlag = 0x20;
// v19 retains the 24-byte header. This tag distinguishes gap diagnostics from ordinary prep timing.
constexpr std::uint32_t sourceGapTag = 0x8000'0000u;

qint64 nextVideoFrameNumber(qint64 number)
{
    ++number;
    if (!static_cast<std::uint32_t>(number)) ++number;
    return number;
}
}

std::optional<EncodedVideoFrame> session_detail::Context::receiveFrame(stream::TransportFrame record)
{
    const auto& header = record.header;
    const auto flags = header.codecFlags;
    const auto wireCodec = (flags & codecFlags) >> 2;
    const bool extended = flags & extended444Flag;
    const bool nativeAv1 = extended && wireCodec == nativeAv1WireCodec;
    const bool native = nativeAv1 || (extended && wireCodec == std::to_underlying(VideoCodec::hevc));
    const bool chroma444 = extended || wireCodec == avc444WireCodec;
    const bool paired = chroma444 && !native;
    const auto codec = nativeAv1 ? VideoCodec::av1
        : wireCodec == avc444WireCodec ? (extended ? VideoCodec::hevc : VideoCodec::h264)
        : static_cast<VideoCodec>(wireCodec);
    const auto width = header.encodedWidth, height = header.encodedHeight;
    const auto sourceWidth = header.sourceWidth, sourceHeight = header.sourceHeight;
    const auto length = record.bytes.size();
    if (header.fps < minDesktopFrameRate || header.fps > maxDesktopFrameRate || length > maxDesktopFrameBytes
        || codec > VideoCodec::av1 || !(decoderFormats & codecBit(codec))
        || ((flags & streamStartFlag) && !record.isIdr())
        || (record.isLtrRecovery() && (codec != VideoCodec::h264 || chroma444 || !(flags & hardwareFlag)))
        || (chroma444 && !(flags & hardwareFlag))
        || (paired && !(hardwareDecoders.paired444Codecs & codecBit(codec)))
        || (native && !(hardwareDecoders.native444Codecs & codecBit(codec)))
        || (length ? (!validVideoSize(width, height) || !validVideoSize(sourceWidth, sourceHeight)
                || width > sourceWidth || height > sourceHeight)
            : (width || height || sourceWidth || sourceHeight || flags || header.encodeTimeUs))) {
        finish(L"收到无效的 UDP 视频帧。");
        return {};
    }
    const auto now = Clock::now();
    frameNumber = record.frameId;
    receivedVideoBytes += length;
    const bool recovery = requireIdr ? record.isIdr() : record.isRecovery();
    if (videoPaused || (waitingForKey && length && !recovery)) return {};

    EncodedVideoFrame frame{width, height, std::move(record.bytes), record.isIdr(),
        flags & hardwareFlag ? VideoEncoder::hardware : VideoEncoder::software,
        bool(flags & streamStartFlag), codec, header.encodeTimeUs, bool(flags & localCursorFlag), header.fps};
    frame.sourceWidth = sourceWidth;
    frame.sourceHeight = sourceHeight;
    frame.chroma444 = chroma444;
    frame.native444 = native;
    frame.ltrRecovery = record.isLtrRecovery();
    if (paired && (!regionalRects.expand(frame, advertisedRegionalRects) || !frame.chromaSubframes())) {
        waitingForKey = requireIdr = true;
        videoReceiver->requestRecovery(record.frameId);
        return {};
    }
    if (recovery && waitingForKey) {
        recordStreamEvent(false, view.traceId, {{"event", "key_recovery"}, {"frame", frameNumber}});
        waitingForKey = requireIdr = false;
        decoderRefreshAt = {};
    }
    if (!length) waitingForKey = requireIdr = true;
    frame.timing.number = frameNumber;
    frame.timing.receivedAt = record.completedAt;
    frame.timing.dequeuedAt = now;
    frame.timing.assembleMs = streamElapsedMs(record.firstPacket, record.completedAt);
    frame.timing.arrivalGapMs = streamElapsedMs(lastFrame, record.completedAt);
    auto& hostTiming = frame.timing.host.emplace();
    const bool sourceGapReported = (header.prepTimeUs & sourceGapTag) != 0;
    const auto prepUs = sourceGapReported ? header.prepTimeUs & 0xffff : header.prepTimeUs;
    hostTiming.sendGapMs = sourceGapReported ? static_cast<int>(header.captureToEnqueueUsSat) : -1;
    hostTiming.sourceGapMs = sourceGapReported ? static_cast<int>((header.prepTimeUs & ~sourceGapTag) >> 16) : 0;
    hostTiming.captureWorkMs = static_cast<int>((std::uint64_t(prepUs) + header.encodeTimeUs) / 1000);
    lastFrame = record.completedAt;
    if (udpTimings) udpTimings->add("take", frameNumber, udpTimings->us(record.firstPacket), udpTimings->us(now),
        udpTimings->us(record.completedAt), record.firstSendUs ? std::int64_t(*record.firstSendUs) : -1);
    return frame;
}

void Session::onDesktopFrame(std::function<void()> ready) { impl->frameReady = std::move(ready); }

bool Session::readyForDesktopCapture(std::chrono::milliseconds) const
{
    if (!needsDesktopFrame()) return false;
    const auto fps = impl->view.videoSettings.frameRate;
    return impl->videoSender->pendingMs() <= 1200.0 / fps;
}

bool Session::needsDesktopFrame() const
{
    return impl->desktopStreamActive() && impl->videoSender->hasSpace();
}

void Session::sendDesktopFrame(const EncodedVideoFrame& frame)
{
    if (!impl->desktopStreamActive()) return;
    impl->unconfirmedVideoTail = 0;
    if (frame.appliedBudget) impl->congestionControl->onFrameEncoded(*frame.appliedBudget);
    if (frame.rejectedBytes || frame.bytes.size() > maxDesktopFrameBytes) {
        impl->videoSender->discardForRecovery();
        recordStreamEvent(true, impl->view.traceId, {{"event", "oversized_video_frame"},
            {"bytes", qint64(std::max(frame.rejectedBytes, frame.bytes.size()))}, {"limitBytes", qint64(maxDesktopFrameBytes)}});
        return;
    }
    const auto views = frame.chromaSubframes();
    if (frame.pairedChroma() && (!views || (!frame.chromaTileMaps().empty()
        && !(impl->peerRegional444Codecs & codecBit(frame.codec))))) {
        impl->videoSender->discardForRecovery();
        return;
    }
    const bool available = !frame.bytes.empty();
    const auto now = Clock::now();
    const auto fps = impl->view.videoSettings.frameRate;
    const auto timing = frame.timing.host.value_or(HostFrameTiming{});
    const auto wireCodec = frame.native444 && frame.codec == VideoCodec::av1 ? nativeAv1WireCodec
        : frame.pairedChroma() && frame.codec != VideoCodec::av1 ? avc444WireCodec : std::to_underlying(frame.codec);
    const auto flags = (frame.streamStart ? streamStartFlag : 0)
        | (frame.keyFrame ? stream::idrCodecFlag : 0)
        | (frame.ltrRecovery ? stream::ltrRecoveryCodecFlag : 0)
        | (frame.chroma444 && frame.codec != VideoCodec::h264 ? extended444Flag : 0)
        | (wireCodec << 2)
        | (frame.encoder == VideoEncoder::hardware ? hardwareFlag : 0)
        | (impl->view.videoSettings.localCursor && !impl->view.signInDesktop ? localCursorFlag : 0);
    const auto captureToEnqueue = frame.encodeTiming ? std::chrono::duration_cast<std::chrono::microseconds>(
        now - frame.encodeTiming->captured).count() : 0;
    const auto number = nextVideoFrameNumber(impl->frameNumber);
    const auto sendGap = streamElapsedMs(impl->lastFrame, now);
    const auto prepUs = static_cast<std::uint32_t>(std::clamp(std::int64_t(timing.captureWorkMs) * 1000
        - frame.encodeTimeUs, std::int64_t{0}, std::int64_t{sourceGapTag - 1}));
    const bool reportSourceGap = available && !timing.imagesWithoutOutput && timing.sendQueueWaitMs <= 20
        && prepUs <= 0xffff && sendGap >= 90 && sendGap <= 0xffff && timing.sourceGapMs >= sendGap - 20;
    // Reuse the interval fields for ordinary source updates without qualifying them as idle waits.
    const bool reportCadence = available && !frame.streamStart && prepUs <= 0xffff && sendGap <= 0xffff
        && timing.sourceGapMs > 0 && timing.sourceGapMs < 90;
    const bool reportIntervals = reportSourceGap || reportCadence;
    const auto effectiveSourceGap = reportCadence ? timing.sourceGapMs : std::min(timing.sourceGapMs, sendGap);
    stream::TransportFrame packet{static_cast<std::uint32_t>(number), {
        .sourceWidth = static_cast<std::uint16_t>(available ? (frame.sourceWidth ? frame.sourceWidth : frame.width) : 0),
        .sourceHeight = static_cast<std::uint16_t>(available ? (frame.sourceHeight ? frame.sourceHeight : frame.height) : 0),
        .encodedWidth = static_cast<std::uint16_t>(available ? frame.width : 0),
        .encodedHeight = static_cast<std::uint16_t>(available ? frame.height : 0),
        .fps = static_cast<std::uint8_t>(fps),
        .codecFlags = static_cast<std::uint8_t>(available ? flags : 0),
        .encodeTimeUs = available ? frame.encodeTimeUs : 0u,
        .prepTimeUs = reportIntervals ? sourceGapTag | (std::min(0x7fff, effectiveSourceGap) << 16) | prepUs : prepUs,
        .captureToEnqueueUsSat = reportIntervals ? static_cast<std::uint64_t>(sendGap)
            : static_cast<std::uint64_t>(std::max(std::int64_t{0}, captureToEnqueue))},
        {}};
    const auto packing = Clock::now();
    impl->regionalRects.pack(frame, impl->peerRegionalRects, packet.bytes);
    const auto packedBytes = packet.bytes.size();
    const auto packUs = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - packing).count();
    const auto wireBytes = impl->videoSender->frameWireBytes(packedBytes);
    const auto average = impl->avgFrameWireBytes;
    if (available) packet.burst = impl->congestionControl->burstBudget(frame.keyFrame, wireBytes, average ? average : wireBytes);
    if (available && !frame.keyFrame && frame.amfH264 && frame.amfH264->maxAuBytes) {
        const auto& stats = *frame.amfH264;
        if (frame.bytes.size() > std::max<std::size_t>(2 * stats.maxAuBytes, 32 * 1024))
            recordStreamEvent(true, impl->view.traceId, {{"event", "oversized_au"},
                {"frame", number}, {"bytes", std::ssize(frame.bytes)}, {"maxAuBytes", qint64(stats.maxAuBytes)},
                {"amfTargetBps", qint64(stats.targetBitrate)}, {"captureFps", frame.frameRate},
                {"minQp", stats.minQp}, {"averageQp", stats.averageQp.value_or(-1)}, {"maxQp", stats.maxQp.value_or(-1)},
                {"roiAttached", stats.roiAttached}, {"dirtyRatio", stats.dirtyRatio},
                {"encodeMs", frame.encodeTimeUs / 1000.0}, {"ltrRecovery", frame.ltrRecovery}});
    }
    // Every produced access unit advances the codec reference sequence, even if UDP rejects it.
    if (available) impl->frameNumber = number;
    if (!impl->videoSender->enqueue(std::move(packet))) return;
    if (available && !frame.keyFrame && !frame.ltrRecovery) {
        impl->unconfirmedVideoTail = static_cast<std::uint32_t>(number);
        impl->videoDrainedAt = {};
    }
    if (available && frame.keyFrame) impl->resumeDesktopInput();
    impl->drsAtLowestTier = available && frame.drsAtLowestTier;
    if (available && impl->peerAudioClock && impl->view.audioActive)
        impl->sendAudioMark(frame, std::uint32_t(number), now);
    if (available) impl->avgFrameWireBytes = average ? 0.9 * average + 0.1 * wireBytes : wireBytes;
    impl->frameNumber = number;
    if (!available || frame.keyFrame) impl->ltrMarks = {};
    if (available && frame.markedLtrSlot >= 0 && frame.markedLtrSlot < 2 && frame.ltrToken)
        impl->ltrMarks[frame.markedLtrSlot] = {static_cast<std::uint32_t>(number), frame.ltrToken};
    if (available && (frame.keyFrame || (frame.ltrRecovery && impl->recoveryRequest
        && impl->recoveryRequest->lastCompletedFrame))) impl->recoveryRequest.reset();
    impl->lastFrame = now;
    if (sendGap >= streamStallMs || !available)
        recordStreamEvent(true, impl->view.traceId, {{"event", available ? "send_gap" : "capture_unavailable"},
            {"frame", number}, {"sendGapMs", sendGap}, {"captureWorkMs", timing.captureWorkMs},
            {"encodeMs", static_cast<int>(frame.encodeTimeUs / 1000)},
            {"sourceGapMs", timing.sourceGapMs}, {"sendQueueWaitMs", timing.sendQueueWaitMs},
            {"emptyCaptures", timing.emptyCaptures}, {"imagesWithoutOutput", timing.imagesWithoutOutput},
            {"bytes", std::ssize(frame.bytes)}});
    if (available && frame.amfH264 && (frame.streamStart || number % fps == 0)) {
        const auto& stats = *frame.amfH264;
        recordStreamEvent(true, impl->view.traceId, {{"event", "amf_rate_sample"},
            {"frame", number}, {"bytes", std::ssize(frame.bytes)}, {"amfOutputBytes", qint64(stats.outputBytes)},
            {"amfTargetBps", qint64(stats.targetBitrate)}, {"captureFps", fps},
            {"frameBudgetFps", stats.frameBudgetRate}, {"minQp", stats.minQp}, {"averageQp", stats.averageQp.value_or(-1)},
            {"maxQp", stats.maxQp.value_or(-1)}, {"maxAuBytes", qint64(stats.maxAuBytes)},
            {"roiAttached", stats.roiAttached}, {"dirtyRatio", stats.dirtyRatio}});
    }
    if (frame.dirtyRegions) {
        const auto& roi = *frame.dirtyRegions;
        if (frame.streamStart || number % fps == 0)
            recordStreamEvent(true, impl->view.traceId, {{"event", "roi_sample"}, {"frame", number},
                {"dirtyBlocks", roi.dirtyBlocks}, {"outputRects", roi.outputRects}, {"addedBlocks", roi.addedBlocks},
                {"compareUs", roi.compareUs}, {"regionUs", roi.regionUs},
                {"encodeUs", static_cast<int>(frame.encodeTimeUs)}, {"bytes", std::ssize(frame.bytes)}});
        if (impl->udpTimings) impl->udpTimings->add("roi", number, roi.dirtyBlocks, roi.outputRects, roi.addedBlocks, roi.regionUs);
    }
    if (auto& log = impl->udpTimings) {
        log->add("enqueue", number, log->us(now), log->us(Clock::now()), packedBytes, frame.keyFrame);
        if (views) log->add("chroma", number, (*views)[0].size(), (*views)[1].size(),
            frame.chromaTileMaps().size(), frame.usedMainReference);
        if (views && !frame.chromaTileMaps().empty())
            log->add("regions", number, frame.chromaTileMaps().size(),
                frame.chromaTileMaps().size() - (frame.bytes.size() - packedBytes), wireBytes, packUs,
                impl->regionalRects.scratchBytes());
        if (const auto& t = frame.pipelineTiming) {
            log->add("pipeline", number, t->sourceUs, t->accumulatedFrames, t->replaced, t->reused,
                log->us(t->acquired), log->us(t->prepared), t->requested == Clock::time_point{} ? -1 : log->us(t->requested),
                log->us(t->picked), log->us(t->encodeStart), log->us(t->encodeFinish));
            const auto us = [](Clock::duration elapsed) {
                return std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
            };
            if (t->refinedBlocks)
                log->add("refinement", number, t->refinedBlocks, t->refinementWeights, t->reused,
                    packedBytes, wireBytes, frame.encodeTimeUs);
            if (t->labTargetBps)
                log->add("lab_rate", number, t->labFixedBitrate, t->labTargetBps, t->labAppliedBps, t->labGpuPattern);
            if (const auto& r = t->vplReset)
                log->add("vpl_reset", number, r->previousBps, r->requestedBps, r->appliedBps, r->status,
                    r->resetUs, r->reopened, r->reopenUs, r->resetCount, r->reopenCount, frame.keyFrame);
            log->add("preprocess", number, us(t->submitLock), us(t->submit), us(t->fenceWait),
                us(t->readLock), us(t->dirtyRead), us(t->roiBuild),
                t->compared, t->bypassed, t->probe, t->roiBuilt);
            if (t->dirtyMapBusy)
                log->add("dirty_map_busy", number, t->dirtyMapBusy, t->dirtyMapSkipped, us(t->dirtyRead));
            const auto& g = t->gpu;
            if (!t->reused)
                log->add("gpu", number, g.input, g.splitFence, us(g.acquire), g.timeouts,
                    us(g.releaseWait), us(g.release), g.copyUs, g.shaderUs, g.stageUs, g.totalUs);
            if (!t->reused && g.input != DxgiInput::none) {
                const auto& dx = g.dxgi;
                log->add("dxgi", number, dx.refreshMilliHz, dx.gpuPriority,
                    dx.prioritySetResult, dx.priorityReadResult, dx.presentAgeUs, dx.presentGapUs,
                    dx.pollGapUs, dx.maxPollGapUs, dx.maxWakeLateUs, dx.wakeToPollUs,
                    dx.releaseToAcquireUs, dx.acquireCallUs, dx.releaseToPollUs);
            }
        }
    }
}

unsigned Session::captureBitrate(const VideoSettings& settings) const
{
    if (impl->congestionControl && impl->congestionConfig.userCapBps == settings.bitrate)
        return static_cast<unsigned>(impl->congestionControl->decision().encoderBps);
    congestion::EjyCc initial({.userCapBps = double(settings.bitrate), .initialBps = 12'000'000,
        .minEncoderBps = double(minEncoderBitrate), .targetFps = static_cast<unsigned>(settings.frameRate)});
    initial.reserveWireRate(impl->view.audioReservedBps);
    return static_cast<unsigned>(initial.decision().encoderBps);
}

VideoCaptureRate Session::prepareCaptureRate(VideoSettings settings)
{
    impl->configureCongestion(settings, Clock::now());
    const auto decision = impl->congestionControl->decision();
    VideoCaptureRate rate{.bitrate = static_cast<unsigned>(decision.encoderBps), .frameRate = settings.frameRate,
        .pendingMs = impl->videoSender->pendingMs(), .budget = decision,
        .regionalChroma = settings.chroma444 && !settings.native444
            && (impl->peerRegional444Codecs & codecBit(settings.codec))};
    if (const auto loss = impl->recoveryRequest) {
        rate.recovery.emplace();
        if (loss->lastCompletedFrame) {
            impl->recoveryRequest.reset();
            if (!impl->confirmedFrameId || stream::wrappedDifference(loss->lastCompletedFrame, impl->confirmedFrameId) > 0)
                impl->confirmedFrameId = loss->lastCompletedFrame;
            const auto distance = stream::wrappedDifference(
                static_cast<std::uint32_t>(nextVideoFrameNumber(impl->frameNumber)), loss->lastCompletedFrame);
            if (distance <= 0 || distance > maxH264LtrRecoveryDistance) return rate;
            rate.recovery->ltrDistance = distance;
            for (std::size_t slot = 0; slot < impl->ltrMarks.size(); ++slot) {
                const auto mark = impl->ltrMarks[slot];
                if (mark.token && stream::wrappedDifference(loss->lastCompletedFrame, mark.frameId) >= 0)
                    rate.recovery->confirmedLtr[slot] = mark.token;
            }
        }
    }
    return rate;
}

bool Session::takeVideoRefresh()
{
    return std::exchange(impl->recoveryRequest, {}).has_value();
}

bool Session::invalidateVideoDecoder(std::string_view reason)
{
    impl->waitingForKey = impl->requireIdr = true;
    if (!impl->videoReceiver || impl->videoPaused) return false;
    const auto now = Clock::now();
    // The receiver retries a pending IDR itself. Do not discard its recovery window on each GUI reset.
    const bool pending = impl->decoderRefreshAt != Clock::time_point{} && now - impl->decoderRefreshAt < 500ms;
    if (!pending) {
        impl->decoderRefreshAt = now;
        impl->videoReceiver->requestRecovery(static_cast<std::uint32_t>(impl->frameNumber));
    }
    recordStreamEvent(false, impl->view.traceId, {{"event", "decoder_refresh"}, {"frame", impl->frameNumber},
        {"reason", QString::fromLatin1(reason)}, {"coalesced", pending}});
    return !pending;
}

std::optional<EncodedVideoFrame> Session::takeDesktopFrame()
{
    while (impl->videoReceiver) {
        auto frame = impl->videoReceiver->takeFrame();
        if (!frame) break;
        if (auto decoded = impl->receiveFrame(std::move(*frame))) return decoded;
    }
    return {};
}
}
