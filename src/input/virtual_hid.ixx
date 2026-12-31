export module kivovik.virtual_hid;

import std;
import kivovik.hid_reports;

export namespace kivovik {
inline constexpr wchar_t inputService[] = L"KivovikInput";
unsigned long serveInputRelay(std::wstring_view ticket, void* stop);

class VirtualHid {
public:
    VirtualHid() = default;
    ~VirtualHid();
    VirtualHid(const VirtualHid&) = delete;
    VirtualHid& operator=(const VirtualHid&) = delete;

    void open();
    bool selected() const { return pipe || failed; }
    bool activeDesktop() const;
    bool onUnlockedDesktop() const;
    bool hasLockState() const { return pipe && (leds & 0x80); }
    std::optional<int> readLocks();
    bool key(unsigned char usage, bool down);
    bool button(int index, bool down, std::uint32_t generation);
    bool wheel(int delta, bool horizontal, std::uint32_t generation);
    bool point(int x, int y, std::optional<std::uint32_t> desktopGeneration);
    bool move(int dx, int dy, std::uint32_t& count, std::uint32_t& sent);
    bool close();

private:
    bool send(std::span<const unsigned char> report);
    void disconnect();
    void* pipe{};
    void* ready{};
    // Once a report is in flight its effect can be unknown. Keep the grant on this
    // backend until releaseAll, even if the pipe has already disconnected.
    bool failed{};
    std::array<unsigned char, hid::keyboardSize> keys{hid::keyboard};
    unsigned char leds{};
    std::array<unsigned char, hid::pointerSize> relative{hid::pointer};
    std::array<unsigned char, hid::positionSize> absolute{hid::position};
    std::optional<std::uint32_t> positionGeneration;
    int remainder[2]{};
};
}
