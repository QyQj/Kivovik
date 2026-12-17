module;
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

module kivovik.stream_transport:endpoint;

import kivovik.stream_transport;
import std;

namespace kivovik::stream {
using TransportClock = std::chrono::steady_clock;
using TransportTime = TransportClock::time_point;

std::uint32_t timestampUs(TransportTime now)
{
    return static_cast<std::uint32_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
}

class UdpEndpoint {
public:
    explicit UdpEndpoint(const UdpTransportConfig& config)
        : ipv6(config.localAddress.find(':') != std::string::npos)
    {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data)) throw std::runtime_error("WSAStartup failed");
        try {
            auto local = address(config.localAddress, 0, ipv6);
            socket = ::socket(ipv6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            int bytes = 2 * 1024 * 1024;
            DWORD timeout = 50;
            int size = addressSize();
            if (socket == INVALID_SOCKET
                || bind(socket, reinterpret_cast<const sockaddr*>(&local), size)
                || getsockname(socket, reinterpret_cast<sockaddr*>(&local), &size))
                throw std::runtime_error("Could not bind video UDP socket");
            port = ntohs(ipv6 ? reinterpret_cast<const sockaddr_in6*>(&local)->sin6_port
                              : reinterpret_cast<const sockaddr_in*>(&local)->sin_port);
            options = configureUdpSocket(socket, ipv6);
            if (!options.connResetDisabled || !options.dontFragment)
                throw std::runtime_error("Could not configure video UDP socket");
            setsockopt(socket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bytes), sizeof(bytes));
            setsockopt(socket, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bytes), sizeof(bytes));
            setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        } catch (...) {
            close();
            throw;
        }
    }

    ~UdpEndpoint() { close(); }
    UdpEndpoint(const UdpEndpoint&) = delete;
    UdpEndpoint& operator=(const UdpEndpoint&) = delete;

    bool setPeer(const UdpPeer& value)
    {
        if (!value.port) return false;
        try {
            peer = address(value.address, value.port, ipv6);
            return true;
        } catch (const std::runtime_error&) {
            return false;
        }
    }

    int addressSize() const { return ipv6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in); }

    // Returns a Winsock error or zero.
    int send(std::span<const std::byte> packet) const
    {
        WSABUF buffer{static_cast<ULONG>(packet.size()),
                      const_cast<char*>(reinterpret_cast<const char*>(packet.data()))};
        DWORD written = 0;
        return WSASendTo(socket, &buffer, 1, &written, 0,
                         reinterpret_cast<const sockaddr*>(&peer), addressSize(), nullptr, nullptr)
            ? WSAGetLastError() : 0;
    }

    int read(std::span<std::byte> packet, TransportTime& at) const
    {
        sockaddr_storage from{};
        int size = sizeof(from);
        WSABUF buffer{static_cast<ULONG>(packet.size()), reinterpret_cast<char*>(packet.data())};
        DWORD received = 0, flags = 0;
        const int result = WSARecvFrom(socket, &buffer, 1, &received, &flags,
                                       reinterpret_cast<sockaddr*>(&from), &size, nullptr, nullptr);
        at = TransportClock::now();
        if (result) return -WSAGetLastError();
        if (from.ss_family != peer.ss_family) return 0;
        if (ipv6) {
            const auto& a = reinterpret_cast<const sockaddr_in6&>(from);
            const auto& b = reinterpret_cast<const sockaddr_in6&>(peer);
            if (a.sin6_port != b.sin6_port || a.sin6_scope_id != b.sin6_scope_id
                || std::memcmp(&a.sin6_addr, &b.sin6_addr, 16)) return 0;
        } else {
            const auto& a = reinterpret_cast<const sockaddr_in&>(from);
            const auto& b = reinterpret_cast<const sockaddr_in&>(peer);
            if (a.sin_port != b.sin_port || a.sin_addr.s_addr != b.sin_addr.s_addr) return 0;
        }
        return static_cast<int>(received);
    }

    const bool ipv6;
    SOCKET socket = INVALID_SOCKET;
    sockaddr_storage peer{};
    UdpSocketOptions options{};
    std::uint16_t port = 0;

private:
    static sockaddr_storage address(const std::string& host, std::uint16_t port, bool ipv6)
    {
        addrinfo hints{};
        hints.ai_family = ipv6 ? AF_INET6 : AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
        addrinfo* result = nullptr;
        if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &result))
            throw std::runtime_error("Invalid numeric UDP address");
        sockaddr_storage value{};
        std::memcpy(&value, result->ai_addr, result->ai_addrlen);
        freeaddrinfo(result);
        return value;
    }

    void close()
    {
        if (socket != INVALID_SOCKET) closesocket(socket);
        WSACleanup();
    }
};
}
