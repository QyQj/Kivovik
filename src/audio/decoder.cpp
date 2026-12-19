module;
#include <opus.h>

module kivovik.audio;

import std;

namespace kivovik::audio {
struct Decoder::Impl {
    std::unique_ptr<OpusDecoder, decltype(&opus_decoder_destroy)> codec{nullptr, opus_decoder_destroy};

    Profile format;
    explicit Impl(Quality quality) : format(profile(quality))
    {
        int error{};
        codec.reset(opus_decoder_create(standardFormat.sampleRate, standardFormat.channels, &error));
        if (error != OPUS_OK) throw std::runtime_error(opus_strerror(error));
    }

    bool unpack(const unsigned char* data, std::uint64_t first, Frame& frame, Frame* second)
    {
        if ((format.samples == 2 * samplesPerChannel) != (second != nullptr))
            throw std::invalid_argument("Opus output duration mismatch");
        std::array<float, samplesPerChannel * 4> pcm;
        const auto count = opus_decode_float(codec.get(), data, data ? format.bytes : 0,
                                              second ? pcm.data() : frame.samples.data(), format.samples, 0);
        if (count != format.samples) return false;
        frame.firstSample = first;
        if (second) {
            const auto rest = std::ranges::copy_n(pcm.begin(), frame.samples.size(), frame.samples.begin()).in;
            std::ranges::copy(rest, pcm.end(), second->samples.begin());
            second->firstSample = first + samplesPerChannel;
        }
        return true;
    }
};

Decoder::Decoder(Quality quality) : impl_(std::make_unique<Impl>(quality)) {}
Decoder::~Decoder() = default;

Frame Decoder::conceal(std::uint64_t firstSample, Frame* second)
{
    Frame frame;
    if (!impl_->unpack(nullptr, firstSample, frame, second)) throw std::runtime_error("Opus concealment failed");
    return frame;
}

Frame Decoder::decode(const Packet& packet, Frame* second)
{
    Frame frame;
    if (!tryDecode(packet, frame, second)) throw std::runtime_error("Invalid Opus stereo frame");
    return frame;
}

bool Decoder::tryDecode(const Packet& packet, Frame& frame, Frame* second)
{
    const auto* data = reinterpret_cast<const unsigned char*>(packet.bytes.data());
    return packet.size == impl_->format.bytes && opus_packet_get_nb_channels(data) == standardFormat.channels
        && opus_decoder_get_nb_samples(impl_->codec.get(), data, packet.size) == impl_->format.samples
        && impl_->unpack(data, packet.firstSample, frame, second);
}
}
