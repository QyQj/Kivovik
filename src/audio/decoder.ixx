export module kivovik.audio:decoder;

import :pcm;
import std;

export namespace kivovik::audio {
class Decoder {
public:
    Decoder();
    ~Decoder();
    Frame decode(const Packet& packet);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
