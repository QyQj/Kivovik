module kivovik.video:refinement_policy;
import kivovik.video;

namespace kivovik {
// Explicit modes are used by the offscreen comparisons. Production selects
// from measured combinations after the actual encoder (including fallback) is known.
constexpr bool requestRegionalWeights(const EncoderConfig& config, RefinementMode mode)
{
    if (!config.regionalChroma) return false;
    if (mode != RefinementMode::automatic) return mode == RefinementMode::weighted;
    const bool tested = config.adapterVendorId == 0x10de || config.adapterVendorId == 0x8086;
    return tested && (config.codec == VideoCodec::h264 || config.codec == VideoCodec::hevc);
}

constexpr RefinementMode chooseRefinement(const EncoderConfig& config, RefinementMode mode,
    const EncoderBackendCaps& caps, const EncodeFrameResult& frame)
{
    using enum RefinementMode;
    if (mode == weighted && !caps.roiBlockSize) return off;
    if (mode != automatic) return mode;
    if (config.codec == VideoCodec::av1) return off;
    const bool avc = config.codec == VideoCodec::h264;
    const bool intel = config.adapterVendorId == 0x8086;
    const bool nvidia = config.adapterVendorId == 0x10de;
    if (config.pairedChroma) {
        if (!config.regionalChroma || !frame.isHardware || (!intel && !nvidia)) return off;
        if (caps.roiBlockSize == (avc ? 16 : 32)) return weighted;
        return avc && nvidia ? predictive : off;
    }
    if (config.native444 && (!frame.isHardware || avc || !intel)) return off;
    if (frame.isHardware ? (!intel && !nvidia) : !avc) return off;
    if (frame.qpReported) return twoPass;
    // A single unweighted pass did not improve Intel AVC 4:2:0 enough.
    return frame.isHardware && intel && avc ? off : predictive;
}
}
