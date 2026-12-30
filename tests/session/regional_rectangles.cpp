module kivovik.session;
import std;
import :regional_rectangles;

extern "C++" void checkRegionalRectangles()
{
    using namespace kivovik;
    using session_detail::RegionalRectangles;
    const auto expect = [](bool ok, const char* message) { if (!ok) throw std::runtime_error(message); };
    RegionalRectangles format;
    const auto make = [](int width, int height, bool main, bool aux) {
        EncodedVideoFrame frame{width, height, {}, false, VideoEncoder::hardware};
        frame.chroma444 = true;
        const auto blocks = ((width + 15) / 16) * ((height + 15) / 16);
        frame.bytes.resize(8 + 8 * ((blocks + 31) / 32));
        frame.bytes[0] = std::byte{0x80};
        if (main) {
            frame.bytes[3] = std::byte{1};
            frame.bytes.push_back(std::byte{0x91});
        }
        if (aux) {
            frame.bytes[7] = std::byte{2};
            frame.bytes.insert(frame.bytes.end(), {std::byte{0x20}, std::byte{0xc0}});
        }
        return frame;
    };
    const auto mark = [](EncodedVideoFrame& f, int view, unsigned i) {
        f.bytes[8 + view * (f.chromaTileMaps().size() / 2) + i / 8] |= std::byte(1 << (i % 8));
    };
    const auto roundTrip = [&](const EncodedVideoFrame& frame, std::size_t expected, unsigned peer = codecBit(VideoCodec::h264)) {
        expect(frame.chromaSubframes().has_value(), "Generate legal internal frame");
        auto packet = frame;
        format.pack(frame, 0, packet.bytes);
        expect(frame.bytes == packet.bytes, "Preserve bitmaps without negotiated extension");
        format.pack(frame, peer, packet.bytes);
        const auto size = frame.chromaTileMaps().size() + packet.bytes.size() - frame.bytes.size();
        expect(size <= frame.chromaTileMaps().size() && (!expected || size == expected), "Choose smallest exact region description");
        auto copy = packet;
        expect(format.expand(copy, peer) && copy.bytes == frame.bytes && copy.chromaSubframes(),
            "Preserve both masks including padding, invalidation and access units");
        return packet;
    };
    auto single = make(1920, 1080, true, false);
    mark(single, 0, 5);
    auto compact = roundTrip(single, 12);
    expect(compact.bytes[0] == std::byte{0xc0} && compact.bytes[9] == std::byte{1}
        && compact.bytes[13] == std::byte{5} && compact.bytes[17] == std::byte{6}, "Big-endian half-open rectangle");
    mark(single, 1, 77);
    roundTrip(single, 20);
    auto color = make(1538, 1026, false, true);
    mark(color, 1, 97 * 65 - 1);
    roundTrip(color, 12);
    auto dual = make(2560, 1440, true, true);
    for (int y = 1; y < 9; ++y)
        for (int x = 33; x < 55; ++x)
            for (int view : {0, 1}) mark(dual, view, y * 160 + x);
    roundTrip(dual, 20);
    dual.codec = VideoCodec::hevc;
    roundTrip(dual, 3600);
    roundTrip(dual, 20, codecBit(VideoCodec::hevc));
    dual.codec = VideoCodec::av1;
    roundTrip(dual, 3600, allVideoCodecs);
    auto holes = make(3840, 2160, true, false);
    for (unsigned i : {0, 2, 240, 242, 480, 481, 482}) mark(holes, 0, i);
    auto packet = roundTrip(holes, 28);
    auto dense = make(2560, 1440, true, false);
    for (unsigned i = 0; i < 450; ++i) mark(dense, 0, i * 2 + (i / 80) % 2);
    roundTrip(dense, 3600);
    std::minstd_rand rng(608);
    for (int i = 0; i < 96; ++i) {
        auto frame = make(1538, 1026, true, true);
        for (int j = 0; j <= i; ++j) {
            mark(frame, 0, rng() % (97 * 65));
            mark(frame, 1, rng() % (97 * 65));
        }
        roundTrip(frame, 0);
    }
    const auto reject = [&](EncodedVideoFrame bad, unsigned allowed = codecBit(VideoCodec::h264)) {
        const auto original = bad.bytes;
        expect(!format.expand(bad, allowed) && bad.bytes == original, "Invalid rectangles must not affect decoder history");
    };
    reject(compact, 0);
    for (std::size_t i = 1; i < compact.bytes.size(); ++i) {
        auto bad = compact;
        bad.bytes.resize(i);
        reject(bad);
    }
    for (const auto [index, value] : {std::pair{0, 0x40}, {3, 0}, {7, 1}, {8, 255}, {9, 0},
                                      {11, 1}, {13, 7}, {17, 5}, {17, 121}, {19, 69}}) {
        auto bad = compact;
        bad.bytes[index] = std::byte(value);
        reject(bad);
    }
    std::copy_n(packet.bytes.begin() + 12, 8, packet.bytes.begin() + 20);
    reject(packet);
    auto large = compact;
    large.bytes.resize(maxDesktopFrameBytes);
    for (int i = 0; i < 3; ++i) large.bytes[3 - i] = std::byte(((maxDesktopFrameBytes - 20) >> (8 * i)) & 255);
    reject(large);
    compact.keyFrame = true;
    reject(compact);
    compact.keyFrame = false;
    compact.streamStart = true;
    reject(compact);
    std::cout << "Regional maps: 1080p 2040->12 B, 1440p 3600->20 B, dense unchanged, invalid lists rejected.\n";
}
