module;
#include <windows.h>

module kivovik.session:host_panel;

import kivovik.session;
import kivovik.host_ipc;
import kivovik.sign_in;
import kivovik.video;
import std;

namespace kivovik::session_detail {
enum class HostCommand : std::uint32_t { none, approve, reject, disconnect, granted };

struct HostView {
    std::uint64_t request{};
    SessionState state{};
    std::array<wchar_t, 44> channel{};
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
    std::atomic<host::ProcessId> tray{};
    std::atomic_uint32_t session{};
    std::atomic_uint32_t encoderVersion{};
    SessionEncoders prepared{};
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

    ~HostPanel() { withdrawTray(); }

    static std::unique_ptr<HostPanel> waitForListener(bool available)
    {
        using namespace std::chrono_literals;
        const auto until = std::chrono::steady_clock::now() + 6s;
        do {
            try {
                auto next = std::make_unique<HostPanel>(false);
                if (next->online()) {
                    next->refresh(available);
                    if (next->status.listenEnabled) return next;
                }
            } catch (const std::exception&) {
                // SCM announces SERVICE_RUNNING before Qt creates the status section.
                if (std::chrono::steady_clock::now() + 50ms >= until) throw;
            }
            std::this_thread::sleep_for(50ms);
        } while (std::chrono::steady_clock::now() < until);
        throw std::runtime_error("远程连接服务未能开始监听，请检查服务状态和端口。");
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

    host::ProcessId trayProcess(std::uint32_t session) const
    {
        const auto tick = shared.uiTick.load();
        return session && session == shared.session && tick && GetTickCount64() - tick < 4000
            ? shared.tray.load() : 0;
    }

    SessionEncoders preparedEncoders() const
    {
        const auto version = shared.encoderVersion.load();
        if (!canPair() || (version & 1)) return {};
        const auto result = shared.prepared;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        return version == shared.encoderVersion ? result : SessionEncoders{};
    }

    void publish(const SessionStatus& view, std::string_view peer, bool needsGrant, const host::Connection* connection)
    {
        HostView state{.request = request, .state = view.state};
        if (connection && connection->desktop == host::Desktop::user && connection->userProcess) {
            if (const auto revision = connection->trayGeneration.load())
                copy(state.channel, std::format(L"{}.{}", connection->trayTicket.data(), revision));
        }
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
        if (unlocked) {
            shared.tray = GetCurrentProcessId();
            shared.session = sign_in::currentSession();
            ++shared.encoderVersion;
            shared.prepared = DesktopVideo::preparedEncoders();
            ++shared.encoderVersion;
            lastAnnouncement = GetTickCount64();
            shared.uiTick = lastAnnouncement;
        } else {
            withdrawTray();
            status.trayChannel.clear();
        }
        const auto version = shared.updated.load();
        if (version & 1) return false;
        const auto next = shared.view;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (version != shared.updated.load()) return false;
        remote = next;
        remote.channel.back() = 0;
        remote.peer.back() = 0;
        status.trayChannel = unlocked ? remote.channel.data() : L"";
        status.state = remote.state;
        status.listenEnabled = remote.listening;
        status.peerName = remote.name.data();
        status.peerId = remote.state == SessionState::hosting ? remote.peer.data() : "";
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
    void withdrawTray()
    {
        // A listener check may open a second panel without ever announcing a tray.
        auto tick = std::exchange(lastAnnouncement, 0);
        host::ProcessId process = GetCurrentProcessId();
        if (tick && shared.tray == process && shared.uiTick.compare_exchange_strong(tick, 0))
            shared.tray.compare_exchange_strong(process, 0);
    }

    template<class Dest, class Source>
    static void copy(Dest& dest, const Source& src)
    {
        std::copy_n(src.data(), std::min(src.size(), dest.size() - 1), dest.data());
    }

    std::uint64_t lastAnnouncement{};
    host::ProcessId pid;
    host::SharedRegion region;
    PanelData& shared;
};
}
