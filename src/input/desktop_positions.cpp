module kivovik.input:desktop_positions;

import kivovik.input;
import std;

namespace kivovik {
// Only the input worker advances this state. A position may overtake a reliable
// press or release. Hold it until exactly that many mouse messages have arrived.
class DesktopPositions {
public:
    struct Sample {
        std::uint32_t sequence;
        std::uint32_t afterMessages;
        InputEvent position;
    };

    std::optional<InputEvent> receive(Sample sample)
    {
        if (sample.position.x < 0 || sample.position.x > 65535
            || sample.position.y < 0 || sample.position.y > 65535
            || !newer(sample.sequence, lastSequence)) return {};
        if (sample.afterMessages != receivedMessages) {
            if (newer(sample.afterMessages, receivedMessages)
                && (!deferred || newer(sample.sequence, deferred->sequence)))
                deferred = sample;
            return {};
        }
        lastSequence = sample.sequence;
        return sample.position;
    }

    std::optional<InputEvent> afterMouseMessage()
    {
        ++receivedMessages;
        if (!deferred || deferred->afterMessages != receivedMessages) return {};
        const auto sample = *deferred;
        deferred.reset();
        return receive(sample);
    }

    std::uint32_t messageCount() const { return receivedMessages; }

private:
    static bool newer(std::uint32_t value, std::uint32_t reference)
    {
        return static_cast<std::int32_t>(value - reference) > 0;
    }

    std::uint32_t lastSequence = 0;
    std::uint32_t receivedMessages = 0;
    std::optional<Sample> deferred;
};
}
