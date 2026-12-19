export module kivovik.audio:decoder;

import :pcm;
import std;

export namespace kivovik::audio {
class Decoder {
public:
    Decoder();
    ~Decoder();
    Frame decode(const Packet& packet);
    bool tryDecode(const Packet& packet, Frame& frame);
    Frame conceal(std::uint64_t firstSample);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
