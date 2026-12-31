export module kivovik.display_control;

export namespace kivovik::display_control {
template<class Guid>
inline constexpr Guid interfaceId{0xe4b885a8, 0x9bd8, 0x4ffd, {0x90, 0x2b, 0xc1, 0x57, 0xa6, 0xd5, 0xae, 0xf4}};

inline constexpr unsigned maxMonitors = 8;

// FILE_DEVICE_UNKNOWN, METHOD_BUFFERED, FILE_WRITE_ACCESS. No output buffer.
inline constexpr unsigned attachMonitor = 0x0022a004; // Mode, single-screen client on connector 0
inline constexpr unsigned addMonitor = 0x0022a008;    // MonitorRequest
inline constexpr unsigned updateMonitor = 0x0022a00c; // MonitorRequest
inline constexpr unsigned removeMonitor = 0x0022a010; // unsigned id

struct Mode {
    unsigned width;
    unsigned height;
    unsigned refreshMilliHz;
    unsigned bitsPerChannel;
    unsigned hdr;

    constexpr bool operator==(const Mode&) const = default;

    constexpr bool valid() const
    {
        return width >= 48 && width <= 8192 && height >= 48 && height <= 8192 && width * height <= 8192 * 4320
            && refreshMilliHz >= 1'000 && refreshMilliHz <= 1'000'000 && hdr <= 1
            && (bitsPerChannel == 10 || (bitsPerChannel == 8 && hdr == 0));
    }
};
static_assert(sizeof(Mode) == 20);

struct MonitorRequest {
    unsigned id;
    Mode mode;
};
static_assert(sizeof(MonitorRequest) == 24);

// The desktop must select exactly the target timing advertised by IddCx.
template<class Rate>
constexpr Rate frequency(unsigned long long milliHz)
{
    unsigned denominator = 1000;
    constexpr unsigned factors[]{2, 5};
    for (const unsigned factor : factors) {
        while (denominator % factor == 0 && milliHz % factor == 0) {
            milliHz /= factor;
            denominator /= factor;
        }
    }
    // Only horizontal sync at extreme dimensions can exceed the 32-bit numerator.
    if (milliHz > 0xffffffffu) {
        milliHz = (milliHz + 1) / 2;
        denominator /= 2;
    }
    return {unsigned(milliHz), denominator};
}

template<class Signal, class ScanLine>
constexpr Signal signal(Mode mode, bool target, ScanLine ordering)
{
    Signal timing{};
    timing.totalSize = timing.activeSize = {mode.width, mode.height};
    timing.AdditionalSignalInfo.videoStandard = 255;
    timing.AdditionalSignalInfo.vSyncFreqDivider = target ? 1 : 0;
    timing.vSyncFreq = frequency<decltype(timing.vSyncFreq)>(mode.refreshMilliHz);
    const auto lineMilliHz = 1ULL * mode.refreshMilliHz * mode.height;
    timing.hSyncFreq = frequency<decltype(timing.hSyncFreq)>(lineMilliHz);
    timing.scanLineOrdering = ordering;
    timing.pixelRate = (lineMilliHz * mode.width + 500) / 1000;
    return timing;
}
}
