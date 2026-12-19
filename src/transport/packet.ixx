export module kivovik.transport:packet;

import std;

export namespace kivovik::stream {
inline constexpr std::uint8_t protocolVersion = 2;
inline constexpr std::size_t packetHeaderBytes = 20;
inline constexpr std::size_t authTagBytes = 16;
inline constexpr std::size_t packetOverheadBytes = packetHeaderBytes + authTagBytes;
inline constexpr std::size_t maxIpv4UdpBytes = 65'507;
inline constexpr std::uint8_t encryptedFlag = 1;
inline constexpr std::uint8_t keyframeFlag = 2; // Packet may restart frame assembly.

enum class PacketType : std::uint8_t { Data, Fec, Retx, PmtuProbe, Feedback, Nack, LossRecover, PmtuAck };

struct PacketHeader {
    PacketType type = PacketType::Data;
    std::uint8_t flags = 0;
    std::uint8_t fecK = 1;
    std::uint8_t fecM = 0;
    std::uint16_t shardStride = 0;
    std::uint32_t packetSeq = 0;
    std::uint32_t frameId = 0;
    std::uint16_t shardIndex = 0;
    std::uint16_t dataShards = 0;
    std::uint32_t sendTsUs = 0;
};

constexpr std::int32_t wrappedDifference(std::uint32_t newer, std::uint32_t older)
{
    return std::bit_cast<std::int32_t>(newer - older);
}

bool writePacketHeader(PacketHeader header, std::span<std::byte> out);
std::optional<PacketHeader> readPacketHeader(std::span<const std::byte> in);

// Callers check the complete message length before reading or writing fields.
namespace wire {
template<class... Fields>
void writeFields(std::span<std::byte> out, Fields... fields)
{
    const auto write = [&]<class T>(T value) {
        for (std::size_t i = sizeof(T); i > 0; --i) {
            out.front() = static_cast<std::byte>((value >> ((i - 1) * 8)) & 0xff);
            out = out.subspan(1);
        }
    };
    (write(fields), ...);
}

template<class... Fields>
void readFields(std::span<const std::byte> in, Fields&... fields)
{
    const auto read = [&]<class T>(T& value) {
        value = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            value = static_cast<T>((value << 8) | std::to_integer<unsigned>(in.front()));
            in = in.subspan(1);
        }
    };
    (read(fields), ...);
}
}
}
