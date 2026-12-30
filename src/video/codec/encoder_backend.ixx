export module kivovik.video:encoder_backend;

import std;

export namespace kivovik {
enum class VideoCodec : std::uint8_t;
enum class EncoderPreference : std::uint8_t;

enum class EncoderInputMemory : std::uint8_t { GpuD3d11Nv12 = 0, CpuNv12 = 1, GpuD3d11Rgb = 2 };

struct EncoderBackendCaps {
    EncoderInputMemory inputMemory = EncoderInputMemory::GpuD3d11Nv12;
    std::uint16_t roiBlockSize = 0;
    std::uint8_t maxLtrFrames = 0;
    bool supportsLiveBitrate = false;
    bool reportsFrameQp = false;
    std::uint16_t maxRoiRectangles = 0;
};

enum class RoiBlockClass : std::uint8_t { MotionCompress = 0, StaticNeutral = 1, StaticRefine = 2 };
enum class ReferenceMode : std::uint8_t { NormalP, MarkLtr, RecoverFromLtr, ForceKeyFrame };

struct EncodeFrameParams {
    std::uint32_t targetBitrateBps = 0;
    std::uint32_t vbvBufferBits = 0;
    std::uint32_t maxPFrameBits = 0;
    std::uint8_t minQp = 0;
    ReferenceMode refMode = ReferenceMode::NormalP;
    std::uint8_t ltrSlot = 0;
    std::span<const RoiBlockClass> roiBlocks;
    // Borrowed from the encode thread for one synchronous submission.
    std::span<const std::uint32_t> mainTiles, auxTiles;
    bool sendAux = true;
    // Precomputed separately from the main picture and the two desktop masks.
    std::span<const RoiBlockClass> auxRoiBlocks;
};

struct VplResetTiming {
    unsigned previousBps, requestedBps, appliedBps;
    int status;
    unsigned resetUs, reopenUs;
    unsigned resetCount, reopenCount;
    bool reopened;
};

struct EncodeFrameResult {
    std::size_t payloadBytes = 0;
    bool isKeyFrame = false;
    bool isHardware = false;
    std::int8_t markedLtrSlot = -1;
    std::uint8_t referencedLtrMask = 0;
    std::uint8_t avgQp = 0;
    std::uint8_t maxQp = 0;
    std::uint32_t encodeTimeUs = 0;
    std::uint32_t appliedBitrateBps = 0;
    std::uint8_t appliedMinQp = 0;
    bool roiAttached = false;
    bool qpReported = false;
    std::size_t maxAuBytes = 0;
    // Input was consumed but no complete access unit is ready yet.
    bool needsInput = false;
    bool usedMainReference = false;
    bool auxRoiAttached = false;
    std::uint32_t refinedBlocks = 0;
    std::size_t auxiliaryBytes = 0;
    std::optional<VplResetTiming> vplReset;
};

struct EncoderConfig {
    int width = 0;
    int height = 0;
    int frameRate = 60;
    std::uint32_t bitrateBps = 12'000'000;
    std::uint32_t vbvBufferBits = 0;
    // Definitions in the primary interface give h264 and automatic the zero value.
    VideoCodec codec{};
    EncoderPreference preference{};
    std::uint32_t adapterVendorId = 0;
    void* nativeD3d11Device = nullptr; // Borrowed during provider creation.
    bool pairedChroma = false;
    bool native444 = false;

    bool regionalChroma = false;
    bool regionalWeights = false;

    // A complete legacy pair consumes two pictures on every desktop tick.
    constexpr int pictureRate() const { return pairedChroma && !regionalChroma ? 2 * frameRate : frameRate; }
};

struct CpuNv12View {
    std::span<const std::byte> yPlane;
    std::span<const std::byte> uvPlane;
    std::size_t yStride = 0;
    std::size_t uvStride = 0;
    int width = 0;
    int height = 0;

    [[nodiscard]] static std::optional<CpuNv12View> fromContiguous(
        std::span<const std::byte> bytes, int width, int height) noexcept;
};

// The caller owns both forms of input for the duration of encode().
struct EncodeFrameInput {
    CpuNv12View cpuNv12;
    void* gpuD3d11Nv12Texture = nullptr;
    void* gpuD3d11RgbTexture = nullptr;
};

class VideoEncoderBackend {
public:
    virtual ~VideoEncoderBackend() = default;
    virtual EncoderBackendCaps caps() const noexcept = 0;
    virtual std::optional<EncodeFrameResult> encode(const EncodeFrameInput& input,
        const EncodeFrameParams& params, std::span<std::byte> dstBuffer) = 0;

    // Two ordinary D3D11 NV12 pictures share the rate and destination. An empty
    // result declines both inputs before submission. Failures after submission throw.
    virtual std::optional<std::array<EncodeFrameResult, 2>> encodeNv12Pair(
        void* mainTexture, void* auxTexture, const EncodeFrameParams& params, std::span<std::byte> destination)
    {
        return {};
    }
};

class EncoderProvider {
public:
    virtual ~EncoderProvider() = default;
    virtual std::string_view name() const noexcept = 0;
    virtual std::uint32_t vendorId() const noexcept = 0;
    virtual bool isHardware() const noexcept = 0;
    virtual bool supports(VideoCodec codec) const noexcept = 0;
    virtual std::unique_ptr<VideoEncoderBackend> create(const EncoderConfig& config) = 0;
};

class EncoderRegistry {
public:
    EncoderRegistry();
    void registerProvider(std::unique_ptr<EncoderProvider> provider);
    // The registry owns candidates. The encode thread consumes the list in order.
    [[nodiscard]] std::vector<EncoderProvider*> hardwareCandidates(const EncoderConfig& config) const;
    // Explicit hardware selection requires a working hardware provider.
    [[nodiscard]] std::unique_ptr<VideoEncoderBackend> create(const EncoderConfig& config) const;

private:
    std::unique_ptr<EncoderProvider> software_;
    std::array<std::unique_ptr<EncoderProvider>, 3> hardware_;
    std::vector<std::unique_ptr<EncoderProvider>> providers_;
};
}

namespace kivovik {
std::unique_ptr<EncoderProvider> makeSoftwareProvider();
std::unique_ptr<EncoderProvider> makeAmdAmfProvider();
std::unique_ptr<EncoderProvider> makeNativeProvider(std::uint32_t vendor);
std::unique_ptr<VideoEncoderBackend> makeNvencEncoder(const EncoderConfig& config);
std::unique_ptr<VideoEncoderBackend> makeVplEncoder(const EncoderConfig& config);
std::unique_ptr<VideoEncoderBackend> makeLibx264Encoder(const EncoderConfig& config);
std::unique_ptr<VideoEncoderBackend> makeSoftwareFfmpegEncoder(const EncoderConfig& config);
}
