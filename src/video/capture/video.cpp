module;
#include <windows.h>
#include <d3d11_4.h>
#include <winrt/base.h>
#include <QLoggingCategory>
#include <QScopeGuard>
#include <QSize>

module kivovik.video;

import :primary_display;
import :virtual_output;
import kivovik.virtual_device;
import :pipeline_recovery;
import :encoding_session;
import :frame_payload;
import :graphics_capture;
import :hardware_probe;
import :encoder_cache;
import :d3d11_encoder;
import :desktop_cursor;
import kivovik.desktop_geometry;
import std;

namespace kivovik {

struct DesktopVideo::Impl {
    using Clock = std::chrono::steady_clock;

    PrimaryDisplay display;
    std::optional<VirtualOutput> virtualOutput;
    bool displayRestoreFailed{};
    HDC target = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    void* pixels = nullptr;
    QSize frameSize;
    QSize encodedSize;
    VideoSettings settings;
    CaptureSetupTiming setup;
    Clock::time_point capturedAt{};
    bool newImage = false;
    bool resendTexture = false;
    bool reopenGraphics = false;
    bool refreshRequested = false;
    bool hardwareStartupFailed = false;
    std::uint32_t hardwareCodecs = allVideoCodecs;
    bool tryGraphics = true;
    bool retryGraphics = true;
    std::optional<GraphicsDesktop> graphics;
    std::optional<HardwareVideoEncoder> hardware;
    QSize hardwareSize;
    bool sentHardwareFrame = false;
    std::optional<SoftwareVideoEncoder> encoder;
    Clock::time_point softwareOpened{};
    unsigned softwareBitrate = 0;
    std::optional<CapturePipeline> pipeline;
    bool regionalChroma = false;
    HardwarePath path = HardwarePath::amf;
    std::shared_ptr<std::atomic<bool>> softwareFallback = std::make_shared<std::atomic<bool>>(false);
    PipelineRecovery pipelineRecovery;
    std::optional<VideoRecovery> pipelineRefreshPending;

    ~Impl()
    {
        releaseBitmap();
        if (settings.selectedScreen() != ScreenId{}) selectDesktopMonitor(0);
    }

    void releaseBitmap()
    {
        if (previous) SelectObject(target, previous);
        if (bitmap) DeleteObject(bitmap);
        if (target) DeleteDC(target);
        previous = nullptr;
        bitmap = nullptr;
        target = nullptr;
        pixels = nullptr;
    }

    bool allocate(HDC screen, QSize size)
    {
        releaseBitmap();
        frameSize = size;
        target = CreateCompatibleDC(screen);
        if (!target) return false;

        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = frameSize.width();
        info.bmiHeader.biHeight = -frameSize.height();
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!bitmap) return false;
        previous = SelectObject(target, bitmap);
        SetStretchBltMode(target, COLORONCOLOR);
        return previous != nullptr;
    }

    bool captureDesktop()
    {
        const auto layout = desktopGeometry();
        if (!layout) return false;
        const auto& source = layout->shared;
        const QSize size(static_cast<int>(source.width()), static_cast<int>(source.height()));
        // RDP can resize the desktop to an odd number of pixels. Keep the full image in a 4:2:0 frame.
        const auto [width, height] = evenVideoSize({size.width(), size.height()});
        const QSize output(width, height);
        if (!validDisplaySize(size.width(), size.height()))
            throw std::runtime_error("The selected display size is outside the supported video dimensions");
        const HDC screen = GetDC(nullptr);
        if (!screen) return false;
        const auto releaseScreen = qScopeGuard([&] { ReleaseDC(nullptr, screen); });

        if ((frameSize != output || !previous) && !allocate(screen, output)) return false;

        // shortcut: GDI covers ordinary desktop windows; use GPU capture for exclusive fullscreen.
        if (!StretchBlt(target, 0, 0, frameSize.width(), frameSize.height(),
                        screen, source.left, source.top, size.width(), size.height(), SRCCOPY | CAPTUREBLT))
            return false;
        if (!settings.localCursor) drawDesktopCursor(target, source, frameSize);
        GdiFlush();
        return true;
    }

    void measureSetup(int& elapsedMs, auto initialize)
    {
        const auto start = std::chrono::steady_clock::now();
        const auto record = qScopeGuard([&] {
            elapsedMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count());
        });
        initialize();
    }

    std::optional<EncodedVideoFrame> timeEncoding(auto encode)
    {
        const auto start = Clock::now();
        auto frame = encode();
        if (frame && capturedAt != Clock::time_point{})
            frame->encodeTiming = VideoEncodeTiming{capturedAt, start, Clock::now()};
        return frame;
    }

    std::optional<EncodedVideoFrame> encodeSoftware(QSize size, auto encode, std::string& error)
    {
        const bool newEncoder = !encoder || encodedSize != size || (settings.codec != VideoCodec::h264
            && restartSoftwareForRate(softwareBitrate, settings.bitrate, Clock::now() - softwareOpened));
        if (newEncoder) {
            measureSetup(setup.softwareEncoderMs, [&] { encoder.emplace(size.width(), size.height(), settings); });
            encodedSize = size;
            softwareOpened = Clock::now();
            softwareBitrate = settings.bitrate;
        }
        const bool refresh = std::exchange(refreshRequested, false) && !newEncoder;
        try {
            auto frame = timeEncoding([&] { return encode(*encoder, refresh); });
            if (refresh && !frame) error = "FFmpeg did not produce an independent refresh frame";
            if (frame && frame->keyFrame && newEncoder) frame->streamStart = true;
            return frame;
        } catch (...) {
            encoder.reset();
            throw;
        }
    }

    void resetHardware()
    {
        hardware.reset();
        hardwareSize = {};
        sentHardwareFrame = false;
        refreshRequested = false;
    }

    void restartEncoder()
    {
        pipeline.reset();
        pipelineRefreshPending.reset();
        resetHardware();
        encoder.reset();
        resendTexture = true;
    }

    void suspendCapture()
    {
        restartEncoder();
        graphics.reset();
        releaseBitmap();
        capturedAt = {};
        pipelineRecovery = {};
        tryGraphics = retryGraphics = true;
        hardwareStartupFailed = false;
        newImage = false;
    }

    void restoreVirtualOutput()
    {
        if (!virtualOutput) return;
        displayRestoreFailed = !virtualOutput->restore();
        virtualOutput.reset();
        if (displayRestoreFailed) throw std::runtime_error("Windows 未能恢复原显示器布局。");
    }

    void switchDisplay(const VideoSettings& next)
    {
        // A same-size switch also invalidates buffered pixels, cursor data and codec references.
        suspendCapture();
        softwareFallback->store(false);
        if (!next.hasVirtualOutputs()) {
            restoreVirtualOutput();
            try {
                display.change(next.display);
                display::selectScreen(next.selectedScreen());
            } catch (...) {
                if (!settings.hasVirtualOutputs() && settings.display != next.display) {
                    display.change(settings.display);
                    display::selectScreen(settings.selectedScreen());
                }
                throw;
            }
            return;
        }

        const bool creating = !virtualOutput;
        try {
            if (creating) {
                display.change({});
                virtualOutput.emplace(next.layout());
                virtualOutput->activate();
            } else if (settings.layout() != next.layout()) {
                virtualOutput->update(next.layout());
            }
            display::selectScreen(next.selectedScreen());
        } catch (...) {
            if (creating) {
                restoreVirtualOutput();
                display.change(settings.display);
            } else if (settings.layout() != next.layout()) {
                virtualOutput->update(settings.layout());
            }
            display::selectScreen(settings.selectedScreen());
            throw;
        }
    }

    void setSettings(VideoSettings next)
    {
        if (displayRestoreFailed) throw std::runtime_error("无法确认原显示器布局，已停止共享。");
        if (next.preference == EncoderPreference::automatic && !(hardwareCodecs & codecBit(next.codec)))
            next.preference = EncoderPreference::software;
        if (settings == next) return;
        const bool displayChanged = screenChanged(settings, next) || settings.display != next.display;
        if (displayChanged) switchDisplay(next);

        const bool restoreCursor = pipeline && !settings.localCursor && next.localCursor
            && next.capture == CaptureBackend::dxgi && !displayChanged && pipeline->restoreLocalCursor();
        const bool captureSettingsChanged = settings.capture != next.capture || displayChanged
            || (settings.localCursor != next.localCursor && !restoreCursor)
            || settings.chroma444 != next.chroma444 || settings.native444 != next.native444;
        const bool frameRateChanged = settings.frameRate != next.frameRate;
        const bool pipelineReopen = captureSettingsChanged || settings.codec != next.codec || settings.preference != next.preference
            || settings.roiEnabled != next.roiEnabled;
        const bool switchEncoderRate = pipeline && !pipelineReopen && frameRateChanged;
        const bool reopen = captureSettingsChanged || (frameRateChanged && !switchEncoderRate);
        if (graphics && !reopenGraphics && !reopen && settings.roiEnabled != next.roiEnabled) {
            graphics->setRoi(next.roiEnabled);
        }
        if (pipelineReopen || (!pipeline && frameRateChanged)) {
            pipeline.reset();
            pipelineRefreshPending.reset();
            pipelineRecovery = {};
        }
        if (settings.codec != next.codec || settings.preference != next.preference)
            softwareFallback->store(false);
        if (pipeline && next.allowEncodeSkipping != settings.allowEncodeSkipping)
            pipeline->setAllowEncodeSkipping(next.allowEncodeSkipping);
        if (switchEncoderRate) pipeline->setFrameRate(next.frameRate);
        else if (encoderFormatChanged(settings, next)
                 || (hardware && next.codec == VideoCodec::hevc && settings.roiEnabled != next.roiEnabled)) restartEncoder();
        else if (next.preference == EncoderPreference::software && hardware) resetHardware();
        else if (!pipeline && settings.bitrate != next.bitrate && !(encoder && settings.codec != VideoCodec::h264)) {
            const bool updated = hardware ? hardware->tryUpdateBitrate(next.bitrate)
                : encoder && encoder->tryUpdateBitrate(next.bitrate);
            if (!updated) restartEncoder();
        }
        if (next.preference != settings.preference && !hardware
            && next.preference != EncoderPreference::software) hardwareSize = {};

        reopenGraphics |= reopen;
        if (displayChanged || settings.capture != next.capture || next.preference == EncoderPreference::hardware)
            tryGraphics |= !hardwareStartupFailed;
        resendTexture = true;
        settings = next;
    }

    std::optional<EncodedVideoFrame> captureGraphics(std::optional<CapturePickup>& pickup, std::string& error, VideoCaptureRate rate)
    {
        const auto releaseSource = qScopeGuard([&] { graphics->releasePreprocessingSource(); });
        const bool hardwareInput = hardware.has_value() || (hardwareSize.isEmpty() && settings.preference != EncoderPreference::software);
        const bool mayWait = graphics->size().isEmpty() || (!resendTexture && !refreshRequested);
        newImage = graphics->capture(mayWait, hardwareInput, pickup);
        if (rate.observeDxgi && pickup && pickup->accumulatedFrames)
            rate.observeDxgi({pickup->pickedAt, pickup->sourceUs, pickup->accumulatedFrames});
        if (!newImage) winrt::check_hresult(graphics->captureDeviceNative().GetDeviceRemovedReason());
        if (newImage) {
            capturedAt = {};
            if (pickup && pickup->sourceUs > 0 && pickup->sourceDeltaUs >= 0 && pickup->sourceDeltaUs <= 65'535'000)
                capturedAt = pickup->pickedAt - std::chrono::microseconds(pickup->sourceDeltaUs);
        }
        const auto size = graphics->size();
        if (size.isEmpty() || !graphics->textures()[0]) return {};

        const bool resend = std::exchange(resendTexture, false);
        const bool captured = newImage || resend || refreshRequested;
        if (newImage) retryGraphics = true;
        bool newEncoder = false;
        if (hardwareSize != size && settings.preference != EncoderPreference::software) {
            resetHardware();
            hardwareSize = size;
            try {
                measureSetup(setup.hardwareEncoderMs, [&] {
                    hardware.emplace(graphics->captureDeviceNative(), size.width(), size.height(), settings);
                });
                newEncoder = true;
                encoder.reset();
            } catch (const std::runtime_error& failure) {
                encoderCache().invalidate();
                if (settings.preference == EncoderPreference::hardware) {
                    hardwareSize = {};
                    throw;
                }
                setup.hardwareError = failure.what();
                qInfo("Hardware video encoder unavailable: %s", failure.what());
            }
        }
        if (hardware) {
            try {
                if (!captured && !newEncoder) return {};
                const bool refresh = std::exchange(refreshRequested, false);
                auto frame = timeEncoding([&] {
                    std::optional<std::span<const VideoRectangle>> roi;
                    if (settings.roiEnabled) roi = newImage ? graphics->roiChanges() : std::span<const VideoRectangle>{};
                    return hardware->encode(graphics->textures(), roi, refresh, rate);
                });
                if (refresh && !frame) error = "Hardware encoder did not produce an independent refresh frame";
                if (frame && frame->keyFrame && newEncoder) frame->streamStart = true;
                if (frame && newImage && settings.roiEnabled) frame->dirtyRegions = graphics->roiStats();
                sentHardwareFrame |= frame.has_value();
                return frame;
            } catch (const std::runtime_error& failure) {
                encoderCache().invalidate();
                const bool hadStream = sentHardwareFrame;
                const bool requiresHardware = settings.preference == EncoderPreference::hardware;
                resetHardware();
                if (requiresHardware) throw;
                hardwareSize = size;
                qWarning("Hardware video encoder stopped: %s", failure.what());
                if (hadStream) {
                    error = failure.what();
                    return EncodedVideoFrame{};
                }
            }
        }
        if (settings.chroma444) throw std::runtime_error("4:4:4 requires a GPU encoder");
        if (!captured && encoder) return {};
        const auto nv12 = graphics->readNv12();
        return encodeSoftware(size, [&](SoftwareVideoEncoder& software, bool refresh) {
            return software.encodeNv12(nv12, refresh);
        }, error);
    }

    std::optional<EncodedVideoFrame> capturePipeline(VideoCaptureRate rate)
    {
        if (!pipeline) {
            auto& elapsed = settings.capture == CaptureBackend::dxgi ? setup.dxgiMs : setup.wgcMs;
            regionalChroma = rate.regionalChroma;
            measureSetup(elapsed, [&] {
                pipeline.emplace(CapturePipelineOptions{
                    .encoder = {.frameRate = settings.frameRate, .bitrateBps = settings.bitrate,
                        .codec = settings.codec, .preference = settings.preference,
                        .pairedChroma = settings.chroma444 && !settings.native444, .native444 = settings.native444,
                        .regionalChroma = rate.regionalChroma},
                    .desktopSource = settings.capture, .localCursor = settings.localCursor,
                    .allowDynamicResolution = true, .softwareFallback = softwareFallback, .enableRoi = settings.roiEnabled,
                    .allowEncodeSkipping = settings.allowEncodeSkipping,
                    .externallyScheduled = true, .enableAutoDrs = true, .refinement = RefinementMode::automatic,
                    .outputReady = std::move(rate.outputReady),
                    .observeDxgi = std::move(rate.observeDxgi), .authorizeDxgi = std::move(rate.authorizeDxgi)});
            });
        }
        auto output = pipeline->waitFrame(std::chrono::milliseconds(0));
        while (output && output->encodedFrameRate && output->encodedFrameRate != settings.frameRate)
            output = pipeline->waitFrame(std::chrono::milliseconds(0));
        if (!rate.outputOnly) {
            rate.outputReady = {};
            if (!rate.bitrate) rate.bitrate = settings.bitrate;
            pipeline->requestFrame(rate);
        }
        if (!output) return {};
        pipelineRecovery.delivered();
        tryGraphics = true;
        const auto& result = output->result;
        const auto bytes = output->payload();
        EncodedVideoFrame frame{output->encodedSize.width, output->encodedSize.height,
            {bytes.begin(), bytes.end()}, result.isKeyFrame, result.isHardware ? VideoEncoder::hardware : VideoEncoder::software,
            output->streamStart, settings.codec};
        frame.chroma444 = settings.chroma444;
        frame.usedMainReference = result.usedMainReference;
        frame.native444 = settings.native444;
        frame.sourceWidth = output->sourceSize.width;
        frame.sourceHeight = output->sourceSize.height;
        frame.drsAtLowestTier = output->drsAtLowestTier;
        frame.timing.host.emplace().sourceGapMs = output->sourceGapMs;
        frame.frameRate = output->encodedFrameRate ? output->encodedFrameRate : settings.frameRate;
        frame.localCursor = settings.localCursor;
        frame.encodeTimeUs = result.encodeTimeUs;
        frame.ltrRecovery = output->ltrRecovery;
        frame.markedLtrSlot = result.markedLtrSlot;
        frame.ltrToken = output->ltrToken;
        frame.appliedBudget = output->appliedBudget;
        frame.pipelineTiming = output->timing;
        if (result.isKeyFrame || (frame.ltrRecovery && pipelineRefreshPending && !pipelineRefreshPending->requiresIdr()))
            pipelineRefreshPending.reset();
        if (result.isHardware && settings.codec == VideoCodec::h264 && path == HardwarePath::amf) {
            frame.amfH264 = AmfH264FrameStats{.frameBudgetRate = frame.pairedChroma() && !regionalChroma ? 2 * frame.frameRate : frame.frameRate,
                .minQp = result.appliedMinQp,
                .averageQp = result.qpReported ? std::optional<int>(result.avgQp) : std::nullopt,
                .targetBitrate = result.appliedBitrateBps,
                .outputBytes = bytes.size() - (frame.pairedChroma() ? chromaSubframeHeaderBytes + frame.chromaTileMaps().size() : 0),
                .maxQp = result.qpReported ? std::optional<int>(result.maxQp) : std::nullopt,
                .maxAuBytes = result.maxAuBytes, .roiAttached = result.roiAttached,
                .dirtyRatio = output->totalBlocks ? double(output->dirtyBlocks) / double(output->totalBlocks) : -1.0};
        }
        return frame;
    }

    std::optional<EncodedVideoFrame> capture(std::optional<CapturePickup>& pickup, std::string& error, VideoCaptureRate rate)
    {
        pickup.reset();
        error.clear();
        newImage = false;
        if (displayRestoreFailed) throw std::runtime_error("无法确认原显示器布局，已停止共享。");
        if (rate.retryHardware && settings.preference == EncoderPreference::automatic) {
            restartEncoder();
            softwareFallback->store(false);
            hardwareSize = {};
            pipelineRecovery = {};
        }
        if (rate.outputOnly && !pipeline) return {};
        // After a rejected change, never restart capture on an unconfirmed desktop.
        if (virtualOutput && !pipeline && !graphics && !encoder && !virtualOutput->active(settings.layout()))
            throw std::runtime_error("无法确认当前虚拟屏布局，已暂停采集。");
        if (tryGraphics && !pipeline && !graphics && settings.preference != EncoderPreference::hardware) {
            if (const auto layout = desktopGeometry(); layout && ((layout->shared.width() | layout->shared.height()) & 1))
                tryGraphics = false;
            else if (settings.capture == CaptureBackend::dxgi && settings.selectedScreen() != ScreenId{}
                     && !duplicationTarget(captureMonitor()).output)
                tryGraphics = false;
        }
        if ((tryGraphics || pipelineRecovery.retrying())
            && useCapturePipeline(settings, path) && pipelineRecovery.ready(Clock::now())) {
            if (!pipeline && (graphics || encoder)) {
                // Release the compatibility duplicator before opening the same output again.
                restartEncoder();
                graphics.reset();
                capturedAt = {};
            }
            try {
                return capturePipeline(std::move(rate));
            } catch (const std::runtime_error& failure) {
                setup.pipelineError = failure.what();
                pipeline.reset();
                pipelineRefreshPending.reset();
                reopenGraphics = true;
                setup.pipelineRetryMs = pipelineRecovery.failed(Clock::now());
                qWarning("Capture pipeline failed (retryMs=%d): %s", setup.pipelineRetryMs, failure.what());
                if (setup.pipelineRetryMs == 0) return {};
            }
        }
        if (rate.outputOnly) return {};
        if (tryGraphics) {
            try {
                if (!graphics || reopenGraphics) {
                    auto& elapsed = settings.capture == CaptureBackend::dxgi ? setup.dxgiMs : setup.wgcMs;
                    measureSetup(elapsed, [&] {
                        if (graphics && graphics->restartCapture(settings)) return;
                        resetHardware();
                        graphics.emplace(settings);
                    });
                    reopenGraphics = false;
                    capturedAt = {};
                }
                return captureGraphics(pickup, error, rate);
            } catch (const winrt::hresult_error& failure) {
                const bool dxgi = settings.capture == CaptureBackend::dxgi;
                if (dxgi && rate.observeDxgi) rate.observeDxgi({Clock::now(), 0, 0, failure.code().value});
                error = std::format("{} 0x{:08X}: {}", dxgi ? "DXGI Desktop Duplication" : "Windows Graphics Capture",
                                    static_cast<unsigned>(failure.code().value), winrt::to_string(failure.message()));
                const bool reusableDevice = graphics && SUCCEEDED(graphics->captureDeviceNative().GetDeviceRemovedReason());
                if (dxgi && failure.code().value == DXGI_ERROR_ACCESS_LOST && reusableDevice) {
                    // The next request can reuse the device. A failed reply would
                    // trigger a 500 ms capture backoff and revoke input on the peer.
                    reopenGraphics = true;
                    error.clear();
                    return {};
                }
                tryGraphics = dxgi || settings.preference == EncoderPreference::hardware
                    || (graphics.has_value() && retryGraphics);
                retryGraphics = false;
                capturedAt = {};
                if (tryGraphics && reusableDevice) {
                    reopenGraphics = true;
                } else {
                    resetHardware();
                    graphics.reset();
                }
                return EncodedVideoFrame{};
            }
        }
        if (settings.preference == EncoderPreference::hardware)
            throw std::runtime_error("Hardware encoding requires D3D11 desktop capture");
        if (!captureDesktop()) return EncodedVideoFrame{};
        newImage = true;
        capturedAt = Clock::now();
        return encodeSoftware(frameSize, [&](SoftwareVideoEncoder& software, bool refresh) {
            return software.encode({static_cast<const std::uint32_t*>(pixels),
                static_cast<std::size_t>(frameSize.width()) * frameSize.height()}, refresh);
        }, error);
    }
};

DesktopVideo::DesktopVideo() : impl(std::make_unique<Impl>()) {}
DesktopVideo::~DesktopVideo() = default;

std::jthread DesktopVideo::prepareEncoders(const std::wstring& cacheDirectory)
{
    return prepareVideoEncoders(cacheDirectory);
}

int DesktopVideo::probeHardware(std::string_view stage)
{
    return probeVideoStage(stage);
}

SessionEncoders DesktopVideo::preparedEncoders() { return encoderCache().prepared(); }

VideoCapabilities DesktopVideo::capabilities(std::string& error, SessionEncoders* known,
                                             std::optional<CaptureBackend> backend)
{
    error.clear();
    auto caps = softwareEncoderCapabilities();
    caps.canUseVirtualDisplay = VirtualDisplayDevice::configured();
    refreshDisplayModes(caps);
    impl->tryGraphics = probeVideoHardware(caps, impl->path, error, known, backend);
    caps.canSelectEncodeSkipping = impl->tryGraphics;
    impl->hardwareStartupFailed = !impl->tryGraphics;
    impl->hardwareCodecs = caps.hardwareCodecs;
    if (!impl->tryGraphics) error += "; using GDI and FFmpeg software encoding";
    return caps;
}

void DesktopVideo::refreshDisplayModes(VideoCapabilities& caps) const
{
    caps.display = impl->display.resolution();
    caps.resolutions = impl->display.resolutions();
    caps.screens = display::physicalScreens();
}

CaptureSetupTiming DesktopVideo::takeSetupTiming() { return std::exchange(impl->setup, {}); }
bool DesktopVideo::capturedNewImage() const { return impl->newImage; }

bool DesktopVideo::displayRestoreFailed() const noexcept { return impl->displayRestoreFailed; }

bool DesktopVideo::virtualDisplayIntact() const
{
    return impl->virtualOutput && impl->virtualOutput->active(impl->settings.layout());
}

std::optional<CapturePipelineStats> DesktopVideo::pipelineStats() const
{
    return impl->pipeline ? std::optional(impl->pipeline->stats()) : std::nullopt;
}
void DesktopVideo::setSettings(VideoSettings settings) { impl->setSettings(settings); }
void DesktopVideo::restartEncoder() { impl->restartEncoder(); }
void DesktopVideo::suspendCapture() { impl->suspendCapture(); }

bool DesktopVideo::requestIndependentRefresh(VideoRecovery recovery)
{
    if (impl->pipeline) {
        auto& pending = impl->pipelineRefreshPending;
        if (pending && (*pending == recovery || (pending->requiresIdr() && !recovery.requiresIdr()))) return true;
        impl->pipeline->requestRecovery(recovery);
        pending = recovery;
        return true;
    }
    impl->refreshRequested = impl->hardware ? impl->hardware->supportsIndependentRefresh()
        : impl->encoder && impl->encoder->supportsIndependentRefresh();
    return impl->refreshRequested;
}

std::optional<EncodedVideoFrame> DesktopVideo::capture(std::optional<CapturePickup>& pickup, std::string& error, VideoCaptureRate rate)
{
    return impl->capture(pickup, error, std::move(rate));
}
}
