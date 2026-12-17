module;
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>

module kivovik.stream_transport:batch_writer;

import :endpoint;
import std;

namespace kivovik::stream {
class GsoBatchWriter {
public:
    static constexpr std::size_t maxPackets = 10;

    explicit GsoBatchWriter(UdpEndpoint& endpoint)
        : udp(endpoint), enabled(udp.options.gsoAvailable)
    {
        GUID id = WSAID_WSASENDMSG;
        DWORD bytes = 0;
        if (enabled && WSAIoctl(udp.socket, SIO_GET_EXTENSION_FUNCTION_POINTER, &id, sizeof(id),
                                &sendMessage, sizeof(sendMessage), &bytes, nullptr, nullptr))
            enabled = false;
    }

    void begin(std::size_t segment)
    {
        segmentBytes = segment;
        count = used = 0;
    }

    std::span<std::byte> nextBuffer() { return std::span(slab).subspan(used, maxProbeMtu); }

    // The caller flushes immediately when the last segment is short.
    bool append(std::size_t bytes)
    {
        lengths[count++] = bytes;
        used += bytes;
        return bytes != segmentBytes || count == maxPackets;
    }

    int flush()
    {
        if (count == 0) return 0;
        if (enabled && count > 1) {
            WSABUF data{static_cast<ULONG>(used), reinterpret_cast<char*>(slab.data())};
            alignas(WSACMSGHDR) char control[WSA_CMSG_SPACE(sizeof(DWORD))]{};
            WSAMSG message{};
            message.name = reinterpret_cast<sockaddr*>(&udp.peer);
            message.namelen = udp.addressSize();
            message.lpBuffers = &data;
            message.dwBufferCount = 1;
            message.Control = {sizeof(control), control};
            auto* cmsg = WSA_CMSG_FIRSTHDR(&message);
            cmsg->cmsg_level = IPPROTO_UDP;
            cmsg->cmsg_type = UDP_SEND_MSG_SIZE;
            cmsg->cmsg_len = WSA_CMSG_LEN(sizeof(DWORD));
            const auto segment = static_cast<DWORD>(segmentBytes);
            std::memcpy(WSA_CMSG_DATA(cmsg), &segment, sizeof(segment));
            DWORD written = 0;
            if (sendMessage(udp.socket, &message, 0, &written, nullptr, nullptr) == 0) {
                ++batches;
                segments += count;
                if (lengths[count - 1] < segmentBytes) ++shortTailBatches;
                return 0;
            }
            const auto error = WSAGetLastError();
            if (error != WSAEINVAL && error != WSAENOPROTOOPT && error != WSAEOPNOTSUPP)
                return error;
            enabled = false;
            ++fallbacks;
        }
        std::size_t offset = 0;
        for (auto size : std::span(lengths).first(count)) {
            const auto error = udp.send(std::span(slab).subspan(offset, size));
            if (error) return error;
            offset += size;
        }
        return 0;
    }

private:
    UdpEndpoint& udp;

public:
    std::atomic<bool> enabled;
    std::atomic<std::uint64_t> batches{}, segments{}, shortTailBatches{}, fallbacks{};

private:
    friend struct TransportTestAccess;
    LPFN_WSASENDMSG sendMessage = nullptr;
    std::array<std::byte, maxProbeMtu * maxPackets> slab{};
    std::array<std::size_t, maxPackets> lengths{};
    std::size_t count = 0, used = 0, segmentBytes = 0;
};
}
