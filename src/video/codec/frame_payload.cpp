module kivovik.video:frame_payload;

import kivovik.video;
import std;

namespace kivovik {

inline constexpr std::size_t chromaSubframeHeaderBytes = 2 * sizeof(std::uint32_t);

std::span<const std::byte> av1Payload(std::span<const std::byte> bytes, bool* independent = nullptr, bool highProfile = false)
{
    // A trimming-only caller must preserve incomplete samples for the decoder.
    // A producer checking the frame type must reject malformed output.
    const auto malformed = independent ? std::span<const std::byte>{} : bytes;
    if (independent) *independent = false;
    bool sequence = false, frameHeader = false, shownKey = false, tiles = false;
    std::size_t offset = 0, pictureEnd = 0;
    while (offset < bytes.size()) {
        const auto header = std::to_integer<unsigned>(bytes[offset++]);
        if (header & 0x81) return malformed;
        if (header & 4) {
            if (offset == bytes.size() || (std::to_integer<unsigned>(bytes[offset++]) & 7)) return malformed;
        }
        std::uint64_t size = bytes.size() - offset;
        if (header & 2) {
            size = 0;
            for (unsigned shift = 0; ; shift += 7) {
                if (shift == 56 || offset == bytes.size()) return malformed;
                const auto part = std::to_integer<unsigned>(bytes[offset++]);
                size |= std::uint64_t(part & 127) << shift;
                if (!(part & 128)) break;
            }
        }
        if (size > bytes.size() - offset) return malformed;
        const auto type = (header >> 3) & 15;
        if (independent) {
            if (type == 1) {
                // seq_profile is 0 for Main, 1 for High. Neither path accepts still pictures.
                const auto expected = highProfile ? 0x20u : 0u;
                if (frameHeader || size < 2 || (std::to_integer<unsigned>(bytes[offset]) & 0xf8) != expected)
                    return malformed;
                sequence = true;
            } else if (type == 3 || type == 6) {
                if (frameHeader || !size) return malformed;
                // show_existing_frame=0, frame_type=KEY_FRAME, show_frame=1.
                shownKey = sequence && (std::to_integer<unsigned>(bytes[offset]) & 0xf0) == 0x10;
                frameHeader = true;
                tiles = type == 6 && size > 1;
            } else if (type == 4) {
                if (!frameHeader || !size) return malformed;
                tiles = true;
            }
        }
        offset += static_cast<std::size_t>(size);
        if (type != 15) pictureEnd = offset;
    }
    if (independent) *independent = shownKey && tiles;
    return bytes.first(pictureEnd);
}

bool hasIndependentAv1Picture(std::span<const std::byte> bytes, bool highProfile = false)
{
    bool independent = false;
    av1Payload(bytes, &independent, highProfile);
    return independent;
}

namespace {
std::span<const std::byte> withoutTrailingAnnexBFiller(std::span<const std::byte> bytes, bool hevc)
{
    // Filler ends with 0x80 after its 0xff bytes. Skip it without scanning the compressed picture.
    const std::size_t headerBytes = hevc ? 2 : 1;
    auto end = bytes.size();
    for (;;) {
        auto payload = end;
        while (payload && bytes[payload - 1] == std::byte{}) --payload;
        if (!payload || bytes[--payload] != std::byte{0x80}) break;
        while (payload && bytes[payload - 1] == std::byte{0xff}) --payload;
        if (payload < headerBytes + 3) break;
        const auto start = payload - headerBytes - 3;
        if (bytes[start] != std::byte{} || bytes[start + 1] != std::byte{} || bytes[start + 2] != std::byte{1}) break;
        const auto nal = std::to_integer<unsigned>(bytes[start + 3]);
        if (hevc ? ((nal >> 1) & 63) != 38 : (nal & 31) != 12) break;
        end = start > 0 && bytes[start - 1] == std::byte{} ? start - 1 : start;
    }
    return bytes.first(end);
}
}

std::span<const std::byte> hevcPayload(std::span<const std::byte> bytes)
{
    return withoutTrailingAnnexBFiller(bytes, true);
}

bool hasIndependentHevcPicture(std::span<const std::byte> bytes)
{
    constexpr std::array startCode{std::byte{0}, std::byte{0}, std::byte{1}};
    unsigned parameterSets = 0;
    for (;;) {
        const auto header = std::ranges::search(bytes, startCode).end();
        if (bytes.end() - header < 3) return false;
        const auto first = std::to_integer<unsigned>(header[0]);
        const auto second = std::to_integer<unsigned>(header[1]);
        if ((first & 0x81) || (second & 0xf8) || !(second & 7)) return false;
        const auto type = first >> 1;
        if (type < 32)
            return (type == 19 || type == 20) && parameterSets == 7 && (header[2] & std::byte{0x80}) != std::byte{};
        if (type <= 34) parameterSets |= 1u << (type - 32);
        bytes = {header + 2, bytes.end()};
    }
}

bool hasIndependentH264Picture(std::span<const std::byte> bytes)
{
    constexpr std::array startCode{std::byte{0}, std::byte{0}, std::byte{1}};
    bool hasSps = false, hasPps = false;
    for (;;) {
        const auto next = std::ranges::search(bytes, startCode).end();
        if (next == bytes.end()) return false;
        const auto nalType = std::to_integer<unsigned>(*next) & 31;
        if (nalType >= 1 && nalType <= 5) return nalType == 5 && hasSps && hasPps;
        hasSps |= nalType == 7;
        hasPps |= nalType == 8;
        bytes = {next + 1, bytes.end()};
    }
}

bool independentPicture(VideoCodec codec, std::span<const std::byte> bytes)
{
    if (codec == VideoCodec::av1) return hasIndependentAv1Picture(bytes);
    if (codec == VideoCodec::hevc) return hasIndependentHevcPicture(bytes);
    return hasIndependentH264Picture(bytes);
}

void writeChromaSizes(std::span<std::byte> bytes, std::size_t mainSize, std::size_t auxSize)
{
    std::size_t offset = 0;
    for (const auto size : {mainSize, auxSize}) {
        for (const int shift : {24, 16, 8, 0}) bytes[offset++] = std::byte((size >> shift) & 0xff);
    }
}

std::vector<std::byte> packChromaSubframes(std::span<const std::byte> mainBytes, std::span<const std::byte> auxBytes)
{
    std::vector<std::byte> pair(chromaSubframeHeaderBytes);
    pair.reserve(chromaSubframeHeaderBytes + mainBytes.size() + auxBytes.size());
    writeChromaSizes(pair, mainBytes.size(), auxBytes.size());
    pair.append_range(mainBytes);
    pair.append_range(auxBytes);
    return pair;
}
std::span<const std::byte> EncodedVideoFrame::bytesWithoutFiller() const
{
    if (pairedChroma()) return bytes;
    if (codec == VideoCodec::av1) return av1Payload(bytes);
    return withoutTrailingAnnexBFiller(bytes, codec == VideoCodec::hevc);
}

// The top bit of the first length signals two little-endian, row-major 16x16 tile maps.
// In main-only updates the auxiliary map invalidates stale chroma until the refinement arrives.
std::span<const std::byte> EncodedVideoFrame::chromaTileMaps() const
{
    if (!pairedChroma() || bytes.size() < chromaSubframeHeaderBytes || (bytes[0] & std::byte{0x80}) == std::byte{}
        || !validVideoSize(width, height)) return {};
    const auto blocks = ((width + 15) / 16) * ((height + 15) / 16);
    const auto size = 2 * sizeof(std::uint32_t) * ((blocks + 31) / 32);
    if (size > bytes.size() - chromaSubframeHeaderBytes) return {};
    return std::span<const std::byte>(bytes).subspan(chromaSubframeHeaderBytes, size);
}

std::optional<std::array<std::span<const std::byte>, 2>> EncodedVideoFrame::chromaSubframes() const
{
    auto header = chromaSubframeHeaderBytes;
    if (!pairedChroma() || bytes.size() <= header || bytes.size() > maxDesktopFrameBytes) return {};
    const auto size = [this](int offset) {
        std::uint32_t result = 0;
        for (int i = 0; i < 4; ++i) result = (result << 8) | std::to_integer<unsigned>(bytes[offset + i]);
        return result;
    };
    const auto main = size(0) & 0x7fffffffu, aux = size(4);
    if (size(0) & 0x80000000u) {
        const auto maps = chromaTileMaps();
        if (maps.empty() || keyFrame || streamStart || (!main && !aux)) return {};
        header += maps.size();
        const auto half = maps.size() / 2;
        const auto any = [](auto map) {
            return std::ranges::any_of(map, [](auto b) { return b != std::byte{}; });
        };
        if (bool(main) != any(maps.first(half)) || (aux && !any(maps.last(half)))) return {};
        const int tail = ((width + 15) / 16 * ((height + 15) / 16)) % 32;
        if (tail) {
            for (const auto end : {half, maps.size()}) {
                std::uint32_t last;
                std::memcpy(&last, maps.data() + end - sizeof(last), sizeof(last));
                if (last >> tail) return {};
            }
        }
    } else if (!main || !aux) return {};
    if (main > bytes.size() - header || aux != bytes.size() - header - main) return {};
    const std::span<const std::byte> payload(bytes);
    return std::array{payload.subspan(header, main), payload.subspan(header + main, aux)};
}
}
