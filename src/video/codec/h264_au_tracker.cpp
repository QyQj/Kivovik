module kivovik.video:h264_au_tracker;

import std;

namespace kivovik {
class H264AuTracker {
    struct Bits {
        std::span<const std::byte> ebsp;
        unsigned remaining = 0, byte = 0, zeros = 0, trailingBits = 0;
        bool valid = true;

        constexpr unsigned read(unsigned count = 1)
        {
            unsigned value = 0;
            while (count-- && valid) {
                if (remaining == trailingBits) {
                    if (ebsp.empty()) { valid = false; break; }
                    byte = std::to_integer<unsigned>(ebsp.front());
                    ebsp = ebsp.subspan(1);
                    if (zeros == 2 && byte < 3) { valid = false; break; }
                    if (zeros == 2 && byte == 3) {
                        if (ebsp.empty() || ebsp.front() > std::byte{3}) { valid = false; break; }
                        byte = std::to_integer<unsigned>(ebsp.front());
                        ebsp = ebsp.subspan(1);
                        zeros = 0;
                    }
                    zeros = byte == 0 ? zeros + 1 : 0;
                    remaining = 8;
                    if (ebsp.empty()) trailingBits = std::countr_zero(byte) + 1;
                }
                value = (value << 1) | ((byte >> --remaining) & 1u);
            }
            return value;
        }

        constexpr unsigned ue()
        {
            unsigned leading = 0;
            while (!read() && valid) {
                if (++leading == 32) { valid = false; break; }
            }
            return valid ? ((1u << leading) - 1u) + read(leading) : 0;
        }

        constexpr int se()
        {
            const auto code = ue();
            return code & 1 ? static_cast<int>(code / 2 + 1) : -static_cast<int>(code / 2);
        }
    };
    struct Sps {
        unsigned frameBits = 0, pocType = 0, pocBits = 0;
        bool deltaPocZero = false, separateColorPlane = false;
        bool hasChroma = true;
    };
    struct Pps {
        unsigned spsId = 32, l0Minus1 = 0, l1Minus1 = 0, weightedBipred = 0;
        int picInitQpMinus26 = 0;
        bool bottomPoc = false, redundantPic = false, cabac = false, weightedPred = false;
        bool deblocking = false;
    };

public:
    struct Picture {
        unsigned frameNum, modulus, pocType;
        bool idr, reference, onlyLtr, marksLtr0;
    };
    struct Qp {
        std::uint8_t average, maximum;
        constexpr bool operator==(const Qp&) const = default;
    };
    enum class Result { accepted, invalid, needsIdr };

    constexpr std::optional<Picture> inspect(std::span<const std::byte> au)
    {
        return inspect(au, nullptr);
    }

    constexpr std::optional<Qp> quantizers(std::span<const std::byte> au)
    {
        std::optional<Qp> qp;
        if (!inspect(au, &qp)) return {};
        return qp;
    }

private:
    constexpr std::optional<Picture> inspect(std::span<const std::byte> au, std::optional<Qp>* qp)
    {
        auto prefix = startCode(au);
        if (std::ranges::any_of(au.first(prefix), [](std::byte b) { return b != std::byte{}; }))
            return {};
        std::optional<Picture> picture;
        std::uint64_t sum = 0, count = 0;
        int maximum = 0;
        while (prefix != au.size()) {
            au = au.subspan(prefix + 3);
            prefix = startCode(au);
            auto nal = au.first(prefix);
            while (!nal.empty() && nal.back() == std::byte{}) nal = nal.first(nal.size() - 1);
            if (nal.empty() || (nal.front() & std::byte{128}) != std::byte{}) return {};
            const auto header = std::to_integer<unsigned>(nal.front());
            Bits bits{nal.subspan(1)};
            switch (header & 31) {
            case 7: if (!parseSps(bits)) return {}; break;
            case 8: if (!parsePps(bits)) return {}; break;
            case 1: case 5: {
                int sliceQp = 0;
                const auto slice = parseSlice(bits, header, qp ? &sliceQp : nullptr);
                if (!slice) {
                    if (qp) break;
                    return {};
                }
                if (qp) {
                    sum += sliceQp;
                    maximum = std::max(maximum, sliceQp);
                    ++count;
                }
                if (!picture) { picture = slice; break; }
                if (picture->frameNum != slice->frameNum || picture->modulus != slice->modulus
                    || picture->pocType != slice->pocType || picture->reference != slice->reference
                    || picture->idr != slice->idr) return {};
                picture->onlyLtr &= slice->onlyLtr;
                picture->marksLtr0 &= slice->marksLtr0;
                break;
            }
            case 2: case 3: case 4: case 19: case 20: case 21: return {};
            }
        }
        if (qp && count)
            *qp = Qp{static_cast<std::uint8_t>((sum + count / 2) / count), static_cast<std::uint8_t>(maximum)};
        return picture;
    }

public:
    Result prepare(std::span<const std::byte> au, bool expectedIdr, unsigned distance)
    {
        const auto parsed = inspect(au);
        if (!parsed || parsed->idr != expectedIdr) return Result::invalid;
        picture = *parsed;
        if (picture.idr) {
            missingCount_ = 0;
        } else {
            if (!hasLastRef_ || picture.modulus != modulus_) return Result::needsIdr;
            const auto mask = modulus_ - 1;
            const auto gap = (picture.frameNum - lastRefFrameNum_) & mask;
            if (gap == 0 && picture.reference) return Result::needsIdr;
            if ((gap > 1 || distance > 1) && (!picture.onlyLtr || !picture.reference || gap <= 1
                || gap > 17 || (distance > 1 && distance != gap))) return Result::needsIdr;
            for (unsigned step = 1; step < gap; ++step) {
                const auto frameNum = static_cast<std::uint16_t>((lastRefFrameNum_ + step) & mask);
                if (!missing(frameNum)) missing_[missingCount_++] = frameNum;
            }
        }
        if (picture.reference) {
            auto active = std::span(missing_).first(missingCount_);
            missingCount_ = std::ranges::remove(active, picture.frameNum).begin() - active.begin();
            hasLastRef_ = true;
            lastRefFrameNum_ = picture.frameNum;
            modulus_ = picture.modulus;
        }
        patched = 0;
        return Result::accepted;
    }

    bool missing(unsigned frameNum) const
    {
        return std::ranges::contains(std::span(missing_).first(missingCount_), frameNum);
    }

    void retainMissing(std::span<const std::uint16_t> retained)
    {
        std::ranges::copy(retained, missing_.begin());
        missingCount_ = retained.size();
    }

    Picture picture{};
    unsigned patched = 0;

private:
    static constexpr std::size_t startCode(std::span<const std::byte> bytes)
    {
        constexpr std::array code{std::byte{}, std::byte{}, std::byte{1}};
        return std::ranges::search(bytes, code).begin() - bytes.begin();
    }

    constexpr bool parseSps(Bits& b)
    {
        const auto profile = b.read(8);
        b.read(16); // Constraint flags and level_idc.
        const auto id = b.ue();
        if (id >= sps_.size()) return false;
        Sps sps;
        constexpr std::array highProfiles{44u, 83u, 86u, 100u, 110u, 118u, 122u, 128u, 134u, 135u, 138u, 139u, 144u, 244u};
        if (std::ranges::contains(highProfiles, profile)) {
            const auto chroma = b.ue();
            if (chroma > 3) return false;
            if (chroma == 3) sps.separateColorPlane = b.read();
            sps.hasChroma = chroma != 0 && !sps.separateColorPlane;
            b.ue(); b.ue(); b.read();
            if (b.read()) {
                for (unsigned i = 0; i < (chroma == 3 ? 12u : 8u); ++i) {
                    if (!b.read()) continue;
                    for (int j = 0, next = 8; j < (i < 6 ? 16 : 64) && next && b.valid; ++j) {
                        const auto delta = b.se();
                        if (delta < -128 || delta > 127) return false;
                        next = (next + delta + 256) % 256;
                    }
                }
            }
        }
        const auto frameBitsMinus4 = b.ue();
        sps.pocType = b.ue();
        if (frameBitsMinus4 > 12 || sps.pocType > 2) return false;
        sps.frameBits = frameBitsMinus4 + 4;
        if (sps.pocType == 0) {
            const auto pocBitsMinus4 = b.ue();
            if (pocBitsMinus4 > 12) return false;
            sps.pocBits = pocBitsMinus4 + 4;
        } else if (sps.pocType == 1) {
            sps.deltaPocZero = b.read();
            b.se(); b.se();
            const auto cycle = b.ue();
            if (cycle > 255) return false;
            for (unsigned i = 0; i < cycle; ++i) b.se();
        }
        b.ue(); b.read(); b.ue(); b.ue(); // DPB size, gaps flag, width, height.
        if (!b.read() || !b.valid) return false; // Progressive streams only.
        sps_[id] = sps;
        return true;
    }

    constexpr bool parsePps(Bits& b)
    {
        const auto id = b.ue();
        Pps pps;
        pps.spsId = b.ue();
        if (id >= pps_.size() || pps.spsId >= sps_.size()) return false;
        pps.cabac = b.read();
        pps.bottomPoc = b.read();
        if (b.ue()) return false; // Slice groups are outside the low-delay codec profile.
        pps.l0Minus1 = b.ue();
        pps.l1Minus1 = b.ue();
        if (pps.l0Minus1 > 31 || pps.l1Minus1 > 31) return false;
        pps.weightedPred = b.read();
        pps.weightedBipred = b.read(2);
        pps.picInitQpMinus26 = b.se();
        b.se(); b.se();
        pps.deblocking = b.read();
        b.read();
        pps.redundantPic = b.read();
        if (!b.valid) return false;
        pps_[id] = pps;
        return true;
    }

    constexpr std::optional<Picture> parseSlice(Bits& b, unsigned header, int* qp) const
    {
        b.ue();
        const auto type = b.ue();
        const auto ppsId = b.ue();
        if (type > 9 || ppsId >= pps_.size()) return {};
        const auto& pps = pps_[ppsId];
        if (pps.spsId >= sps_.size()) return {};
        const auto& sps = sps_[pps.spsId];
        if (!sps.frameBits) return {};
        if (sps.separateColorPlane) b.read(2);
        Picture slice{b.read(sps.frameBits), 1u << sps.frameBits, sps.pocType,
            (header & 31) == 5, (header & 96) != 0, false, false};
        if (slice.idr) {
            if (type % 5 != 2 || !slice.reference || slice.frameNum != 0) return {};
            b.ue();
        }
        if (sps.pocType == 0) {
            b.read(sps.pocBits);
            if (pps.bottomPoc) b.se();
        } else if (sps.pocType == 1 && !sps.deltaPocZero) {
            b.se();
            if (pps.bottomPoc) b.se();
        }
        if (pps.redundantPic && b.ue()) return {};
        const unsigned kind = type % 5;
        const bool bSlice = kind == 1;
        unsigned l0Minus1 = pps.l0Minus1, l1Minus1 = pps.l1Minus1;
        if (qp && bSlice) b.read(); // direct_spatial_mv_pred_flag
        if (kind == 0 || (qp && (kind == 3 || bSlice))) {
            if (b.read()) {
                l0Minus1 = b.ue();
                if (bSlice) l1Minus1 = b.ue();
            }
            if (l0Minus1 > 31 || l1Minus1 > 31) return {};
            const auto l0 = readReferenceList(b, l0Minus1);
            if (!l0) return {};
            slice.onlyLtr = kind == 0 && *l0 == l0Minus1 + 1;
            if (bSlice && !readReferenceList(b, l1Minus1)) return {};
        }

        if (qp && ((pps.weightedPred && (kind == 0 || kind == 3)) || (bSlice && pps.weightedBipred == 1))) {
            if (b.ue() > 7 || (sps.hasChroma && b.ue() > 7)) return {};
            skipWeights(b, l0Minus1, sps.hasChroma);
            if (bSlice) skipWeights(b, l1Minus1, sps.hasChroma);
        }
        if (slice.idr) {
            b.read();
            slice.marksLtr0 = b.read();
        } else if (qp && slice.reference && !skipAdaptiveMarking(b)) {
            return {};
        }
        if (qp) {
            if (pps.cabac && kind != 2 && kind != 4 && b.ue() > 2) return {};
            if (pps.picInitQpMinus26 < -26 || pps.picInitQpMinus26 > 25) return {};
            const auto qpWithDelta = 26 + std::int64_t(pps.picInitQpMinus26) + b.se();
            *qp = static_cast<int>(std::clamp<std::int64_t>(qpWithDelta, 0, 51));
        }
        return b.valid ? std::optional{slice} : std::nullopt;
    }

    static constexpr std::optional<unsigned> readReferenceList(Bits& b, unsigned refsMinus1)
    {
        if (!b.read()) return 0;
        unsigned longRefs = 0;
        for (unsigned entries = 0; b.valid; ++entries) {
            const auto idc = b.ue();
            if (!b.valid || idc > 3) break;
            if (idc == 3) return longRefs;
            if (entries > refsMinus1) break;
            b.ue();
            if (idc == 2) ++longRefs;
        }
        return {};
    }

    static constexpr void skipWeights(Bits& b, unsigned refsMinus1, bool chroma)
    {
        for (unsigned ref = 0; ref <= refsMinus1 && b.valid; ++ref) {
            if (b.read()) { b.se(); b.se(); }
            if (chroma && b.read()) { b.se(); b.se(); b.se(); b.se(); }
        }
    }

    static constexpr bool skipAdaptiveMarking(Bits& b)
    {
        if (!b.read()) return b.valid;
        while (b.valid) {
            const auto operation = b.ue();
            if (!operation) return b.valid;
            if (operation > 6) return false;
            if (operation == 1 || operation == 2 || operation == 3 || operation == 4 || operation == 6) b.ue();
            if (operation == 3) b.ue();
        }
        return false;
    }

    std::array<Sps, 32> sps_{};
    std::array<Pps, 256> pps_{};
    // The previous DXVA reference table and this AU's skipped frame numbers.
    std::array<std::uint16_t, 32> missing_{};
    std::size_t missingCount_ = 0;
    bool hasLastRef_ = false;
    unsigned lastRefFrameNum_ = 0, modulus_ = 16;
};

bool h264IdrMarksLtr0(std::span<const std::byte> au)
{
    const auto picture = H264AuTracker{}.inspect(au);
    return picture && picture->marksLtr0;
}

namespace {
template<std::size_t N>
constexpr bool checkTrackerIdr(unsigned modulus, const unsigned (&nalBytes)[N])
{
    std::array<std::byte, N> au{};
    std::ranges::transform(nalBytes, au.begin(), [](unsigned b) { return static_cast<std::byte>(b); });
    H264AuTracker tracker;
    const auto picture = tracker.inspect(au);
    return picture && picture->idr && picture->reference && picture->marksLtr0 && picture->modulus == modulus
        && !H264AuTracker{}.inspect(std::span(au).first(5))
        && !H264AuTracker{}.inspect(std::span(au).first(N - 2));
}

// Progressive Baseline/POC 0, Main/POC 2, and High/POC 1 with a scaling list.
static_assert(checkTrackerIdr(16, {0,0,1,103,66,0,31,242,0,160,11,114, 0,0,1,104,222,61,128, 0,0,1,101,184,67,96}));
static_assert(checkTrackerIdr(16, {0,0,1,103,77,0,31,217,0,80,5,185, 0,0,1,104,222,61,128, 0,0,1,101,184,108}));
static_assert(checkTrackerIdr(256, {0,0,1,103,100,0,31,173,132,64,21,54,153,0,80,5,185, 0,0,1,104,222,61,128, 0,0,1,101,184,7,176}));
}
}
