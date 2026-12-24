export module kivovik.user_exchange;

import std;
import kivovik.host_ipc;
import kivovik.desktop_exchange;

export namespace kivovik::host {
inline constexpr std::uint32_t maxRecord = 4096;

struct DesktopRecord {
    std::uint32_t size{};
    std::array<char, maxRecord> data;
};

struct UserData {
    std::atomic<ProcessId> process{};
    std::uint32_t session{};
    std::atomic_bool closing{};
    std::atomic_uint64_t tick{};
    Ring<DesktopRecord, 128> toUser, toStream;
};

class UserExchange {
public:
    UserExchange(std::wstring_view name, bool create);
    UserData& state() const { return *static_cast<UserData*>(region_.data()); }
    static std::unique_ptr<UserExchange> join(std::wstring_view name);
private:
    SharedRegion region_;
};
}
