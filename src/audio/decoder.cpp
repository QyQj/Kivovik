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

Frame Decoder::conceal(std::uint64_t firstSample)
{
    Frame frame{firstSample};
    const int count = opus_decode_float(impl_->codec.get(), nullptr, 0, frame.samples.data(), samplesPerChannel, 0);
    if (count != samplesPerChannel) throw std::runtime_error("Opus concealment failed");
    return frame;
}

Frame Decoder::decode(const Packet& packet)
{
    Frame frame;
    if (!tryDecode(packet, frame)) throw std::runtime_error("Invalid Opus stereo frame");
    return frame;
}

bool Decoder::tryDecode(const Packet& packet, Frame& frame)
{
    const auto* data = reinterpret_cast<const unsigned char*>(packet.bytes.data());
    if (opus_packet_get_nb_channels(data) != standardFormat.channels
        || opus_decoder_get_nb_samples(impl_->codec.get(), data, packetBytes) != samplesPerChannel)
        return false;
    frame.firstSample = packet.firstSample;
    const auto count = opus_decode_float(impl_->codec.get(), data, packetBytes, frame.samples.data(),
                                         samplesPerChannel, 0);
    return count == samplesPerChannel;
}
}
