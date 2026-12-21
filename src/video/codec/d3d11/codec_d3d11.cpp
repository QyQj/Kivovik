module;
#include <d3d11.h>

module kivovik.video:d3d11_encoder;

import std;
import kivovik.video;

namespace kivovik {
using EncoderSurface = std::shared_ptr<ID3D11Texture2D>;
using EncoderSurfaces = std::array<EncoderSurface, 2>;

enum class HardwarePath { amf, nativeGpu, compatibility };

constexpr HardwarePath hardwarePath(std::uint32_t vendor)
{
    if (vendor == 0x1002) return HardwarePath::amf;
    if (vendor == 0x10de || vendor == 0x8086) return HardwarePath::nativeGpu;
    return HardwarePath::compatibility;
}

VideoCapabilities softwareEncoderCapabilities();
bool probeEncoderFeature(ID3D11Device& device, std::string_view stage);

constexpr bool useCapturePipeline(const VideoSettings& settings, HardwarePath path)
{
    if (!usesVideoPipeline(settings.codec)) return false;
    if (settings.nativeHevc444) return path == HardwarePath::nativeGpu;
    if (settings.chroma444) return path != HardwarePath::compatibility;
    return path != HardwarePath::compatibility || settings.preference == EncoderPreference::software;
}

bool canWriteNv12Planes(ID3D11Device& device);

constexpr unsigned amfH264AccessUnitBits(unsigned bitrate) { return bitrate / 16; }

constexpr bool amfH264LowBitsPerPixel(unsigned bitrate, unsigned frameRate, unsigned pixels)
{
    return std::uint64_t(bitrate / frameRate) * 32 < pixels;
}
constexpr unsigned amfH264AccessUnitBits(unsigned bitrate, unsigned frameRate)
{
    return std::min(amfH264AccessUnitBits(bitrate), bitrate / frameRate);
}
constexpr unsigned amfH264BufferBits(unsigned bitrate, unsigned frameRate, bool lowBitsPerPixel)
{
    return std::max(lowBitsPerPixel ? 1000u : bitrate / 10, 2 * bitrate / frameRate);
}

constexpr int chroma444Dimension(int size) { return (size + 15) & ~15; }

class Chroma444Packer {
public:
    explicit Chroma444Packer(ID3D11Device& device);
    ~Chroma444Packer();
    void pack(ID3D11Texture2D& source, const EncoderSurfaces& output);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

class DesktopChanges {
public:
    DesktopChanges(ID3D11Device& device, int width, int height);
    ~DesktopChanges();
    void submit(ID3D11Texture2D& source);
    std::span<const std::uint32_t> readMasks();

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

class Chroma444Compositor {
public:
    Chroma444Compositor(ID3D11Device& device, bool regional);
    ~Chroma444Compositor();
    std::shared_ptr<void> combine(ID3D11Texture2D& main, UINT mainSlice, ID3D11Texture2D& aux, UINT auxSlice,
                                  int width, int height, std::span<const std::byte> maps = {},
                                  bool hasMain = true, bool hasAux = true);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

struct Nv12SurfaceViews {
    std::shared_ptr<ID3D11VideoProcessorOutputView> video;
    std::shared_ptr<ID3D11UnorderedAccessView> chroma;
};

class Nv12Preprocessor {
public:
    Nv12Preprocessor(ID3D11Device& device, int width, int height, int frameRate);
    ~Nv12Preprocessor();
    EncoderSurface createSurface(Nv12SurfaceViews& views);
    // True when the compute pass reads BGRA after the video processor.
    bool prepare(ID3D11Texture2D& bgra, const Nv12SurfaceViews& views);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

class HardwareVideoEncoder {
public:
    HardwareVideoEncoder(ID3D11Device& device, int width, int height, VideoSettings settings);
    ~HardwareVideoEncoder();

    bool supportsIndependentRefresh() const;
    bool tryUpdateBitrate(unsigned bitrate);
    std::optional<EncodedVideoFrame> encode(const EncoderSurfaces& surfaces,
                                           std::optional<std::span<const VideoRectangle>> roi = {}, bool refresh = false,
                                           VideoCaptureRate rate = {});

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
