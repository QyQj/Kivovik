module kivovik.session:file_progress;

import std;
import kivovik.files;

namespace kivovik::files {
using namespace std::chrono_literals;

class Progress {
    using Clock = std::chrono::steady_clock;
    mutable std::mutex mutex;
    std::condition_variable stopped;
    FileProgress status;
    bool peerFailed = false;
    bool ioFailed = false;
    Clock::time_point started{}, sample{};
    bool backoffPending = false, recovering = false;
    std::uint64_t lastBytes = 0;
    Clock::time_point next{};

    void reduceRate()
    {
        // The first congestion report can precede the first complete speed sample.
        backoffPending = status.bytesPerSecond == 0;
        if (backoffPending) return;
        const auto measuredKbps = status.bytesPerSecond / 125;
        const auto current = networkKbps.load();
        const auto rate = current ? std::min(current, measuredKbps) : measuredKbps;
        networkKbps = std::max(256u, rate / 2);
        recovering = false;
    }

public:
    std::atomic_bool cancelled = false;
    std::atomic_bool paused = false;
    std::atomic_uint networkKbps = 0;

    explicit Progress(FileOperation op)
    {
        status.operation = op;
        status.state = FileState::connecting;
    }

    FileProgress snapshot() const
    {
        std::lock_guard lock(mutex);
        auto copy = status;
        if (paused && copy.busy()) copy.state = FileState::paused;
        return copy;
    }

    void finish(FileState state, std::wstring error = {})
    {
        std::lock_guard lock(mutex);
        if (!status.busy()) return;
        if (peerFailed) {
            status.state = FileState::failed;
            if (status.error.empty()) status.error = std::move(error);
            return;
        }
        status.state = cancelled ? FileState::cancelled : state;
        status.error = cancelled ? L"" : std::move(error);
    }

    void cancel()
    {
        std::lock_guard lock(mutex);
        if (!status.busy()) return;
        cancelled = true;
        stopped.notify_all();
    }

    void awaitRejection()
    {
        // The authenticated control connection may carry a more specific disk error
        // just after the file socket closes. Only its worker waits here.
        std::unique_lock lock(mutex);
        ioFailed = true;
        stopped.wait_for(lock, 1s, [this] {
            return peerFailed || (cancelled && (status.operation != FileOperation::upload || status.retainedKnown));
        });
    }

    void awaitReceipt(const std::wstring& failure)
    {
        std::unique_lock lock(mutex);
        if (peerFailed || ioFailed) return;
        // When our source failed first, keep its specific error as well as the peer's retained count.
        stopped.wait_for(lock, 1s, [this] { return status.retainedKnown || peerFailed; });
        if (peerFailed) status.error = failure;
    }

    void reject(std::wstring reason, int retained)
    {
        std::lock_guard lock(mutex);
        if (!status.busy()) return;
        if (status.operation == FileOperation::upload && retained >= 0) {
            status.retained = unsigned(retained);
            status.retainedKnown = true;
        }
        if (!cancelled) {
            cancelled = true;
            peerFailed = true;
            status.error = std::move(reason);
        }
        stopped.notify_all();
    }

    void begin(std::uint64_t total, bool receiving = false)
    {
        std::lock_guard lock(mutex);
        if (cancelled) throw std::runtime_error("已取消。");
        status.retainedKnown = receiving;
        status.total = total;
        status.state = FileState::running;
        started = sample = Clock::now();
    }

    void directory(FileListing result)
    {
        std::lock_guard lock(mutex);
        status.listing = std::make_shared<const FileListing>(std::move(result));
    }

    void current(std::wstring name)
    {
        std::lock_guard lock(mutex);
        status.name = std::move(name);
    }

    void advance(unsigned bytes)
    {
        std::lock_guard lock(mutex);
        status.done += bytes;
        const auto now = Clock::now();
        if (now - sample < 350ms) return;
        status.bytesPerSecond = unsigned((status.done - lastBytes) / std::chrono::duration<double>(now - sample).count());
        lastBytes = status.done;
        sample = now;
        if (backoffPending) reduceRate();
    }

    void checkpoint() const
    {
        while (paused && !cancelled) std::this_thread::sleep_for(15ms);
        if (cancelled) throw std::runtime_error("已取消。");
    }

    // Only the controller consumes video reports, for both upload and download.
    void videoFeedback(Clock::time_point congestionAt, bool videoPaused)
    {
        std::lock_guard lock(mutex);
        const auto current = networkKbps.load();
        if (videoPaused || paused || status.state != FileState::running) {
            networkKbps = 0;
            backoffPending = recovering = false;
        } else if (congestionAt >= started) {
            reduceRate();
        } else if (current) {
            // Reopen in two clean reports even on a link much faster than the last sample.
            networkKbps = recovering ? 0u : current * 2;
            recovering = true;
        }
    }

    void pace(unsigned bytes, unsigned limitMbps)
    {
        auto kbps = networkKbps.load();
        if (limitMbps && (!kbps || limitMbps * 1000 < kbps)) kbps = limitMbps * 1000;
        if (!kbps) return;
        const auto now = Clock::now();
        if (next < now - 25ms) next = now;
        next += std::chrono::microseconds(8000ull * bytes / kbps);
        while (Clock::now() < next) {
            checkpoint();
            std::this_thread::sleep_until(std::min(next, Clock::now() + 15ms));
        }
    }

    template<class Action> auto commit(Action action)
    {
        checkpoint();
        // The final cancellation check admits exactly one attempt. Its result still counts
        // if cancellation arrives during the kernel call. Every collision needs fresh admission.
        const auto error = action();
        if (!error) {
            std::lock_guard lock(mutex);
            ++status.retained;
        }
        return error;
    }
};
}
