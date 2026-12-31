export module kivovik.worker_display;

import std;
import kivovik.host_ipc;
import kivovik.video;

export namespace kivovik::sign_in {
enum class LayoutStep : std::uint32_t {
    idle, save, saved, apply, active, suspend, suspended, reconfigure, resume, restore, reverted, verify, verified, failed
};

// One SYSTEM-only mapping per connection. A replacement desktop opens the same
// mapping. Only the save command may write the original topology.
struct WorkerDisplay {
    std::uint32_t broker{};
    // Written only by the outgoing SYSTEM desktop worker. The broker consumes
    // the assignment after that process has stopped.
    std::array<wchar_t, 128> nextDesktop{};
    std::atomic_uint32_t nextSession{};
    std::atomic_uint32_t session{};
    std::atomic<LayoutStep> step{};
    std::atomic_uint64_t checked{};
    std::atomic_bool shutdown{};
    std::atomic_bool saved{};
    VirtualLayout layout{};
    display::Instances instances{};
    std::array<std::byte, 65536> original{};
    std::array<char, 512> error{};

    static std::wstring name(std::wstring_view ticket)
    {
        if (!host::validTicket(ticket)) throw std::invalid_argument("无效的显示会话。");
        return std::format(L"Layout.2.{}", ticket);
    }

    bool canCapture(bool validatedHere) const
    {
        const auto current = step.load();
        return !shutdown && (current == LayoutStep::idle || (current == LayoutStep::active && validatedHere));
    }

    bool recovering() const
    {
        const auto current = step.load();
        return current == LayoutStep::restore || current == LayoutStep::verify;
    }

    void complete(LayoutStep command, LayoutStep result)
    {
        // A delayed apply must never replace a pending restore.
        step.compare_exchange_strong(command, result);
    }
};
}
