module kivovik.tests;

import kivovik.video;
import std;

namespace kivovik::tests {
namespace {
constexpr EncoderConfig config{.width = 96, .height = 64, .frameRate = 60,
    .bitrateBps = 2'000'000, .vbvBufferBits = 100'000};

class MockProvider final : public EncoderProvider {
public:
    std::string_view name() const noexcept override { return "Mock"; }
    std::uint32_t vendorId() const noexcept override { return 0xffff; }
    bool isHardware() const noexcept override { return true; }
    bool supports(VideoCodec codec) const noexcept override { return codec == VideoCodec::h264; }
    std::unique_ptr<VideoEncoderBackend> create(const EncoderConfig&) override
    {
        ++calls;
        return std::move(backend);
    }

    std::unique_ptr<VideoEncoderBackend> backend;
    int calls = 0;
};

void checkRegistry()
{
    EncoderRegistry registry;
    auto provider = std::make_unique<MockProvider>();
    auto& mock = *provider;
    mock.backend = registry.create(config);
    require(mock.backend != nullptr, "v2 software H.264 provider unavailable");
    const auto* hardwareChoice = mock.backend.get();
    registry.registerProvider(std::move(provider));

    auto selected = config;
    // Keep the opaque test device out of real hardware providers, including AV1.
    int device = 0;
    selected.adapterVendorId = 0xffff;
    require(registry.create(selected) != nullptr && mock.calls == 0, "v2 hardware requires a device");
    selected.nativeD3d11Device = &device;
    selected.preference = EncoderPreference::software;
    require(registry.create(selected) != nullptr && mock.calls == 0, "v2 explicit software queried hardware");
    selected.preference = EncoderPreference::automatic;
    for (const auto vendor : {0x10deu, 0x8086u}) {
        selected.adapterVendorId = vendor;
        for (auto codec : videoCodecs) {
            selected.codec = codec;
            const auto candidates = registry.hardwareCandidates(selected);
            require(candidates.size() == 1 && candidates.front()->vendorId() == vendor
                && candidates.front()->name() == (vendor == 0x10de ? "NVIDIA NVENC" : "Intel oneVPL"),
                "Select the native GPU provider before any software fallback");
            selected.preference = EncoderPreference::software;
            require(registry.hardwareCandidates(selected).empty(), "Manual software must bypass native providers");
            selected.preference = EncoderPreference::automatic;
        }
    }
    selected.codec = VideoCodec::h264;
    selected.adapterVendorId = 0xfffe;
    require(registry.create(selected) != nullptr && mock.calls == 0, "v2 unregistered vendor did not fall back");
    selected.adapterVendorId = 0xffff;
    const auto hardware = registry.create(selected);
    require(hardware.get() == hardwareChoice && mock.calls == 1, "v2 vendor did not select registered provider");
    require(registry.create(selected) != nullptr && mock.calls == 2, "v2 hardware initialization did not fall back");
    selected.preference = EncoderPreference::hardware;
    require(!registry.create(selected) && mock.calls == 3, "v2 explicit hardware fell back to software");
    selected.codec = VideoCodec::av1;
    require(!registry.create(selected) && mock.calls == 3, "v2 provider called for unsupported format");
}

bool hasNal(std::span<const std::byte> bytes, unsigned nalType)
{
    for (std::size_t i = 3; i < bytes.size(); ++i) {
        if (bytes[i - 3] == std::byte{0} && bytes[i - 2] == std::byte{0} && bytes[i - 1] == std::byte{1}
            && (std::to_integer<unsigned>(bytes[i]) & 31) == nalType) return true;
    }
    return false;
}

void checkNeutralPixel(std::uint32_t pixel, int level)
{
    const auto red = (pixel >> 16) & 255;
    const auto green = (pixel >> 8) & 255;
    const auto blue = pixel & 255;
    require(red == green && red == blue && (pixel >> 24) == 255
        && std::abs(static_cast<int>(green) - level) <= 4, "v2 BGRA contrast or neutral balance");
}

void checkRoundTrip()
{
    EncoderRegistry registry;
    auto encoder = registry.create(config);
    auto decoder = makeSoftwareDecoder(VideoCodec::h264);
    auto eagerDecoder = makeSoftwareDecoder(VideoCodec::h264);
    require(encoder && decoder && eagerDecoder, "v2 create round trip backends");
    const auto caps = encoder->caps();
    require(caps.inputMemory == EncoderInputMemory::CpuNv12 && caps.roiBlockSize == 16
        && caps.maxLtrFrames == 0 && caps.supportsLiveBitrate, "v2 x264 capabilities");
    require(!decoder->presentLatest(0, 0).pixels, "v2 decoder presented before receiving an access unit");

    constexpr int pixelCount = config.width * config.height;
    std::vector<std::byte> nv12(pixelCount * 3 / 2, std::byte{128});
    require(!CpuNv12View::fromContiguous(std::span(nv12).first(nv12.size() - 1), config.width, config.height),
        "v2 accepted truncated contiguous NV12");
    const EncodeFrameInput input{*CpuNv12View::fromContiguous(nv12, config.width, config.height)};
    std::vector<std::byte> dst(32 * 1024);
    FrameMeta meta{.sourceWidth = 192, .sourceHeight = 128,
        .encodedWidth = config.width, .encodedHeight = config.height};
    const std::array modes{ReferenceMode::ForceKeyFrame, ReferenceMode::RecoverFromLtr};
    const auto submit = [&](const EncodeFrameParams& params, bool idr, std::span<std::byte> buffer) {
        const auto encoded = encoder->encode(input, params, buffer);
        require(encoded && encoded->isKeyFrame == idr && !encoded->isHardware && encoded->markedLtrSlot == -1
            && encoded->referencedLtrMask == 0 && encoded->encodeTimeUs > 0, "v2 unexpected H.264 frame type");
        if (params.targetBitrateBps)
            require(encoded->appliedBitrateBps == params.targetBitrateBps, "Report live x264 bitrate changes");
        const auto payload = buffer.first(encoded->payloadBytes);
        require(!hasNal(payload, 12), "v2 leaked Annex-B filler");
        require(idr ? (hasNal(payload, 7) && hasNal(payload, 8) && hasNal(payload, 5))
            : (hasNal(payload, 1) && !hasNal(payload, 5)), "v2 Annex-B access unit");
        meta.isKeyFrame = idr;
        ++meta.frameId;
        require(decoder->decodePacket(payload, meta), "v2 H.264 DPB advance");
        return payload;
    };

    for (int frame = 0; frame < 270; ++frame) {
        const auto gray = std::byte(frame < 5 ? 16 + frame * 28 : 96);
        std::ranges::fill(std::span(nv12).first(pixelCount), gray);
        if (frame >= 5) {
            for (int y = 16; y < 32; ++y)
                std::ranges::fill(std::span(nv12).subspan(y * config.width + 16, 16), std::byte{235});
        }
        const auto params = frame >= 3
            ? EncodeFrameParams{.targetBitrateBps = 3'000'000, .vbvBufferBits = 150'000}
            : EncodeFrameParams{};
        // Flat P pictures fit here only after stripping x264's CBR filler.
        const auto room = frame > 8 ? std::span(dst).first(128) : std::span(dst);
        const auto payload = submit(params, frame == 0, room);
        if (frame > 5) continue;
        require(eagerDecoder->decodePacket(payload, meta), "v2 eager decoder DPB advance");
        const auto eager = eagerDecoder->presentLatest(0, 0);
        if (frame != 5) continue;
        const auto latest = decoder->presentLatest(0, 0);
        require(latest.pixels && latest.width == 96 && latest.height == 64 && latest.sourceWidth == 192
            && latest.sourceHeight == 128 && !latest.hardwareDecoded && latest.decodeTimeUs > 0,
            "v2 present after six consecutive decodes");
        require(eager.pixels && std::ranges::equal(std::span(latest.pixels.get(), pixelCount),
            std::span(eager.pixels.get(), pixelCount)), "v2 latest picture differs from eager presentation");
        checkNeutralPixel(latest.pixels[0], 93);
        checkNeutralPixel(latest.pixels[20 * config.width + 20], 255);
    }

    const auto first = decoder->presentLatest(0, 0);
    const auto second = decoder->presentLatest(0, 0);
    require(first.pixels && second.pixels && first.pixels.get() != second.pixels.get(),
        "v2 present overwrote a retained pixel buffer");
    const auto heldPixel = first.pixels[0];
    std::ranges::fill(std::span(nv12).first(pixelCount), std::byte{16});

    for (const auto mode : modes) {
        const auto payload = submit({.refMode = mode}, true, dst);
        auto fresh = makeSoftwareDecoder(VideoCodec::h264);
        require(fresh && fresh->decodePacket(payload, meta), "v2 forced refresh was not independently decodable");
        const auto present = decoder->presentLatest(0, 0);
        const auto expected = fresh->presentLatest(0, 0);
        require(present.pixels && expected.pixels
            && std::ranges::equal(std::span(present.pixels.get(), pixelCount), std::span(expected.pixels.get(), pixelCount))
            && first.pixels[0] == heldPixel && second.pixels[0] == heldPixel, "v2 retained pixel ownership or IDR content");
        submit({}, false, dst);
    }

    std::array tooSmall{std::byte{0xaa}};
    require(!encoder->encode(input, {}, tooSmall) && tooSmall.front() == std::byte{0xaa},
        "v2 short destination was written");
    submit({}, true, dst);

    constexpr EncoderConfig resized{.width = 82, .height = 50, .frameRate = 90};
    auto resizedEncoder = registry.create(resized);
    require(resizedEncoder != nullptr, "v2 create resized encoder");
    constexpr int stride = 96;
    std::vector<std::byte> y(stride * resized.height, std::byte{126});
    std::vector<std::byte> uv(stride * resized.height / 2, std::byte{128});
    const EncodeFrameInput padded{{y, uv, stride, stride, resized.width, resized.height}};
    const auto resizedFrame = resizedEncoder->encode(padded, {}, dst);
    require(resizedFrame && resizedFrame->isKeyFrame
        && decoder->decodePacket(std::span(dst).first(resizedFrame->payloadBytes), {
            .encodedWidth = resized.width, .encodedHeight = resized.height, .isKeyFrame = true}),
        "v2 decoder rejected a new coded resolution");
    const auto picture = decoder->presentLatest(164, 100);
    require(picture.pixels && picture.width == 82 && picture.height == 50
        && picture.sourceWidth == 164 && picture.sourceHeight == 100, "v2 resized encoded/source dimensions");
    checkNeutralPixel(picture.pixels[81 + 49 * 82], 128);

    for (std::size_t i = 0; i < uv.size(); i += 2) {
        uv[i] = std::byte{90};
        uv[i + 1] = std::byte{180};
    }
    const auto color = resizedEncoder->encode(padded, {}, dst);
    require(color && !color->isKeyFrame && decoder->decodePacket(std::span(dst).first(color->payloadBytes), {
        .encodedWidth = resized.width, .encodedHeight = resized.height}), "v2 resized stream prediction");
    const auto colored = decoder->presentLatest(164, 100);
    require(colored.pixels != nullptr, "v2 present resized color frame");
    const auto pixel = colored.pixels[0];
    require(((pixel >> 16) & 255) > 200 && (pixel & 255) < 75, "v2 NV12 interleaved UV order");

    submit({.refMode = ReferenceMode::ForceKeyFrame}, true, dst);
    const auto restored = decoder->presentLatest(0, 0);
    require(restored.pixels && restored.width == config.width && restored.height == config.height,
        "v2 decoder did not return to the original dimensions");
    require(first.pixels[0] == heldPixel, "v2 resolution switch invalidated a retained frame");
}

void checkSoftwareCodec(VideoCodec codec)
{
    auto selected = config;
    selected.codec = codec;
    selected.preference = EncoderPreference::software;
    auto encoder = EncoderRegistry{}.create(selected);
    require(encoder && encoder->caps().inputMemory == EncoderInputMemory::CpuNv12
        && !encoder->caps().supportsLiveBitrate && !encoder->caps().maxLtrFrames, "Open software encoder");
    constexpr auto pixels = config.width * config.height;
    std::vector<std::byte> input(pixels * 3 / 2, std::byte{128});
    std::vector<std::byte> buffer(64 * 1024);
    VideoDecoder decoder;
    const auto send = [&](int n, bool refresh) {
        std::fill_n(input.begin(), pixels, std::byte(36 + n * 28));
        const auto result = encoder->encode({*CpuNv12View::fromContiguous(input, config.width, config.height)},
            {.refMode = refresh ? ReferenceMode::ForceKeyFrame : ReferenceMode::NormalP}, buffer);
        require(result && !result->isHardware && result->isKeyFrame == (n == 1 || refresh)
            && result->payloadBytes > 0 && result->appliedBitrateBps == selected.bitrateBps, "software low-delay output");
        EncodedVideoFrame frame{config.width, config.height, {buffer.begin(), buffer.begin() + result->payloadBytes},
            result->isKeyFrame, VideoEncoder::software, n == 1, codec};
        frame.timing.number = n;
        return frame;
    };
    auto first = send(1, false);
    auto prediction = send(2, false);
    require(decoder.decodePacket(first) && decoder.decodePacket(prediction), "Advance video without presenting references");
    const auto image = decoder.presentLatest(prediction);
    require(image && image->pixels && !image->hardwareDecoded, "Present latest software video reference");
    checkNeutralPixel(image->pixels[0], 88);
    auto gap = send(3, false);
    gap.timing.number = 4;
    bool missingReference = false;
    try { decoder.decode(gap); } catch (const KeyFrameRequired&) { missingReference = true; }
    require(missingReference, "Request an independent frame after a missing prediction");
    auto refresh = send(4, true);
    require(!refresh.streamStart && decoder.decode(refresh) && VideoDecoder{}.decode(refresh),
        "Decode software recovery with no prior parameter sets");
    auto next = send(5, false);
    require(decoder.decode(next).has_value(), "Decode a prediction after video recovery");
    next.streamStart = next.keyFrame = true;
    bool rejected = false;
    try { decoder.decode(next); } catch (const KeyFrameRequired&) { rejected = true; }
    require(rejected, "Reject video predictions marked as a stream start");
    SoftwareVideoEncoder avc(config.width, config.height);
    std::vector<std::uint32_t> source(pixels, 0xff808080);
    const auto h264 = avc.encode(source);
    require(h264 && decoder.decode(*h264) && decoder.decode(first), "Isolate independent codec reference chains");
    require(validVideoSettings({.codec = codec, .preference = EncoderPreference::hardware, .chroma444 = true})
        && validVideoSettings({.codec = codec, .preference = EncoderPreference::hardware, .roiEnabled = true})
            == (codec == VideoCodec::hevc)
        && !validVideoSettings({.codec = codec, .preference = EncoderPreference::software, .roiEnabled = true})
        && !validVideoSettings({.codec = codec, .preference = EncoderPreference::hardware, .chroma444 = true, .roiEnabled = true}),
        "Only hardware HEVC 4:2:0 can use AMF ROI among these codecs");
    if (codec == VideoCodec::av1) {
        for (const auto& bytes : std::vector<std::vector<unsigned>>{
                 {0x0a, 0x80}, {0x0a, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
                 {0x32, 2, 0x10, 0}, {0x0a, 2, 0, 0, 0x32, 2, 0x80, 0},
                 {0x0a, 2, 0, 0, 0x32, 2, 0x50, 0}, {0x0a, 2, 0, 0, 0x1a, 2, 0x10, 0}}) {
            auto invalid = first;
            invalid.bytes.clear();
            for (auto value : bytes) invalid.bytes.push_back(std::byte(value));
            bool refused = false;
            try { decoder.decode(invalid); } catch (const KeyFrameRequired&) { refused = true; }
            require(refused, "Reject malformed AV1 OBUs or dependent frames marked as independent");
        }
        auto padded = first;
        padded.bytes.insert(padded.bytes.end(), {std::byte{0x7a}, std::byte{1}, std::byte{0}});
        require(padded.bytesWithoutFiller().size() == first.bytes.size() && decoder.decode(padded),
            "Remove trailing AV1 padding and recover on the next usable key frame");
    }
    std::cout << (codec == VideoCodec::av1 ? "v2 libaom + dav1d" : "v2 x265 + HEVC software decode")
              << ", loss recovery and format switches passed.\n";
}

void checkRoiAndLiveRate()
{
    constexpr EncoderConfig noiseConfig{.width = 96, .height = 64,
        .bitrateBps = 700'000, .vbvBufferBits = 70'000};
    EncoderRegistry registry;
    auto control = registry.create(noiseConfig);
    auto encoder = registry.create(noiseConfig);
    require(control && encoder, "v2 create x264 ROI comparison encoders");

    constexpr int pixelCount = noiseConfig.width * noiseConfig.height;
    std::vector<std::byte> nv12(pixelCount * 3 / 2, std::byte{128});
    const EncodeFrameInput input{*CpuNv12View::fromContiguous(nv12, noiseConfig.width, noiseConfig.height)};
    std::vector<std::byte> dst(32 * 1024), reference(dst.size());
    std::array<RoiBlockClass, 24> blocks;
    blocks.fill(RoiBlockClass::StaticRefine);
    std::mt19937 random(79);
    std::size_t reducedBytes = 0, referenceBytes = 0;

    for (int frame = 0; frame < 35; ++frame) {
        for (auto& value : std::span(nv12).first(pixelCount))
            value = std::byte(16 + random() % 220);
        if (frame == 2) {
            blocks[0] = RoiBlockClass::MotionCompress;
            blocks[1] = RoiBlockClass::StaticNeutral;
        }
        const auto plain = control->encode(input, {}, reference);
        const auto adjusted = encoder->encode(input, {
            .targetBitrateBps = frame >= 3 ? 120'000u : 0u,
            .vbvBufferBits = frame >= 3 ? 12'000u : 0u,
            .roiBlocks = frame <= 2 ? std::span<const RoiBlockClass>(blocks) : std::span<const RoiBlockClass>{},
        }, dst);
        require(plain && adjusted && adjusted->isKeyFrame == (frame == 0), "v2 ROI or rate update restarted the stream");
        if (frame <= 2) {
            const bool same = std::ranges::equal(std::span(dst).first(adjusted->payloadBytes),
                std::span(reference).first(plain->payloadBytes));
            require(same == (frame < 2), "v2 mixed or uniform ROI produced unexpected coding");
        }
        if (frame > 15) {
            reducedBytes += adjusted->payloadBytes;
            referenceBytes += plain->payloadBytes;
        }
    }
    require(reducedBytes * 2 < referenceBytes, "v2 x264 live rate did not reduce payload");
}
}

void checkV2CodecBackends()
{
    checkRegistry();
    checkRoundTrip();
    checkSoftwareCodec(VideoCodec::hevc);
    checkSoftwareCodec(VideoCodec::av1);
    checkRoiAndLiveRate();
    std::cout << "v2 software H.264 backend checks passed.\n";
}
}
