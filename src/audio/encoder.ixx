export module kivovik.audio:encoder;

import :pcm;
import std;

export namespace kivovik::audio {
class Encoder {
public:
    Encoder();
    ~Encoder();
    Packet encode(const Frame& frame);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
