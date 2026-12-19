export module kivovik.audio:decoder;

import :pcm;
import std;

export namespace kivovik::audio {
class Decoder {
public:
    explicit Decoder(Quality quality = Quality::standard);
    ~Decoder();
    Frame decode(const Packet& packet, Frame* second = nullptr);
    bool tryDecode(const Packet& packet, Frame& frame, Frame* second = nullptr);
    Frame conceal(std::uint64_t firstSample, Frame* second = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
