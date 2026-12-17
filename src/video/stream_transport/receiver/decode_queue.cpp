module kivovik.stream_transport:decode_queue;

import kivovik.stream_transport;
import std;

namespace kivovik::stream {
class DecodeQueue {
public:
    bool full() const { return written.load(std::memory_order_relaxed) - read.load(std::memory_order_acquire) == slots.size(); }

    void push(TransportFrame frame)
    {
        const auto index = written.load(std::memory_order_relaxed);
        slots[index % slots.size()] = std::move(frame);
        written.store(index + 1, std::memory_order_release);
    }

    std::optional<TransportFrame> pop()
    {
        const auto index = read.load(std::memory_order_relaxed);
        if (index == written.load(std::memory_order_acquire)) return std::nullopt;
        auto result = std::move(slots[index % slots.size()]);
        read.store(index + 1, std::memory_order_release);
        return result;
    }

private:
    std::array<TransportFrame, 2> slots;
    std::atomic<std::uint64_t> written{}, read{};
};
}
