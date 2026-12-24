module;
#include <windows.h>

module kivovik.session:host_panel;

import kivovik.session;
import kivovik.host_ipc;
import kivovik.sign_in;
import std;

namespace kivovik::session_detail {
enum class HostCommand : std::uint32_t { none, approve, reject, disconnect, granted };

struct HostView {
    std::uint64_t request{};
    SessionState state{};
    std::array<char, 65> peer{};
    std::array<wchar_t, 64> name{};
    std::array<char, 9> code{};
    std::array<wchar_t, 256> message{};
    bool needsGrant{}, listening{}, signIn{}, audio{};
};

struct PanelData {
    std::atomic_uint64_t hostTick{}, uiTick{};
    std::atomic_uint32_t updated{};
    HostView view{};
    std::atomic_uint64_t command{};
};

// A single writer publishes a bounded copy of the host state. No certificates,
// session keys, input or frame data are exposed through the UI channel.
class HostPanel {
public:
    explicit HostPanel(bool server)
        : pid(server ? GetCurrentProcessId() : host::serviceProcess()),
          region(std::format(L"Panel.{}", pid), sizeof(PanelData), server),
          shared(*static_cast<PanelData*>(region.data()))
    {
        if (server) std::construct_at(&shared);
        else if (!pid || !sign_in::bootOwner()) throw std::runtime_error("无法关联远程连接服务。");
    }

    bool online() const
    {
        const auto tick = shared.hostTick.load();
        return tick && GetTickCount64() - tick < 2000 && host::serviceRunning(pid);
    }

    bool canPair() const
    {
        const auto tick = shared.uiTick.load();
        return tick && GetTickCount64() - tick < 650;
    }

    void publish(const SessionStatus& view, std::string_view peer, bool needsGrant)
    {
        HostView state{.request = request, .state = view.state};
        copy(state.peer, peer);
        copy(state.name, view.peerName);
        copy(state.code, view.pairingCode);
        copy(state.message, view.message);
        state.listening = view.listenEnabled;
        state.signIn = view.signInDesktop;
        state.audio = view.audioActive;
        state.needsGrant = needsGrant;
        ++shared.updated;
        shared.view = state;
        ++shared.updated;
        shared.hostTick = GetTickCount64();
    }

    bool refresh(bool available)
    {
        const bool unlocked = available && sign_in::stateOf(sign_in::currentSession()) == sign_in::SessionState::unlocked;
        shared.uiTick = unlocked ? GetTickCount64() : 0;
        const auto version = shared.updated.load();
        if (version & 1) return false;
        const auto next = shared.view;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (version != shared.updated.load()) return false;
        remote = next;
        status.state = remote.state;
        status.listenEnabled = remote.listening;
        status.peerName = remote.name.data();
        status.pairingCode = remote.code.data();
        status.message = remote.message.data();
        status.signInDesktop = remote.signIn;
        status.audioActive = remote.audio;
        return unlocked;
    }

    void send(HostCommand command)
    {
        if (remote.request) shared.command.store((remote.request << 8) | std::to_underlying(command));
    }

    HostCommand takeCommand()
    {
        const auto command = shared.command.exchange(0);
        return (command >> 8) == request ? HostCommand(command & 255) : HostCommand::none;
    }

    std::uint64_t request{};
    HostView remote;
    SessionStatus status;
    std::uint64_t approved{}, saved{};
    bool needsGrant{};

private:
    template<class Dest, class Source>
    static void copy(Dest& dest, const Source& src)
    {
        std::copy_n(src.data(), std::min(src.size(), dest.size() - 1), dest.data());
    }

    host::ProcessId pid;
    host::SharedRegion region;
    PanelData& shared;
};
}
