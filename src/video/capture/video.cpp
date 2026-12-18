module;
#include <windows.h>
#include <d3d11_4.h>
#include <winrt/base.h>
#include <QCoreApplication>
#include <QLoggingCategory>
#include <QScopeGuard>
#include <QSize>

module kivovik.video;

import :primary_display;
import :pipeline_recovery;
import :encoding_session;
import :frame_payload;
import :graphics_capture;
import :d3d11_encoder;
import :desktop_cursor;
import std;

namespace kivovik {

namespace {
// The helper returns these capabilities in its Windows process exit code.
constexpr int hardwareProbeOk = 0x100, probeCompatibilityHardware = 0x200;
constexpr int probeDxgi = 0x10, probeCursor = 0x40, probeAmfRoi = 0x80;
constexpr int chromaShift = 10;
constexpr auto probeChroma444 = allVideoCodecs << chromaShift;
constexpr int probeNativeHevc444 = 0x20, probeNativeGpu = 0x2000;
}

struct DesktopVideo::Impl {
    using Clock = std::chrono::steady_clock;

    PrimaryDisplay display;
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
    HardwarePath path = HardwarePath::amf;
    std::shared_ptr<std::atomic<bool>> softwareFallback = std::make_shared<std::atomic<bool>>(false);
    PipelineRecovery pipelineRecovery;
    std::optional<VideoRecovery> pipelineRefreshPending;

    ~Impl() { releaseBitmap(); }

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
        const QSize size(GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
        if (!validVideoSize(size.width(), size.height()))
            throw std::runtime_error("The primary display size is outside the supported video dimensions");
        const HDC screen = GetDC(nullptr);
        if (!screen) return false;
        const auto releaseScreen = qScopeGuard([&] { ReleaseDC(nullptr, screen); });

        if ((frameSize != size || !previous) && !allocate(screen, size)) return false;

        // shortcut: GDI covers ordinary desktop windows; use GPU capture for exclusive fullscreen.
        if (!StretchBlt(target, 0, 0, frameSize.width(), frameSize.height(),
                        screen, 0, 0, size.width(), size.height(), SRCCOPY | CAPTUREBLT))
            return false;
        if (!settings.localCursor) drawDesktopCursor(target, size.width(), size.height(), frameSize);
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

    void setSettings(VideoSettings next)
    {
        if (settings == next) return;
        if (settings.display != next.display) display.change(next.display);

        const bool captureSettingsChanged = settings.capture != next.capture || settings.display != next.display
            || settings.localCursor != next.localCursor
            || settings.chroma444 != next.chroma444 || settings.nativeHevc444 != next.nativeHevc444;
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
        if (switchEncoderRate) pipeline->setFrameRate(next.frameRate);
        else if (encoderFormatChanged(settings, next)) restartEncoder();
        else if (next.preference == EncoderPreference::software && hardware) resetHardware();
        else if (!pipeline && settings.bitrate != next.bitrate && !(encoder && settings.codec != VideoCodec::h264)) {
            const bool updated = hardware ? hardware->tryUpdateBitrate(next.bitrate)
                : encoder && encoder->tryUpdateBitrate(next.bitrate);
            if (!updated) restartEncoder();
        }
        if (next.preference != settings.preference && !hardware
            && next.preference != EncoderPreference::software) hardwareSize = {};

        reopenGraphics |= reopen;
        if (settings.capture != next.capture || next.preference == EncoderPreference::hardware)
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
            measureSetup(elapsed, [&] {
                pipeline.emplace(CapturePipelineOptions{
                    .encoder = {.frameRate = settings.frameRate, .bitrateBps = settings.bitrate,
                        .codec = settings.codec, .preference = settings.preference,
                        .pairedChroma = settings.chroma444 && !settings.nativeHevc444, .nativeHevc444 = settings.nativeHevc444},
                    .desktopSource = settings.capture, .localCursor = settings.localCursor,
                    .allowDynamicResolution = true, .softwareFallback = softwareFallback, .enableRoi = settings.roiEnabled,
                    .externallyScheduled = true, .enableAutoDrs = true, .outputReady = std::move(rate.outputReady)});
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
        frame.nativeHevc444 = settings.nativeHevc444;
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
            frame.amfH264 = AmfH264FrameStats{.frameBudgetRate = frame.pairedChroma() ? 2 * frame.frameRate : frame.frameRate,
                .minQp = result.appliedMinQp,
                .averageQp = result.qpReported ? std::optional<int>(result.avgQp) : std::nullopt,
                .targetBitrate = result.appliedBitrateBps,
                .outputBytes = bytes.size() - (frame.pairedChroma() ? chromaSubframeHeaderBytes : 0),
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
        if (rate.retryHardware && settings.preference == EncoderPreference::automatic) {
            restartEncoder();
            softwareFallback->store(false);
            hardwareSize = {};
            pipelineRecovery = {};
        }
        if (rate.outputOnly && !pipeline) return {};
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
                error = std::format("{} 0x{:08X}: {}", dxgi ? "DXGI Desktop Duplication" : "Windows Graphics Capture",
                                    static_cast<unsigned>(failure.code().value), winrt::to_string(failure.message()));
                const bool reusableDevice = graphics && SUCCEEDED(graphics->captureDeviceNative().GetDeviceRemovedReason());
                if (dxgi && failure.code().value == DXGI_ERROR_ACCESS_LOST && reusableDevice) {
                    reopenGraphics = true;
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

int DesktopVideo::probeHardware()
{
    try {
        DesktopVideo desktop;
        VideoSettings settings;
        settings.preference = EncoderPreference::hardware;
        desktop.setSettings(settings);
        // Obtain a live NV12 texture for the per-format encoder checks.
        desktop.impl->path = HardwarePath::compatibility;
        std::optional<CapturePickup> pickup;
        std::string error;
        for (;;) {
            const auto frame = desktop.capture(pickup, error);
            if (!error.empty()) throw std::runtime_error(error);
            if (frame && frame->keyFrame && !frame->bytesWithoutFiller().empty()) break;
        }
        const auto& graphics = *desktop.impl->graphics;
        HardwarePath path{};
        const auto caps = encoderCapabilities(&graphics.captureDeviceNative(), graphics.textures()[0], &path);
        const auto dxgi = duplicationTarget(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY));
        return hardwareProbeOk | int(caps.hardwareCodecs) | (dxgi.output ? probeDxgi : 0)
            | (int(caps.paired444Codecs) << chromaShift) | (caps.nativeHevc444 ? probeNativeHevc444 : 0) | (graphics.canHideCursor() ? probeCursor : 0)
            | (caps.canUseAmfRoi ? probeAmfRoi : 0) | (path == HardwarePath::compatibility ? probeCompatibilityHardware : 0)
            | (path == HardwarePath::nativeGpu ? probeNativeGpu : 0);
    } catch (const std::exception& error) {
        qWarning("Hardware startup: %s", error.what());
        return 1;
    }
}

VideoCapabilities DesktopVideo::capabilities(std::string& error)
{
    auto caps = encoderCapabilities(nullptr);
    caps.display = impl->display.resolution();
    caps.resolutions = impl->display.resolutions();
    const auto executable = QCoreApplication::applicationFilePath().toStdWString();
    auto command = L"\"" + executable + L"\" --probe-video-hardware";
    STARTUPINFOW startup{sizeof(STARTUPINFOW)};
    PROCESS_INFORMATION child{};
    if (CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                       nullptr, nullptr, &startup, &child)) {
        const winrt::handle process{child.hProcess};
        CloseHandle(child.hThread);
        const DWORD wait = WaitForSingleObject(process.get(), 1500);
        DWORD result = 0;
        if (wait == WAIT_OBJECT_0 && GetExitCodeProcess(process.get(), &result)
            && (result & ~(allVideoCodecs | probeDxgi | probeChroma444 | probeNativeHevc444 | probeCursor | probeAmfRoi | probeCompatibilityHardware | probeNativeGpu)) == hardwareProbeOk) {
            impl->path = result & probeNativeGpu ? HardwarePath::nativeGpu
                : result & probeCompatibilityHardware ? HardwarePath::compatibility : HardwarePath::amf;
            caps.hardwareCodecs = result & allVideoCodecs;
            caps.canUseDxgi = result & probeDxgi;
            caps.paired444Codecs = (result >> chromaShift) & caps.hardwareCodecs;
            caps.nativeHevc444 = result & probeNativeHevc444;
            caps.canRenderLocalCursor = result & probeCursor;
            caps.canUseAmfRoi = result & probeAmfRoi;
            return caps;
        }
        if (wait != WAIT_OBJECT_0) {
            // GPU driver cleanup can outlive termination. Do not wait for it on the capture thread.
            TerminateProcess(process.get(), 1);
            error = wait == WAIT_TIMEOUT ? "hardware startup exceeded 1500 ms" : "hardware startup wait failed";
        } else {
            error = std::format("hardware startup exited with 0x{:08X}", result);
        }
    } else {
        error = std::format("cannot start hardware check (Windows error {})", GetLastError());
    }
    error += "; using GDI and FFmpeg software encoding";
    impl->hardwareStartupFailed = true;
    impl->tryGraphics = false;
    return caps;
}
CaptureSetupTiming DesktopVideo::takeSetupTiming() { return std::exchange(impl->setup, {}); }
bool DesktopVideo::capturedNewImage() const { return impl->newImage; }
std::optional<CapturePipelineStats> DesktopVideo::pipelineStats() const
{
    return impl->pipeline ? std::optional(impl->pipeline->stats()) : std::nullopt;
}
void DesktopVideo::setSettings(VideoSettings settings) { impl->setSettings(settings); }
void DesktopVideo::restartEncoder() { impl->restartEncoder(); }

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
