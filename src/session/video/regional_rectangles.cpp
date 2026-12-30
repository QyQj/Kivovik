module kivovik.session:regional_rectangles;
import std;
import kivovik.video;
import kivovik.tile_rectangles;

namespace kivovik::session_detail {
// Only the UDP payload uses this representation. Worker IPC and the decoder
// always see row-major, 32-bit-padded tile maps.
class RegionalRectangles {
    static constexpr std::size_t header = 8, counts = 4, stride = 8;
    static constexpr std::byte compactFlag{0x40}, mapFlag{0x80};
    std::array<std::vector<TileRectangle>, 2> lists_;
    std::vector<std::byte> expanded_;

public:
    static constexpr auto codecs = codecBit(VideoCodec::h264) | codecBit(VideoCodec::hevc);

    std::size_t scratchBytes() const
    {
        return (lists_[0].capacity() + lists_[1].capacity()) * sizeof(TileRectangle) + expanded_.capacity();
    }

    // The caller already validated the two views. Keep the original packet
    // when the other side only accepts bitmaps or the lists would grow it.
    void pack(const EncodedVideoFrame& frame, std::uint32_t peer, std::vector<std::byte>& packet)
    {
        const auto maps = frame.chromaTileMaps();
        if ((peer & codecs & codecBit(frame.codec)) && !maps.empty() && collect(frame, maps)) {
            const auto descriptor = counts + stride * (lists_[0].size() + lists_[1].size());
            packet.reserve(frame.bytes.size() - maps.size() + descriptor);
            packet.assign(frame.bytes.begin(), frame.bytes.begin() + header);
            packet[0] |= compactFlag;
            const auto put = [&](unsigned n) {
                packet.push_back(std::byte(n >> 8));
                packet.push_back(std::byte(n & 255));
            };
            put(static_cast<unsigned>(lists_[0].size()));
            put(static_cast<unsigned>(lists_[1].size()));
            for (const auto& list : lists_)
                for (const auto& rect : list) {
                    put(rect.left);
                    put(rect.top);
                    put(rect.right);
                    put(rect.bottom);
                }
            packet.append_range(std::span(frame.bytes).subspan(header + maps.size()));
        } else packet = frame.bytes;
    }

    bool expand(EncodedVideoFrame& frame, std::uint32_t advertised)
    {
        auto& data = frame.bytes;
        if (data.empty() || (data[0] & compactFlag) == std::byte{}) return true;
        if (!(advertised & codecs & codecBit(frame.codec)) || (data[0] & mapFlag) == std::byte{}
            || !frame.pairedChroma() || frame.keyFrame || frame.streamStart || frame.ltrRecovery
            || data.size() <= header + counts || data.size() > maxDesktopFrameBytes
            || !validVideoSize(frame.width, frame.height)) return false;

        const auto get = [&](std::size_t i) {
            return (std::to_integer<unsigned>(data[i]) << 8) | std::to_integer<unsigned>(data[i + 1]);
        };
        const auto main = ((get(0) & 0x3fffu) << 16) | get(2);
        const auto aux = (get(4) << 16) | get(6);
        const std::array sizes{get(header), get(header + 2)};
        const unsigned columns = (frame.width + 15) / 16, rows = (frame.height + 15) / 16;
        const auto half = 4u * ((columns * rows + 31) / 32);
        const auto descriptor = counts + stride * (sizes[0] + sizes[1]);
        const auto offset = header + descriptor;
        if (descriptor >= 2 * half || offset >= data.size() || main > data.size() - offset
            || aux != data.size() - offset - main || main + aux > maxDesktopFrameBytes - header - 2 * half
            || bool(main) != bool(sizes[0]) || (aux && !sizes[1])) return false;

        expanded_.assign(2 * half, std::byte{});
        std::size_t pos = header + counts;
        for (unsigned view = 0; view < 2; ++view) {
            for (unsigned i = 0; i < sizes[view]; ++i, pos += stride) {
                const auto left = get(pos), top = get(pos + 2), right = get(pos + 4), bottom = get(pos + 6);
                if (left >= right || top >= bottom || right > columns || bottom > rows) return false;
                for (unsigned y = top; y < bottom; ++y) {
                    for (unsigned x = left; x < right; ++x) {
                        const auto tile = y * columns + x;
                        auto& word = expanded_[view * half + tile / 8];
                        const auto bit = std::byte(1u << (tile % 8));
                        if ((word & bit) != std::byte{}) return false;
                        word |= bit;
                    }
                }
            }
        }
        data.resize(header + 2 * half + main + aux);
        std::memmove(data.data() + header + 2 * half, data.data() + offset, main + aux);
        std::memcpy(data.data() + header, expanded_.data(), 2 * half);
        data[0] &= ~compactFlag;
        return true;
    }

private:
    bool collect(const EncodedVideoFrame& frame, std::span<const std::byte> maps)
    {
        auto limit = (maps.size() - counts - 1) / stride;
        const unsigned columns = (frame.width + 15) / 16, rows = (frame.height + 15) / 16;
        for (auto& list : lists_) {
            if (!collectTileRectangles(columns, rows, [&](unsigned i) {
                    return (std::to_integer<unsigned>(maps[i / 8]) & (1u << (i % 8))) != 0;
                }, limit, list)) return false;
            limit -= list.size();
            maps = maps.subspan(maps.size() / 2);
        }
        return true;
    }
};
}
