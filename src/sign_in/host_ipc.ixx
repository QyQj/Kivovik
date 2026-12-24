export module kivovik.host_ipc;

import std;
import kivovik.video;

export namespace kivovik::host {
using ProcessId = std::uint32_t;
inline constexpr wchar_t serviceName[] = L"KivovikService";
inline constexpr wchar_t serviceAccount[] = L"NT SERVICE\\KivovikService";
inline constexpr wchar_t settingsKey[] = LR"(SOFTWARE\KivovikService)";
inline constexpr wchar_t brokerName[] = L"KivovikWorker";

bool validTicket(std::wstring_view value);
std::wstring newTicket();
ProcessId serviceProcess();
bool serviceRunning(ProcessId pid);
bool startBroker(std::wstring_view ticket);
std::wstring serviceSid();
std::wstring ownerSid();
std::wstring desktopAccess(bool user);
std::wstring sessionName(std::wstring_view ticket);

// The listener creates one protected section for each authenticated connection.
// Only the listener, stream and SYSTEM broker can modify its process assignments.
class SharedRegion {
public:
    SharedRegion(std::wstring_view name, std::size_t bytes, bool create, bool user = false);
    ~SharedRegion();
    void* data() const;
private:
    struct Storage;
    std::unique_ptr<Storage> storage;
};

enum class Desktop : std::uint32_t { waiting, signIn, user };
enum class DisplayStatus : std::uint32_t { idle, requested, starting, running, restoring, restored, failed };

struct DisplayRequest {
    DisplayResolution size{};
    VirtualDisplayMode mode{};
    std::atomic_bool release{};
    std::atomic<DisplayStatus> status{};
    std::atomic_uint64_t checked{};
    std::array<char, 512> error{};
};

struct Connection {
    ProcessId service{};
    std::atomic<ProcessId> stream{};
    std::atomic_bool closing{};
    std::atomic_uint64_t brokerTick{};
    std::atomic_uint32_t generation{};
    std::atomic<ProcessId> worker{};
    std::atomic<Desktop> desktop{};
    std::atomic_uint32_t session{};
    std::atomic_uint32_t restart{};
    std::atomic_bool audioActive{};
    std::array<char, 64> trace{};
    std::atomic_bool traceReady{};
    DisplayRequest display;
};

static_assert(std::atomic_uint64_t::is_always_lock_free && std::atomic_uint32_t::is_always_lock_free
    && std::atomic<Desktop>::is_always_lock_free && std::atomic<DisplayStatus>::is_always_lock_free);

class ConnectionLink {
public:
    explicit ConnectionLink(std::wstring ticket, bool create = false);
    const std::wstring& ticket() const { return ticket_; }
    Connection& state() const { return *static_cast<Connection*>(region_.data()); }
    std::wstring workerName(std::uint32_t generation) const;
    bool live() const;
private:
    std::wstring ticket_;
    SharedRegion region_;
};
}
