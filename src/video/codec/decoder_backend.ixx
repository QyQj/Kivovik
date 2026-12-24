export module kivovik.video:decoder_backend;

import std;

export namespace kivovik {
enum class VideoCodec : std::uint8_t;

struct FrameMeta {
    std::uint32_t frameId = 0;
    int sourceWidth = 0;
    int sourceHeight = 0;
    int encodedWidth = 0;
    int encodedHeight = 0;
    bool isKeyFrame = false;
    VideoCodec codec{};
    bool streamStart = false;
    bool native444 = false;
};

struct DecodedPresentFrame {
    int width = 0;
    int height = 0;
    int sourceWidth = 0;
    int sourceHeight = 0;
    std::uint32_t decodeTimeUs = 0;
    bool hardwareDecoded = false;
    std::shared_ptr<std::uint32_t[]> pixels;
    std::shared_ptr<void> d3d11RgbaTexture;
};

// Both FFmpeg decoders on dual-slot AMF output can recover through seven missing pictures.
inline constexpr int maxH264LtrRecoveryDistance = 8;

class KeyFrameRequired : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class VideoDecoderBackend {
public:
    virtual ~VideoDecoderBackend() = default;
    // Consume one complete access unit. True means a new picture is ready.
    virtual bool decodePacket(std::span<const std::byte> accessUnit, const FrameMeta& meta) = 0;
    virtual DecodedPresentFrame presentLatest(int sourceWidth, int sourceHeight) = 0;
};

[[nodiscard]] std::unique_ptr<VideoDecoderBackend> makeSoftwareDecoder(VideoCodec codec);
[[nodiscard]] std::unique_ptr<VideoDecoderBackend> makeNativeHevc444Decoder(void* d3d11DisplayDevice);
[[nodiscard]] std::unique_ptr<VideoDecoderBackend> makeNativeAv1HighDecoder(void* d3d11DisplayDevice);
[[nodiscard]] std::unique_ptr<VideoDecoderBackend> makeD3d11vaDecoder(VideoCodec codec, void* d3d11DisplayDevice);
}
