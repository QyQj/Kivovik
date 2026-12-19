module;
extern "C" {
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
}

module kivovik.audio;

import std;

namespace kivovik::audio {
namespace {
AVChannelLayout layout(PcmFormat format)
{
    if (format.sampleRate < 8'000 || format.sampleRate > 384'000 || !format.channels || format.channels > 32)
        throw std::invalid_argument("Unsupported PCM format");
    AVChannelLayout result{};
    if (format.channelMask) {
        if (std::popcount(format.channelMask) != format.channels
            || av_channel_layout_from_mask(&result, format.channelMask) < 0)
            throw std::invalid_argument("Invalid PCM channel mask");
    } else {
        av_channel_layout_default(&result, format.channels);
    }
    return result;
}
}

struct Resampler::Impl {
    SwrContext* context{};
    unsigned inputChannels, outputChannels;
    std::vector<float> output;
    unsigned outputRate{};
    int compensationLeft{};
    int correctionPpm{};

    ~Impl() { swr_free(&context); }
};

Resampler::Resampler(PcmFormat source, PcmFormat destination) : impl_(std::make_unique<Impl>())
{
    auto in = layout(source);
    auto out = layout(destination);
    auto& s = *impl_;
    s.inputChannels = source.channels;
    s.outputChannels = destination.channels;
    s.outputRate = destination.sampleRate;
    const int result = swr_alloc_set_opts2(&s.context, &out, AV_SAMPLE_FMT_FLT, destination.sampleRate,
                                           &in, AV_SAMPLE_FMT_FLT, source.sampleRate, 0, nullptr);
    av_channel_layout_uninit(&in);
    av_channel_layout_uninit(&out);
    if (result < 0 || swr_init(s.context) < 0) throw std::runtime_error("Cannot initialize PCM conversion");
}
Resampler::~Resampler() = default;

std::int64_t Resampler::delay(unsigned rate) const
{
    return swr_get_delay(impl_->context, rate);
}

void Resampler::correctClock(int ppm)
{
    auto& s = *impl_;
    // Refresh before the 10 s compensation runs out. A long interval preserves
    // sub-sample changes even when the endpoint runs at 44.1 kHz.
    if (ppm == s.correctionPpm && (!ppm || s.compensationLeft > int(s.outputRate))) return;
    const int distance = ppm ? int(s.outputRate * 10) : 0;
    const int delta = int(std::lround(double(distance) * ppm / 1'000'000.));
    if (swr_set_compensation(s.context, delta, distance) < 0)
        throw std::runtime_error("Cannot adjust audio clock");
    s.correctionPpm = ppm;
    s.compensationLeft = distance;
}

std::span<const float> Resampler::convert(std::span<const float> input)
{
    auto& s = *impl_;
    if (input.size() % s.inputChannels || !std::in_range<int>(input.size() / s.inputChannels))
        throw std::invalid_argument("Invalid PCM block size");
    const int frames = static_cast<int>(input.size() / s.inputChannels);
    const int capacity = swr_get_out_samples(s.context, frames);
    if (capacity < 0) throw std::runtime_error("Cannot size PCM conversion");
    s.output.resize(std::size_t(capacity) * s.outputChannels);
    const auto* source = reinterpret_cast<const unsigned char*>(input.data());
    auto* destination = reinterpret_cast<unsigned char*>(s.output.data());
    const int converted = swr_convert(s.context, &destination, capacity, frames ? &source : nullptr, frames);
    if (converted < 0) throw std::runtime_error("PCM conversion failed");
    s.compensationLeft = std::max(0, s.compensationLeft - converted);
    return std::span(s.output).first(std::size_t(converted) * s.outputChannels);
}
}
