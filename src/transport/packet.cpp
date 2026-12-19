module kivovik.transport;

import std;

namespace kivovik::stream {
bool writePacketHeader(PacketHeader header, std::span<std::byte> out)
{
    const auto type = std::to_underlying(header.type);
    if (out.size() < packetHeaderBytes || type > std::to_underlying(PacketType::PmtuAck)
        || header.flags > (encryptedFlag | keyframeFlag) || header.fecK < 1
        || header.fecK > 16 || header.fecM > 15)
        return false;
    const auto versionTypeFlags = std::uint8_t((protocolVersion << 6) | (type << 2) | header.flags);
    const auto fecKm = std::uint8_t((header.fecM << 4) | (header.fecK - 1));
    wire::writeFields(out, versionTypeFlags, fecKm, header.shardStride, header.packetSeq, header.frameId,
                header.shardIndex, header.dataShards, header.sendTsUs);
    return true;
}

std::optional<PacketHeader> readPacketHeader(std::span<const std::byte> in)
{
    if (in.size() < packetHeaderBytes) return std::nullopt;
    PacketHeader header;
    std::uint8_t versionTypeFlags, fecKm;
    wire::readFields(in, versionTypeFlags, fecKm, header.shardStride, header.packetSeq, header.frameId,
               header.shardIndex, header.dataShards, header.sendTsUs);
    const auto type = (versionTypeFlags >> 2) & 0xf;
    if ((versionTypeFlags >> 6) != protocolVersion || type > std::to_underlying(PacketType::PmtuAck))
        return std::nullopt;
    header.type = static_cast<PacketType>(type);
    header.flags = versionTypeFlags & 3;
    header.fecK = (fecKm & 0xf) + 1;
    header.fecM = fecKm >> 4;
    return header;
}
}
