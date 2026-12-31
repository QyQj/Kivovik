export module kivovik.video;

import std;
export import kivovik.congestion;
export import kivovik.desktop_geometry;
export import :encoder_backend;
export import :decoder_backend;

export namespace kivovik {
inline constexpr int desktopFrameMaxDimension = 8192;
inline constexpr int desktopFrameMaxPixels = 8192 * 4320;
inline constexpr int defaultDesktopFrameRate = 60;
inline constexpr int minDesktopFrameRate = 15;
inline constexpr int maxDesktopFrameRate = 144;
inline constexpr std::size_t maxDesktopFrameBytes = 4 * 1024 * 1024;
inline constexpr std::uint32_t defaultVideoBitrate = 12'000'000;
inline constexpr std::uint32_t minVideoBitrate = 1'000'000;
inline constexpr std::uint32_t minEncoderBitrate = 400'000;
inline constexpr std::uint32_t maxVideoBitrate = 100'000'000;

enum class VideoCodec : std::uint8_t { h264, hevc, av1 };
enum class EncoderPreference : std::uint8_t { automatic, hardware, software };
enum class VideoEncoder : std::uint8_t { software, hardware };
enum class CaptureBackend : std::uint8_t { wgc, dxgi };

constexpr bool usesVideoPipeline(VideoCodec codec)
{
    return codec == VideoCodec::h264 || codec == VideoCodec::hevc || codec == VideoCodec::av1;
}

inline constexpr std::array videoCodecs{VideoCodec::h264, VideoCodec::hevc, VideoCodec::av1};

constexpr std::uint32_t codecBit(VideoCodec codec)
{
    return 1u << std::to_underlying(codec);
}

inline constexpr std::uint32_t allVideoCodecs = codecBit(VideoCodec::h264) | codecBit(VideoCodec::hevc) | codecBit(VideoCodec::av1);

inline constexpr auto native444Formats = codecBit(VideoCodec::hevc) | codecBit(VideoCodec::av1);

struct DisplayResolution {
    int width = 0;
    int height = 0;

    bool operator==(const DisplayResolution&) const = default;
};

struct VirtualDisplayMode {
    int refreshMilliHz = 60'000;
    int bitsPerChannel = 8;
    bool hdr = false;
    bool privacy = false;

    bool operator==(const VirtualDisplayMode&) const = default;
};

inline constexpr std::size_t maxPhysicalScreens = 16;

struct ScreenInfo {
    ScreenId id;
    DisplayResolution size;
    int refreshMilliHz{};
    bool primary{};

    bool operator==(const ScreenInfo&) const = default;
};

struct VirtualScreen {
    DisplayResolution size;
    VirtualDisplayMode mode;
    ScreenId replaces;
    bool primary{};

    constexpr bool enabled() const { return size != DisplayResolution{}; }
    bool operator==(const VirtualScreen&) const = default;
};

using VirtualLayout = std::array<VirtualScreen, 8>;

namespace display {
using Instances = std::array<std::array<wchar_t, 200>, 8>;
std::vector<ScreenInfo> physicalScreens();
void selectScreen(ScreenId id);
void saveLayout(std::span<std::byte> snapshot);
void activateOutput(std::span<const std::byte> snapshot, const Instances& instances,
                    const VirtualLayout& layout, bool updating);
bool outputActive(std::span<const std::byte> snapshot, const Instances& instances, const VirtualLayout& layout);
void restoreLayout(std::span<const std::byte> snapshot);
bool verifyLayout(std::span<const std::byte> snapshot);
}

struct VideoCapabilities {
    DisplayResolution display;
    std::vector<DisplayResolution> resolutions;
    std::uint32_t hardwareCodecs = 0;
    std::uint32_t softwareCodecs = codecBit(VideoCodec::h264);
    bool canRenderLocalCursor = true;
    bool canSelectVideoEncryption = true;
    bool canSelectFrameRate = true;
    std::uint32_t paired444Codecs = 0;

    bool canUseDxgi = false;
    bool canUseH264Roi = false;
    std::uint32_t hardwareDecoders = 0;
    std::uint32_t native444Codecs = 0;
    bool canUseHevcRoi = false;
    bool canUseVirtualDisplay = false;
    bool signInOnly = false;
    bool canUseWgc = true;
    bool canSelectEncodeSkipping = false;
    std::vector<ScreenInfo> screens;

    constexpr CaptureBackend selectCapture(CaptureBackend requested) const
    {
        // With no GPU source the WGC wire value carries the software GDI path.
        if (!canUseDxgi) return CaptureBackend::wgc;
        return canUseWgc ? requested : CaptureBackend::dxgi;
    }

    constexpr bool supportsAmfRoi(VideoCodec codec) const
    {
        return ((codec == VideoCodec::h264 && canUseH264Roi) || (codec == VideoCodec::hevc && canUseHevcRoi))
            && (hardwareCodecs & codecBit(codec));
    }

    constexpr std::uint32_t chroma444Codecs() const
    {
        return paired444Codecs | native444Codecs;
    }

    bool operator==(const VideoCapabilities&) const = default;
};

struct VideoSettings {
    std::uint32_t bitrate = defaultVideoBitrate;
    DisplayResolution display;
    VideoCodec codec = VideoCodec::h264;
    EncoderPreference preference = EncoderPreference::automatic;
    bool localCursor = false;
    int frameRate = defaultDesktopFrameRate;
    bool chroma444 = false;

    CaptureBackend capture = CaptureBackend::dxgi;
    bool roiEnabled = false;

    bool native444 = false;

    std::optional<VirtualDisplayMode> virtualDisplay;
    bool allowEncodeSkipping = true;
    ScreenId screen;
    VirtualLayout outputs{};

    constexpr bool hasVirtualOutputs() const
    {
        return virtualDisplay || std::ranges::any_of(outputs, &VirtualScreen::enabled);
    }

    constexpr ScreenId selectedScreen() const
    {
        return virtualDisplay && screen == ScreenId{} ? ScreenId::virtualScreen(0) : screen;
    }

    constexpr VirtualLayout layout() const
    {
        // Single-output peers only describe their selected virtual primary.
        if (virtualDisplay && screen == ScreenId{})
            return {VirtualScreen{display, *virtualDisplay, {}, true}};
        return outputs;
    }

    constexpr void selectScreen(ScreenId id)
    {
        screen = id;
        const auto slot = id.slot();
        display = slot < 0 ? DisplayResolution{} : outputs[slot].size;
        if (slot < 0) virtualDisplay.reset();
        else virtualDisplay = outputs[slot].mode;
    }

    constexpr void selectChromaPath(const VideoCapabilities& caps)
    {
        native444 = chroma444 && (caps.native444Codecs & codecBit(codec));
    }
    bool operator==(const VideoSettings&) const = default;
};

constexpr bool screenChanged(const VideoSettings& current, const VideoSettings& next)
{
    return current.selectedScreen() != next.selectedScreen() || current.layout() != next.layout();
}

constexpr bool encoderFormatChanged(const VideoSettings& current, const VideoSettings& next)
{
    return current.frameRate != next.frameRate || current.codec != next.codec || current.chroma444 != next.chroma444
        || current.native444 != next.native444;
}

constexpr bool encoderParametersChanged(const VideoSettings& current, const VideoSettings& next)
{
    return current.bitrate != next.bitrate || encoderFormatChanged(current, next);
}

constexpr bool validDisplaySize(int width, int height)
{
    return width >= 48 && width <= desktopFrameMaxDimension && height >= 48 && height <= desktopFrameMaxDimension
        && width * height <= desktopFrameMaxPixels;
}

constexpr DisplayResolution evenVideoSize(DisplayResolution size)
{
    return {size.width & ~1, size.height & ~1};
}

constexpr bool validVideoSize(int width, int height)
{
    return validDisplaySize(width, height) && width % 2 == 0 && height % 2 == 0;
}

constexpr bool validVirtualDisplay(DisplayResolution size, VirtualDisplayMode mode)
{
    return validDisplaySize(size.width, size.height)
        && mode.refreshMilliHz >= 1'000 && mode.refreshMilliHz <= 1'000'000
        && (mode.bitsPerChannel == 10 || (mode.bitsPerChannel == 8 && !mode.hdr));
}

constexpr bool validVirtualLayout(const VirtualLayout& layout)
{
    bool primary = false;
    bool privacy = false;
    int count = 0;
    for (const auto& output : layout) {
        if (!output.enabled()) {
            if (output != VirtualScreen{}) return false;
            continue;
        }
        if (!validVirtualDisplay(output.size, output.mode)) return false;
        if (output.replaces != ScreenId{} && (!output.replaces.physical() || output.primary
            || std::ranges::count(layout, output.replaces, &VirtualScreen::replaces) != 1)) return false;
        if (output.primary && primary) return false;
        primary |= output.primary;
        privacy |= output.mode.privacy;
        ++count;
    }
    return !privacy || count == 1;
}

constexpr bool validVideoSettings(const VideoSettings& settings, unsigned minimumBitrate = minVideoBitrate)
{
    return settings.frameRate >= minDesktopFrameRate && settings.frameRate <= maxDesktopFrameRate
        && settings.bitrate >= minimumBitrate && settings.bitrate <= maxVideoBitrate
        && settings.codec <= VideoCodec::av1 && settings.preference <= EncoderPreference::software
        && (!settings.virtualDisplay || validVirtualDisplay(settings.display, *settings.virtualDisplay))
        && settings.capture <= CaptureBackend::dxgi
        && (!settings.roiEnabled || ((settings.codec == VideoCodec::h264 || settings.codec == VideoCodec::hevc)
            && settings.preference == EncoderPreference::hardware && !settings.chroma444))
        && (!settings.chroma444 || settings.preference == EncoderPreference::hardware)
        && (!settings.native444 || (settings.chroma444 && (native444Formats & codecBit(settings.codec))));
}

inline ScreenId activePrimaryScreen(std::span<const ScreenInfo> screens, const VirtualLayout& layout)
{
    const auto primary = std::ranges::find(screens, true, &ScreenInfo::primary);
    auto current = primary == screens.end() ? ScreenId{} : primary->id;
    for (int slot = 0; slot < int(layout.size()); ++slot) {
        const auto& output = layout[slot];
        if (output.primary || output.mode.privacy) return ScreenId::virtualScreen(slot);
        if (current.physical() && output.replaces == current) current = ScreenId::virtualScreen(slot);
    }
    return current;
}

inline bool selectedVirtualPrimary(const VideoCapabilities& caps, const VideoSettings& settings)
{
    return settings.virtualDisplay && settings.selectedScreen() == activePrimaryScreen(caps.screens, settings.layout());
}

inline bool supportedScreens(const VideoCapabilities& caps, const VideoSettings& settings)
{
    if (settings.hasVirtualOutputs() && !caps.canUseVirtualDisplay) return false;
    const auto id = settings.screen;
    if (id == ScreenId{}) return settings.outputs == VirtualLayout{};
    if (caps.screens.empty() || !validVirtualLayout(settings.outputs)) return false;

    const auto listed = [&](ScreenId screen) { return std::ranges::contains(caps.screens, screen, &ScreenInfo::id); };
    for (int slot = 0; slot < int(settings.outputs.size()); ++slot) {
        const auto& output = settings.outputs[slot];
        if (output.replaces.physical() && (!listed(output.replaces) || output.replaces == id)) return false;
        if (output.mode.privacy && slot != id.slot()) return false;
    }
    if (id.physical()) {
        const auto current = std::ranges::find(caps.screens, id, &ScreenInfo::id);
        return current != caps.screens.end() && !settings.virtualDisplay
            && (settings.display == DisplayResolution{} || (current->primary && !settings.hasVirtualOutputs()));
    }
    if (id.slot() < 0) return false;
    const auto& selected = settings.outputs[id.slot()];
    return selected.enabled() && settings.display == selected.size && settings.virtualDisplay == selected.mode;
}

inline bool supportedVideoSettings(const VideoCapabilities& capabilities, const VideoSettings& settings)
{
    if (!validVideoSettings(settings) || !supportedScreens(capabilities, settings)
        || settings.capture != capabilities.selectCapture(settings.capture)
        || (settings.roiEnabled && !capabilities.supportsAmfRoi(settings.codec))
        || (!capabilities.canSelectEncodeSkipping && !settings.allowEncodeSkipping)
        || (!capabilities.canSelectFrameRate && settings.frameRate != defaultDesktopFrameRate)
        || (!capabilities.canRenderLocalCursor && settings.localCursor)) return false;
    if (settings.virtualDisplay) {
        if (settings.display != evenVideoSize(settings.display) && (settings.preference == EncoderPreference::hardware
            || !(capabilities.softwareCodecs & codecBit(settings.codec)))) return false;
    }
    if (!settings.virtualDisplay && settings.display != DisplayResolution{}
        && (!validVideoSize(settings.display.width, settings.display.height)
            || (settings.display != capabilities.display
                && std::ranges::find(capabilities.resolutions, settings.display) == capabilities.resolutions.end())))
        return false;
    const auto bit = codecBit(settings.codec);
    if (settings.chroma444 && !((settings.native444 ? capabilities.native444Codecs : capabilities.paired444Codecs) & bit))
        return false;
    return (settings.preference != EncoderPreference::software && (capabilities.hardwareCodecs & bit))
        || (settings.preference != EncoderPreference::hardware && (capabilities.softwareCodecs & bit));
}

constexpr VideoCodec defaultVideoCodec(const VideoCapabilities& caps, EncoderPreference preference, bool chroma444 = false)
{
    if (preference == EncoderPreference::software) return VideoCodec::h264;
    const auto common = caps.hardwareCodecs & (chroma444 ? caps.chroma444Codecs() : caps.hardwareDecoders);
    for (auto codec : {VideoCodec::av1, VideoCodec::hevc})
        if (common & codecBit(codec)) return codec;
    return VideoCodec::h264;
}

inline VideoSettings selectVideoPreferences(VideoSettings settings, const VideoCapabilities& caps,
                                             bool automaticCodec = false, bool keepVirtualDisplay = false)
{
    if (!caps.canSelectEncodeSkipping) settings.allowEncodeSkipping = true;
    if (!caps.canSelectFrameRate) settings.frameRate = defaultDesktopFrameRate;
    settings.localCursor &= caps.canRenderLocalCursor;
    settings.capture = caps.selectCapture(settings.capture);
    // Only an explicit request during an authorized session may change the display topology.
    if (!keepVirtualDisplay && settings.screen != ScreenId{}) {
        settings.outputs = {};
        settings.selectScreen({});
    }
    if (settings.virtualDisplay ? !keepVirtualDisplay
                                : (settings.display != caps.display && !std::ranges::contains(caps.resolutions, settings.display))) {
        settings.virtualDisplay.reset();
        settings.display = {};
    }
    if (automaticCodec && !settings.roiEnabled)
        settings.codec = defaultVideoCodec(caps, settings.preference, settings.chroma444);
    if (settings.chroma444 && !(caps.hardwareCodecs & caps.chroma444Codecs() & codecBit(settings.codec))) {
        settings.chroma444 = false;
        if (automaticCodec || settings.codec != VideoCodec::h264) settings.preference = EncoderPreference::automatic;
        if (automaticCodec) settings.codec = defaultVideoCodec(caps, settings.preference);
    }
    settings.selectChromaPath(caps);
    settings.roiEnabled &= caps.supportsAmfRoi(settings.codec);
    if (!supportedVideoSettings(caps, settings) && settings.preference != EncoderPreference::software)
        settings.preference = EncoderPreference::automatic;
    if (!supportedVideoSettings(caps, settings)) settings.codec = VideoCodec::h264;
    return settings;
}

struct HostFrameTiming {
    int sendGapMs = 0;
    int captureWorkMs = 0;
    int sendQueueWaitMs = 0;
    int emptyCaptures = 0;
    int imagesWithoutOutput = 0;
    int socketQueueBytes = 0;
    int sourceGapMs = 0;

    bool operator==(const HostFrameTiming&) const = default;
};

struct VideoEncodeTiming {
    std::chrono::steady_clock::time_point captured, encodeStart, encodeFinish;
};

enum class DxgiInput { none, direct, copy, retained, unsupported };

struct DxgiFrameTiming {
    unsigned refreshMilliHz = 0;
    int gpuPriority = -8;
    std::int32_t prioritySetResult = 0, priorityReadResult = 0;
    std::int64_t presentAgeUs = -1, presentGapUs = -1;
    std::int64_t pollGapUs = -1, maxPollGapUs = -1;
    std::int64_t maxWakeLateUs = -1, wakeToPollUs = -1;
    std::int64_t releaseToAcquireUs = -1, acquireCallUs = -1, releaseToPollUs = -1;
};

struct GpuFrameTiming {
    DxgiInput input = DxgiInput::none;
    unsigned timeouts = 0;
    std::chrono::steady_clock::duration acquire{}, releaseWait{}, release{};
    std::int64_t copyUs = -1, shaderUs = -1, stageUs = -1, totalUs = -1;
    bool splitFence = false;
    DxgiFrameTiming dxgi;
};

struct PipelineFrameTiming {
    using Time = std::chrono::steady_clock::time_point;
    Time acquired{}, prepared{}, requested{}, picked{}, encodeStart{}, encodeFinish{};
    std::int64_t sourceUs = -1;
    unsigned accumulatedFrames = 0;
    unsigned replaced = 0;
    bool reused = false;
    // Use the old alignment gap before submitLock. Desktop workers share this structure.
    std::uint8_t refinementWeights = 0;
    std::uint32_t refinedBlocks = 0;
    Time::duration submitLock{}, submit{}, fenceWait{}, readLock{}, dirtyRead{}, roiBuild{};
    bool compared = false, bypassed = false, probe = false, roiBuilt = false;
    unsigned dirtyMapBusy = 0;
    bool dirtyMapSkipped = false;
    GpuFrameTiming gpu;
    std::optional<VplResetTiming> vplReset;
    unsigned labTargetBps = 0, labAppliedBps = 0;
    bool labFixedBitrate = false;
    bool labGpuPattern = false;
};

struct RtpVideoTiming {
    std::uint16_t encodeStartMs, encodeFinishMs, packetizationMs, pacerExitMs;

    bool operator==(const RtpVideoTiming&) const = default;
};

struct FrameTiming {
    std::int64_t number = 0;
    std::chrono::steady_clock::time_point receivedAt{};
    std::chrono::steady_clock::time_point dequeuedAt{};
    int arrivalGapMs = 0;
    int assembleMs = 0;
    std::optional<HostFrameTiming> host;
    std::optional<RtpVideoTiming> rtp;
    std::chrono::steady_clock::time_point queuedForPresentationAt{};
};

struct VideoRectangle {
    int x, y, width, height;

    constexpr bool within(int boundsWidth, int boundsHeight) const {
        return x >= 0 && y >= 0 && width > 0 && height > 0
            && x <= boundsWidth - width && y <= boundsHeight - height;
    }
    bool operator==(const VideoRectangle&) const = default;
};

struct DirtyRegionStats {
    int dirtyBlocks = 0, outputRects = 0;
    int addedBlocks = 0;
    int compareUs = 0, regionUs = 0;
};

struct VideoRecovery {
    // Tokens name the exact encoded contents of slots 0 and 1.
    std::array<std::uint64_t, 2> confirmedLtr{};
    int ltrDistance = 0;

    bool requiresIdr() const { return confirmedLtr == std::array<std::uint64_t, 2>{}; }
    bool operator==(const VideoRecovery&) const = default;
};

// An image has a nonzero presentation time. Zero identifies duplication open/error events.
struct DxgiObservation {
    std::chrono::steady_clock::time_point acquired;
    std::int64_t presentUs{};
    unsigned accumulated{};
    std::int32_t result{};
};

struct VideoCaptureRate {
    unsigned bitrate = 0;
    int frameRate = 0;
    int minQp = 0;
    double pendingMs = 0;
    congestion::RateDecision budget;
    std::optional<VideoRecovery> recovery;
    std::function<void()> outputReady;
    bool outputOnly = false;
    bool retryHardware = false;
    bool regionalChroma = false;
    std::function<void(DxgiObservation)> observeDxgi;
    std::function<bool()> authorizeDxgi;
};

struct AmfH264FrameStats {
    int frameBudgetRate = 0;
    int minQp = 0;
    bool canChangeMinQp = true;
    std::optional<int> averageQp;
    unsigned targetBitrate = 0;
    std::size_t outputBytes = 0;
    std::optional<int> maxQp;
    std::size_t maxAuBytes = 0;
    bool roiAttached = false;
    double dirtyRatio = -1.0;
};

struct EncodedVideoFrame {
    int width = 0;
    int height = 0;
    std::vector<std::byte> bytes;
    bool keyFrame = false;
    VideoEncoder encoder = VideoEncoder::software;
    bool streamStart = false;
    VideoCodec codec = VideoCodec::h264;
    std::uint32_t encodeTimeUs = 0;
    bool localCursor = false;
    int frameRate = defaultDesktopFrameRate;

    FrameTiming timing;
    bool chroma444 = false;
    std::optional<DirtyRegionStats> dirtyRegions;
    std::optional<VideoEncodeTiming> encodeTiming;
    std::optional<PipelineFrameTiming> pipelineTiming;
    std::size_t rejectedBytes = 0;
    std::optional<AmfH264FrameStats> amfH264;
    bool ltrRecovery = false;
    std::int8_t markedLtrSlot = -1;
    std::uint64_t ltrToken = 0;
    std::optional<congestion::RateDecision> appliedBudget;

    int sourceWidth = 0, sourceHeight = 0;
    bool drsAtLowestTier = false;

    bool native444 = false;
    bool usedMainReference = false;
    std::span<const std::byte> chromaTileMaps() const;
    bool pairedChroma() const { return chroma444 && !native444; }
    std::span<const std::byte> bytesWithoutFiller() const;
    std::optional<std::array<std::span<const std::byte>, 2>> chromaSubframes() const;
};

struct DecodedVideoFrame {
    int width;
    int height;
    std::shared_ptr<std::uint32_t[]> pixels;
    std::uint32_t decodeTimeUs = 0;
    bool hardwareDecoded = false;
    std::shared_ptr<void> d3d11RgbaTexture;
    int sourceWidth = 0, sourceHeight = 0;
};

class SoftwareVideoEncoder {
public:
    SoftwareVideoEncoder(int width, int height, VideoSettings settings = {});
    ~SoftwareVideoEncoder();
    bool supportsIndependentRefresh() const;
    bool tryUpdateBitrate(unsigned bitrate);
    std::optional<EncodedVideoFrame> encode(std::span<const std::uint32_t> bgra, bool refresh = false);
    std::optional<EncodedVideoFrame> encodeNv12(std::span<const std::byte> nv12, bool refresh = false);
    std::optional<EncodedVideoFrame> encodeNv12(const CpuNv12View& nv12, bool refresh);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

class VideoDecoder {
public:
    explicit VideoDecoder(void* d3d11DisplayDevice = nullptr);
    ~VideoDecoder();
    std::optional<DecodedVideoFrame> decode(const EncodedVideoFrame& frame);
    bool decodePacket(const EncodedVideoFrame& frame);
    std::optional<DecodedVideoFrame> presentLatest(const EncodedVideoFrame& frame);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

std::uint32_t availableVideoDecoders();
struct HardwareDecoderCapabilities {
    std::uint32_t codecs = 0;
    std::uint32_t paired444Codecs = 0;
    std::uint32_t native444Codecs = 0;
};
EncodedVideoFrame native444DecoderSample(VideoCodec codec, bool keyFrame);
HardwareDecoderCapabilities availableHardwareVideoDecoders();
HardwareDecoderCapabilities availableHardwareVideoDecoders(void* d3d11DisplayDevice);

struct CapturePickup {
    std::chrono::steady_clock::time_point pickedAt;
    std::int64_t sourceUs, sourceDeltaUs;
    bool waited, replacedOlder;
    std::chrono::steady_clock::time_point lastNotification;
    int sourceGapMs = 0;
    unsigned accumulatedFrames = 0;
};

struct CaptureSetupTiming {
    int wgcMs = -1, dxgiMs = -1, hardwareEncoderMs = -1, softwareEncoderMs = -1;
    std::string hardwareError;
    std::string pipelineError;
    int pipelineRetryMs = -1;
};

struct CapturePipelineStats {
    std::uint64_t preprocessed = 0;
    std::uint64_t overwritten = 0;
    std::uint64_t staticTicks = 0;
    unsigned queuedFrames = 0;
    double pendingMs = 0;
    bool roiBypassed = false;
    bool refinementPending = false;
    std::uint64_t roiProbes = 0;
    unsigned drsTier = 0;
    bool drsAtLowestTier = false;
};

// Reuse encoder results only for the same DXGI adapter.
// Each worker still checks capture access and output capabilities on its desktop.
struct SessionEncoders {
    std::uint64_t adapter{};
    std::uint32_t codecs{};
    std::uint32_t native444Codecs{};
    bool h264Roi{}, hevcRoi{};
};

class DesktopVideo {
public:
    DesktopVideo();
    ~DesktopVideo();
    static std::jthread prepareEncoders(const std::wstring& cacheDirectory);
    static SessionEncoders preparedEncoders();
    static int probeHardware(std::string_view stage);
    VideoCapabilities capabilities(std::string& error, SessionEncoders* known = nullptr,
                                   std::optional<CaptureBackend> backend = {});
    void refreshDisplayModes(VideoCapabilities& capabilities) const;
    bool capturedNewImage() const;
    bool virtualDisplayIntact() const;
    bool displayRestoreFailed() const noexcept;
    void suspendCapture();
    std::optional<CapturePipelineStats> pipelineStats() const;
    CaptureSetupTiming takeSetupTiming();
    void setSettings(VideoSettings settings);
    void restartEncoder();
    bool requestIndependentRefresh(VideoRecovery recovery = {});
    std::optional<EncodedVideoFrame> capture(std::optional<CapturePickup>& pickup, std::string& error,
                                             VideoCaptureRate rate = {});

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}

export namespace kivovik {
class FusedPreprocessUnavailable : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

enum class RefinementMode : std::uint8_t { off, predictive, weighted, twoPass, automatic };

struct CapturePipelineOptions {
    EncoderConfig encoder;
    // Empty selects the injectable offscreen source.
    std::optional<CaptureBackend> desktopSource;
    // Only offscreen sources may override the default DXGI adapter.
    std::optional<std::uint64_t> offscreenAdapterLuid;
    bool localCursor = true;
    bool allowDynamicResolution = false;
    bool enableDirtyTracking = true;
    std::shared_ptr<const EncoderRegistry> registry;
    std::shared_ptr<std::atomic<bool>> softwareFallback;
    bool enableRoi = false;
    bool allowEncodeSkipping = true;
    bool externallyScheduled = false;
    bool enableAutoDrs = false;
    RefinementMode refinement = RefinementMode::off;
    // Called by the encoder thread after publishing a frame.
    std::function<void()> outputReady;
    std::function<void(DxgiObservation)> observeDxgi;
    // Invoked on the DXGI thread when opening duplication and validating acquired images.
    std::function<bool()> authorizeDxgi;
    // Capture thread only. Draw into the borrowed ID3D11Texture2D before returning.
    std::function<void(void* bgraTexture, std::uint64_t sequence)> drawOffscreen;
};

struct PipelineEncodedFrame {
    static constexpr std::size_t headerBytes = 24;
    std::shared_ptr<std::byte[]> slab;
    DisplayResolution sourceSize;
    DisplayResolution encodedSize;
    EncodeFrameResult result;
    bool fullFrameDirty = false;
    std::size_t dirtyBlocks = 0;
    bool streamStart = false;

    bool ltrRecovery = false;
    std::uint64_t ltrToken = 0;
    std::optional<congestion::RateDecision> appliedBudget;

    bool drsAtLowestTier = false;

    int sourceGapMs = 0;
    int encodedFrameRate = 0;
    std::size_t totalBlocks = 0;
    PipelineFrameTiming timing;

    std::span<std::byte> header() const { return {slab.get(), headerBytes}; }
    std::span<const std::byte> payload() const { return {slab.get() + headerBytes, result.payloadBytes}; }
};

class CapturePipeline {
public:
    explicit CapturePipeline(CapturePipelineOptions options);
    ~CapturePipeline();

    // Offscreen frames contain tightly packed BGRA8 rows. One capture producer
    // may replace a pending source before the capture thread picks it up.
    void submitBgra(DisplayResolution size, std::vector<std::uint32_t> pixels);
    void submitGpuFrame(DisplayResolution size, std::uint64_t sequence);
    void setEncodedSize(DisplayResolution size);
    void setFrameRate(int frameRate);
    void setAllowEncodeSkipping(bool allow);
    bool restoreLocalCursor();
    void setPendingMs(double pendingMs);
    void setEncoderRate(std::uint32_t targetBitrateBps, std::uint8_t minQp);
    void requestReference(ReferenceMode mode, std::uint8_t ltrSlot = 0);
    void requestRecovery(VideoRecovery recovery);
    void requestFrame(const VideoCaptureRate& rate);
    CapturePipelineStats stats() const;

    // Exactly one downstream consumer. The slab remains valid until released.
    std::optional<PipelineEncodedFrame> waitFrame(std::chrono::milliseconds timeout);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
