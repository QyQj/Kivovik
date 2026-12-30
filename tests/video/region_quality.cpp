module kivovik.video;
import std;
import :region_quality;
import :chroma_updates;
import :paired_weights;
import :refinement_policy;

extern "C++" void checkRegionQuality()
{
    using namespace kivovik;
    using namespace std::chrono_literals;
    const auto check = [](bool ok, const char* what) { if (!ok) throw std::runtime_error(what); };
    using Mask = std::array<std::uint32_t, 2>;
    const std::chrono::steady_clock::time_point start{2s};
    constexpr unsigned rate = 8'000'000;
    RegionQuality q;
    q.configure(16, {.roiBlockSize = 16});
    q.changed(16, Mask{7, 8}, start);
    check(!q.select(start + 119ms, {}, {}, nullptr, rate), "Do not refine scrolling text");
    ChromaUpdates color;
    EncodeFrameParams p;
    const Mask update{2, 12};
    color.plan(p, update, start + 120ms);
    check(!p.sendAux && q.select(start + 120ms, p.mainTiles, color.pending(), nullptr, rate),
        "Refine a stable tile while another is still moving");
    q.combine(p, color.pending());
    check(p.sendAux && p.mainTiles[0] == 3 && p.auxTiles[0] == 13
        && p.roiBlocks[0] == RoiBlockClass::StaticRefine
        && std::ranges::count(p.roiBlocks, RoiBlockClass::StaticRefine) == 1
        && std::ranges::count(p.auxRoiBlocks, RoiBlockClass::StaticRefine) == 2,
        "Include all pending color and skip invalidated tiles");
    EncodeFrameResult result;
    q.delivered(start + 121ms, result, 5'000);
    q.changed(16, update, start + 121ms);
    check(result.refinedBlocks == 1 && !q.select(start + 240ms, {}, {}, nullptr, rate),
        "A changed tile has to settle again");
    VideoCaptureRate busy;
    busy.budget.state = congestion::State::Drain;
    check(!q.select(start + 241ms, {}, {}, &busy, rate), "No refinement during drain");
    check(q.select(start + 266ms, {}, {}, nullptr, rate), "Resume under a fresh budget");
    q.defer(start + 266ms);
    check(q.select(start + 291ms, {}, {}, nullptr, rate), "Preserve selection when preempted by a source frame");
    p = {};
    q.combine(p, {});
    check(p.mainTiles[0] == 14 && p.auxTiles[0] == 14, "Do not resend a completed tile");
    q.delivered(start + 292ms, result, 38'000);
    check(!q.pending(), "No periodic refinement after success");
    q.changed(16, Mask{1, 0}, start + 300ms);
    check(!q.select(start + 420ms, {}, {}, nullptr, rate) && !q.select(start + 620ms, {}, {}, nullptr, rate)
        && q.select(start + 792ms, {}, {}, nullptr, rate),
        "Share the byte and output allowance across all blocks");
    q.reset();
    check(!q.pending(), "Drop old candidates on loss of reference or source");
    q.changed(16, {}, start + 700ms);
    check(!q.select(start + 1200ms, {}, {}, &busy, rate) && !q.pending(), "Discard expired work even while blocked");

    RegionQuality heavy;
    heavy.observe({.payloadBytes = 200'000, .auxiliaryBytes = 60'000});
    heavy.changed(16, Mask{1, 0}, start);
    check(!heavy.select(start + 120ms, {}, {}, nullptr, rate), "Avoid an oversized first attempt");
    heavy.observe({.payloadBytes = 12'000, .auxiliaryBytes = 4'000});
    check(heavy.select(start + 220ms, {}, {}, nullptr, rate), "Reconsider when ordinary packets get smaller");

    RegionQuality sparse;
    sparse.configure(16, {.roiBlockSize = 16, .maxRoiRectangles = 4});
    sparse.changed(16, Mask{0x1111, 0}, start);
    check(sparse.select(start + 120ms, {}, {}, nullptr, rate), "Choose independent ranges within the driver limit");
    p = {};
    sparse.combine(p, {});
    const auto firstSet = p.mainTiles[0];
    check(std::popcount(firstSet) == 2 && !(firstSet & ~0x1111u), "Avoid unrelated desktop pixels");
    sparse.delivered(start + 121ms, result, 200);
    check(sparse.select(start + 152ms, {}, {}, nullptr, rate), "Retain the other stable regions");
    p = {};
    sparse.combine(p, {});
    check(p.mainTiles[0] == (0x1111u ^ firstSet), "Each sparse block is selected once");

    // Two staggered runs form three different row spans in each half
    // of the color picture, above a four-rectangle driver limit.
    RegionQuality stairs;
    stairs.configure(8, {.roiBlockSize = 16, .maxRoiRectangles = 4});
    constexpr unsigned offsets = 0x00040501;
    stairs.changed(24, Mask{offsets, 0}, start);
    check(stairs.select(start + 120ms, {}, {}, nullptr, rate), "Select staggered regions");
    p = {};
    stairs.combine(p, {});
    const auto firstRun = p.mainTiles[0];
    check(std::popcount(firstRun) == 2, "Split a projection that would lose the auxiliary weights");
    stairs.delivered(start + 121ms, result, 200);
    check(stairs.select(start + 152ms, {}, {}, nullptr, rate), "Keep the deferred staggered run");
    p = {};
    stairs.combine(p, {});
    check((p.mainTiles[0] ^ firstRun) == offsets, "Cover both staggered runs without overlap");

    RegionQuality shared;
    shared.configure(16, {.roiBlockSize = 16, .maxRoiRectangles = 4});
    shared.changed(16, Mask{0x15, 0}, start);
    check(shared.select(start + 120ms, {}, {}, nullptr, rate), "Select neighboring U/V spans");
    p = {};
    shared.combine(p, {});
    check(p.mainTiles[0] == 0x15 && p.auxTiles[0] == 0x15,
        "Keep all three runs when the projected weights fit the hardware");

    RegionQuality paused;
    paused.changed(16, Mask{8, 0}, start);
    VideoCaptureRate congested;
    congested.budget.signal = congestion::CongestionSignal::LossCongestion;
    check(!paused.select(start + 120ms, {}, {}, &congested, rate), "Respect loss feedback before refining");
    congested.budget.signal = congestion::CongestionSignal::None;
    congested.recovery.emplace();
    check(!paused.select(start + 150ms, {}, {}, &congested, rate), "Yield to reference recovery");
    check(paused.select(start + 180ms, {}, {}, nullptr, rate), "Resume when the source is still current");
    paused.delivered(start + 181ms, result, 42'000);
    paused.changed(16, Mask{64, 0}, start + 192ms);
    check(!paused.select(start + 325ms, {}, {}, nullptr, rate), "Stop after overspending a single pass");

    for (const bool mixed : {false, true}) {
        RegionQuality interrupted;
        if (mixed) interrupted.changed(16, {}, start);
        else interrupted.changed(16, Mask{1, 0}, start);
        check(interrupted.select(start + 120ms, {}, {}, nullptr, rate), "First idle pass starts after settling");
        EncodeFrameResult idle;
        interrupted.delivered(start + 145ms, idle, 1'000, start + 120ms);
        interrupted.changed(16, Mask{1, 0}, start + 160ms, start + 130ms);
        check(!interrupted.select(start + 280ms, {}, {}, nullptr, rate),
            "An incoming source waited behind the last idle pass");
        if (mixed) {
            check(interrupted.select(start + 280ms, Mask{2, 0}, {}, nullptr, rate),
                "A mixed frame can still refresh a different stable tile at 120 ms");
        } else {
            check(!interrupted.select(start + 304ms, {}, {}, nullptr, rate)
                && interrupted.select(start + 305ms, {}, {}, nullptr, rate),
                "Wait one extra encode duration, then refine a genuinely still picture");
        }
    }

    RegionQuality slow;
    slow.changed(16, Mask{1, 0}, start);
    check(slow.select(start + 120ms, {}, {}, nullptr, rate), "Start a slow idle pass");
    slow.delivered(start + 275ms, result, 1'000, start + 120ms);
    slow.changed(16, Mask{1, 0}, start + 290ms, start + 140ms);
    check(slow.idleDeadline() == start + 530ms, "Cap the extra wait at one settle interval");
    slow.reset();
    slow.changed(16, Mask{1, 0}, start + 300ms);
    check(slow.idleDeadline() == start + 420ms, "Reset contention after a source change");

    RegionQuality clear;
    clear.changed(16, Mask{1, 0}, start);
    check(clear.select(start + 120ms, {}, {}, nullptr, rate), "Select the initial idle work");
    clear.delivered(start + 145ms, result, 1'000, start + 120ms);
    clear.changed(16, Mask{1, 0}, start + 160ms, start + 150ms);
    check(clear.idleDeadline() == start + 280ms, "A later input did not wait for refinement");

    constexpr auto automatic = RefinementMode::automatic;
    EncoderConfig config{.adapterVendorId = 0x8086, .pairedChroma = true, .regionalChroma = true};
    EncodeFrameResult picture{.isHardware = true, .qpReported = true};
    check(requestRegionalWeights(config, automatic)
        && chooseRefinement(config, automatic, {.roiBlockSize = 16}, picture) == RefinementMode::weighted,
        "Enable AVC weights when the paired encoder accepts them");
    config.codec = VideoCodec::hevc;
    check(chooseRefinement(config, automatic, {.roiBlockSize = 16}, picture) == RefinementMode::off
        && chooseRefinement(config, automatic, {.roiBlockSize = 32}, picture) == RefinementMode::weighted,
        "Select the measured HEVC block size");
    config.regionalChroma = false;
    check(chooseRefinement(config, automatic, {.roiBlockSize = 32}, picture) == RefinementMode::off,
        "Never schedule regional work for legacy pairs");
    config.pairedChroma = false;
    picture.qpReported = false;
    check(chooseRefinement(config, automatic, {}, picture) == RefinementMode::predictive,
        "Do not schedule two passes without frame feedback");
    config.codec = VideoCodec::av1;
    check(chooseRefinement(config, automatic, {}, picture) == RefinementMode::off,
        "Keep unverified formats on their existing path");

    PairedWeights weights;
    std::array<std::uint32_t, 6> selected{2, 0, 0, 0, 0, 1 << 9};
    weights.build(selected, 1360, 32);
    constexpr auto high = RoiBlockClass::StaticRefine;
    auto aux = weights.auxiliary();
    check(weights.main()[1] == high && weights.main()[169] == high && std::ranges::count(weights.main(), high) == 2
        && aux[0] == high && aux[43] == high && aux[127] == high && aux[169] == high
        && std::ranges::count(aux, high) == 4, "Map U/V weights to packed macroblocks including the partial edge");
    weights.build(Mask{3, 0}, 256, 48);
    check(std::ranges::count(weights.main(), high) == 2 && std::ranges::count(weights.auxiliary(), high) == 2,
        "Merge shared weights and clear the old map");
    weights.build(selected, 1360, 32, 32);
    aux = weights.auxiliary();
    check(weights.main().size() == 43 && weights.main()[0] == high && weights.main()[42] == high
        && aux[0] == high && aux[21] == high && aux[42] == high && std::ranges::count(aux, high) == 3,
        "Project both halves of an odd desktop grid onto HEVC coding blocks");
}
