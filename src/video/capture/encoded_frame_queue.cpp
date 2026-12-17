module;
#include <windows.h>
#include <winrt/base.h>

module kivovik.video:encoded_frame_queue;
import std;
import kivovik.video;

namespace kivovik {
class EncodedFrameQueue {
public:
    static constexpr unsigned capacity = 2;

    unsigned size() const
    {
        // Reading the consumer index first cannot underestimate a full queue
        // when called by the producer. Observers may see a transient size.
        const auto head = head_.load(std::memory_order_acquire);
        return static_cast<unsigned>(std::min<std::uint64_t>(capacity,
            tail_.load(std::memory_order_acquire) - head));
    }

    void push(PipelineEncodedFrame frame)
    {
        const auto tail = tail_.load(std::memory_order_relaxed);
        frames_[tail % capacity] = std::move(frame);
        tail_.store(tail + 1, std::memory_order_release);
        wakeReader();
    }

    std::optional<PipelineEncodedFrame> pop()
    {
        const auto head = head_.load(std::memory_order_relaxed);
        if (head == tail_.load(std::memory_order_acquire)) return {};
        auto frame = std::move(frames_[head % capacity]);
        head_.store(head + 1, std::memory_order_release);
        return frame;
    }

    void wakeReader() { SetEvent(frameReadyEvent_.get()); }
    void wait(DWORD timeout)
    {
        winrt::check_bool(WaitForSingleObject(frameReadyEvent_.get(), timeout) != WAIT_FAILED);
    }

    EncodedFrameQueue() { winrt::check_bool(static_cast<bool>(frameReadyEvent_)); }

private:
    std::array<PipelineEncodedFrame, capacity> frames_{};
    std::atomic<std::uint64_t> head_ = 0;
    std::atomic<std::uint64_t> tail_ = 0;
    winrt::handle frameReadyEvent_{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
};
}
