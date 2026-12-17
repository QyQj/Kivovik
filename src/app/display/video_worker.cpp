module;
#include <d3d11.h>
#include <QObject>

module kivovik.desktop_presentation:worker;

import kivovik.video;
import kivovik.presentation_queue;
import std;

namespace kivovik {

class VideoWorker : public QObject {
public:
    std::optional<DecodedVideoFrame> decode(const EncodedVideoFrame& frame, ID3D11Device* device,
        const std::optional<EncodedVideoFrame>& reference)
    {
        if (!controller) controller.emplace(device);
        return decodeForPresentation(*controller, frame, reference);
    }

    void reset() { controller.reset(); }

private:
    std::optional<VideoDecoder> controller;
};
}
