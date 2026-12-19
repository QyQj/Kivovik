module kivovik.video;
import std;
import :roi_refiner;
import :h264_au_tracker;

namespace {
using namespace kivovik;
using namespace std::chrono_literals;

void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void checkSmallWindow()
{
    RoiRefiner refiner;
    const RoiRefiner::Clock::time_point start{7ms};
    refiner.reset(32, start);
    const std::uint32_t changed = 1;
    refiner.observe(1, start);
    const auto mixed = refiner.select({&changed, 1});
    check(mixed.size() == 32 && mixed.front() == RoiBlockClass::MotionCompress
        && std::ranges::count(mixed, RoiBlockClass::StaticNeutral) == 31, "Only dirty blocks receive the lowest weight");
    check(!refiner.pending() && !refiner.ready(), "Local motion schedules no idle refinement");
    // Nine columns by five rows include partial blocks on both edges and cross a bitmap word.
    refiner.reset(45, start);
    const std::array<std::uint32_t, 2> bits{(1u << 3) | (1u << 4) | (1u << 31), 1u << 12};
    refiner.observe(4, start);
    const auto hevc = refiner.selectHevc(bits, 9);
    check(hevc.size() == 6 && hevc[0] == RoiBlockClass::MotionCompress && hevc[1] == RoiBlockClass::MotionCompress
        && hevc[5] == RoiBlockClass::MotionCompress && std::ranges::count(hevc, RoiBlockClass::StaticNeutral) == 3,
        "Group 16x16 changes into 64x64 HEVC blocks without wrapping partial rows");
    refiner.observe(0, start + 150ms);
    check(refiner.select({}).empty() && !refiner.pending() && !refiner.ready(), "Uniform static picture needs no ROI upload");
}

void checkMotionBypass()
{
    RoiRefiner refiner;
    constexpr std::size_t blocks = 14400;
    const RoiRefiner::Clock::time_point start{};
    refiner.reset(blocks, start);
    for (int i = 0; i < 4; ++i) refiner.observe(blocks, start + i * 8ms);
    refiner.observe(4320, start + 32ms);
    check(!refiner.bypassed(), "Exactly 30 percent breaks the high-motion streak");
    for (int frame = 0; frame < 5; ++frame) {
        refiner.observe(4321, start + (5 + frame) * 8ms);
        check(refiner.bypassed() == (frame == 4), "Enter bypass after five consecutive samples above 30 percent");
    }
    check(refiner.nextProbe() == start + 272ms, "Motion bypass schedules a 200 ms probe");
    refiner.observe(2881, start + 272ms);
    check(refiner.bypassed() && refiner.nextProbe() == start + 472ms
        && refiner.lastDirtyCount() == 2881, "Above 20 percent keeps bypass and updates the motion sample");
    std::vector<std::uint32_t> moving(blocks / 32);
    std::fill_n(moving.begin(), 90, ~0u);
    check(refiner.select(moving).empty(), "No map during motion bypass");
    refiner.observe(2880, start + 472ms);
    check(!refiner.bypassed(), "Probe at 20 percent exits bypass");
    const auto mixed = refiner.select(moving);
    check(std::ranges::count(mixed, RoiBlockClass::MotionCompress) == 2880
        && std::ranges::count(mixed, RoiBlockClass::StaticNeutral) == 11520, "Measured exit restores a two-class map");
    check(!refiner.pending() && !refiner.ready(), "Leaving bypass keeps idle encoding disabled");
}

void checkSliceQuantizers()
{
    constexpr std::array spsPps{0,0,1,103,77,0,31,217,0,80,5,185, 0,0,1,104,239,4,242};
    constexpr std::array slices{0,0,1,65,226,116,232,134,17,39,66,160,0,0,1,65,27,137,211,162,24,68,157,7,32};
    const auto asBytes = [](const auto& ints) {
        std::array<std::byte, std::tuple_size_v<std::remove_cvref_t<decltype(ints)>>> bytes{};
        std::ranges::transform(ints, bytes.begin(), [](int byte) { return static_cast<std::byte>(byte); });
        return bytes;
    };
    H264AuTracker tracker;
    check(!tracker.quantizers(asBytes(spsPps)), "Parameter sets alone do not report QP");
    check(tracker.quantizers(asBytes(slices)) == H264AuTracker::Qp{32, 36},
        "Cached PPS, weighted prediction, MMCO and CABAC yield rounded QP 32 and max QP 36 across two slices");
    check(!H264AuTracker{}.quantizers(asBytes(slices)), "Slices without cached parameter sets cannot report QP");
}
}

extern "C" void checkV2RoiRefiner()
{
    checkSmallWindow();
    checkMotionBypass();
    checkSliceQuantizers();
    std::cout << "v2 ROI: 1 dirty / 31 static, no idle refinement at 150 ms, 200 ms bypass and H.264 slice QP checks passed\n";
}
