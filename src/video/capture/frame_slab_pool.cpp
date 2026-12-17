module;
#include <windows.h>
#include <winrt/base.h>

module kivovik.video:frame_slab_pool;
import std;
import kivovik.video;

namespace kivovik {
class FrameSlabPool {
public:
    explicit FrameSlabPool(std::shared_ptr<winrt::handle> wake) : state_(std::make_shared<State>(std::move(wake))) {}

    bool available() const
    {
        return std::ranges::any_of(state_->slots, [](const auto& slot) {
            return !slot.inUse.load(std::memory_order_acquire);
        });
    }

    std::shared_ptr<std::byte[]> acquire()
    {
        for (auto& slot : state_->slots) {
            if (slot.inUse.exchange(true, std::memory_order_acq_rel)) continue;
            return std::shared_ptr<std::byte[]>(slot.bytes.get(), [state = state_, &slot](auto*) {
                slot.inUse.store(false, std::memory_order_release);
                SetEvent(state->wake->get());
            });
        }
        throw std::logic_error("No free encoded-frame slab");
    }

private:
    struct Slot {
        std::unique_ptr<std::byte[]> bytes =
            std::make_unique_for_overwrite<std::byte[]>(maxDesktopFrameBytes + PipelineEncodedFrame::headerBytes);
        std::atomic<bool> inUse = false;
    };

    struct State {
        explicit State(std::shared_ptr<winrt::handle> wakeEvent) : wake(std::move(wakeEvent)) {}
        std::shared_ptr<winrt::handle> wake;
        std::array<Slot, 6> slots;
    };

    std::shared_ptr<State> state_;
};
}
