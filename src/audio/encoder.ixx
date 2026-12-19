export module kivovik.audio:encoder;

import :pcm;
import std;

export namespace kivovik::audio {
class Encoder {
public:
    explicit Encoder(Quality quality = Quality::standard);
    ~Encoder();
    unsigned delaySamples() const;
    Packet encode(const Frame& frame, const Frame* second = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
