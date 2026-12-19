module;
#include <opus.h>

module kivovik.audio;

import std;

namespace kivovik::audio {
namespace {
void checkOpus(int result)
{
    if (result < 0) throw std::runtime_error(std::format("Opus encoder: {}", opus_strerror(result)));
}
}

struct Encoder::Impl {
    std::unique_ptr<OpusEncoder, decltype(&opus_encoder_destroy)> codec{nullptr, opus_encoder_destroy};

    Profile format;
    explicit Impl(Quality quality) : format(profile(quality))
    {
        int error{};
        codec.reset(opus_encoder_create(standardFormat.sampleRate, standardFormat.channels,
                                        OPUS_APPLICATION_RESTRICTED_LOWDELAY, &error));
        checkOpus(error);
        checkOpus(opus_encoder_ctl(codec.get(), OPUS_SET_BITRATE(format.bitrate)));
        checkOpus(opus_encoder_ctl(codec.get(), OPUS_SET_FORCE_CHANNELS(standardFormat.channels)));
        checkOpus(opus_encoder_ctl(codec.get(), OPUS_SET_VBR(0)));
        checkOpus(opus_encoder_ctl(codec.get(), OPUS_SET_DTX(0)));
        checkOpus(opus_encoder_ctl(codec.get(), OPUS_SET_INBAND_FEC(0)));
    }
};

Encoder::Encoder(Quality quality) : impl_(std::make_unique<Impl>(quality)) {}
Encoder::~Encoder() = default;

unsigned Encoder::delaySamples() const
{
    opus_int32 delay{};
    checkOpus(opus_encoder_ctl(impl_->codec.get(), OPUS_GET_LOOKAHEAD(&delay)));
    return unsigned(delay);
}

Packet Encoder::encode(const Frame& frame, const Frame* second)
{
    const auto format = impl_->format;
    if ((format.samples == 2 * samplesPerChannel) != (second != nullptr)
        || (second && second->firstSample != frame.firstSample + samplesPerChannel))
        throw std::invalid_argument("Opus input duration or sample position mismatch");
    std::array<float, samplesPerChannel * 4> joined;
    const float* pcm = frame.samples.data();
    if (second) {
        const auto next = std::ranges::copy(frame.samples, joined.begin()).out;
        std::ranges::copy(second->samples, next);
        pcm = joined.data();
    }
    Packet packet{.firstSample = frame.firstSample, .size = format.bytes};
    const int size = opus_encode_float(impl_->codec.get(), pcm, format.samples,
                                       reinterpret_cast<unsigned char*>(packet.bytes.data()), format.bytes);
    checkOpus(size);
    if (size != format.bytes) throw std::runtime_error("Unexpected Opus CBR packet size");
    return packet;
}
}
