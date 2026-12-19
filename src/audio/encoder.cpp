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

    Impl()
    {
        int error{};
        codec.reset(opus_encoder_create(standardFormat.sampleRate, standardFormat.channels,
                                        OPUS_APPLICATION_RESTRICTED_LOWDELAY, &error));
        checkOpus(error);
        checkOpus(opus_encoder_ctl(codec.get(), OPUS_SET_BITRATE(bitrate)));
        checkOpus(opus_encoder_ctl(codec.get(), OPUS_SET_FORCE_CHANNELS(standardFormat.channels)));
        checkOpus(opus_encoder_ctl(codec.get(), OPUS_SET_VBR(0)));
        checkOpus(opus_encoder_ctl(codec.get(), OPUS_SET_DTX(0)));
        checkOpus(opus_encoder_ctl(codec.get(), OPUS_SET_INBAND_FEC(0)));
    }
};

Encoder::Encoder() : impl_(std::make_unique<Impl>()) {}
Encoder::~Encoder() = default;

Packet Encoder::encode(const Frame& frame)
{
    Packet packet{frame.firstSample};
    const auto size = opus_encode_float(impl_->codec.get(), frame.samples.data(), samplesPerChannel,
                                        reinterpret_cast<unsigned char*>(packet.bytes.data()), packetBytes);
    checkOpus(size);
    if (size != packetBytes) throw std::runtime_error("Unexpected Opus CBR packet size");
    return packet;
}
}
