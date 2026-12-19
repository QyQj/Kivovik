module;
#include <opus.h>

module kivovik.audio;

import std;

namespace kivovik::audio {
struct Decoder::Impl {
    std::unique_ptr<OpusDecoder, decltype(&opus_decoder_destroy)> codec{nullptr, opus_decoder_destroy};

    Impl()
    {
        int error{};
        codec.reset(opus_decoder_create(standardFormat.sampleRate, standardFormat.channels, &error));
        if (error != OPUS_OK) throw std::runtime_error(opus_strerror(error));
    }
};

Decoder::Decoder() : impl_(std::make_unique<Impl>()) {}
Decoder::~Decoder() = default;

Frame Decoder::decode(const Packet& packet)
{
    const auto* data = reinterpret_cast<const unsigned char*>(packet.bytes.data());
    if (opus_packet_get_nb_channels(data) != standardFormat.channels
        || opus_decoder_get_nb_samples(impl_->codec.get(), data, packetBytes) != samplesPerChannel)
        throw std::runtime_error("Unexpected Opus channel count or duration");
    Frame frame{packet.firstSample};
    const auto count = opus_decode_float(impl_->codec.get(), data, packetBytes, frame.samples.data(),
                                         samplesPerChannel, 0);
    if (count < 0) throw std::runtime_error(opus_strerror(count));
    if (count != samplesPerChannel) throw std::runtime_error("Incomplete Opus frame");
    return frame;
}
}
