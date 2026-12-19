export module kivovik.transport:protection;

import :packet;
import std;

export namespace kivovik::stream {
struct ChannelKeyMaterial {
    std::array<std::byte, 16> key{};
    std::array<std::byte, 12> salt{};
};

struct SessionKeys {
    ChannelKeyMaterial videoH2C;
    ChannelKeyMaterial videoC2H;
    ChannelKeyMaterial inputC2H;
    ChannelKeyMaterial inputH2C;
    ChannelKeyMaterial audioH2C;
    ChannelKeyMaterial audioC2H;
};

// The TLS control plane supplies fresh random master key material on every open.
SessionKeys deriveSessionKeys(std::span<const std::byte> masterKey);

struct OpenedPacket {
    PacketHeader header;
    std::uint64_t fullSeq;
    std::span<const std::byte> payload;
};

class PacketProtection {
public:
    PacketProtection(const ChannelKeyMaterial& sendKey, const ChannelKeyMaterial& receiveKey,
                     std::uint64_t firstSendSeq = 0);
    ~PacketProtection();

    // Seal returns the UDP size, or 0 on failure. Open returns a view into the caller's output.
    // Either payload span may alias the packet's payload section exactly for in-place operation.
    std::size_t seal(PacketHeader header, std::span<const std::byte> payload, std::span<std::byte> packet);
    std::optional<OpenedPacket> open(std::span<const std::byte> packet, std::span<std::byte> payload);

private:
    struct Impl;
    const std::unique_ptr<Impl> impl_;
    std::uint64_t nextSendSeq_;
};
}
