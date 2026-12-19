module;
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>

module kivovik.transport;

import std;

namespace kivovik::stream {
struct UdpEndpoint::Impl {
    explicit Impl(const UdpEndpointConfig& config)
        : ipv6(config.localAddress.find(':') != std::string::npos)
    {
        if (config.bufferBytes <= 0 || !std::in_range<DWORD>(config.receiveTimeout.count()))
            throw std::invalid_argument("Invalid UDP buffer size or receive timeout");
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data)) throw std::runtime_error("WSAStartup failed");
        try {
            auto local = address(config.localAddress, 0, ipv6);
            socket = ::socket(ipv6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            const int bytes = config.bufferBytes;
            const auto timeout = static_cast<DWORD>(config.receiveTimeout.count());
            int size = addressSize();
            if (socket == INVALID_SOCKET
                || bind(socket, reinterpret_cast<const sockaddr*>(&local), size)
                || getsockname(socket, reinterpret_cast<sockaddr*>(&local), &size))
                throw std::runtime_error("Could not bind UDP socket");
            port = ntohs(ipv6 ? reinterpret_cast<const sockaddr_in6*>(&local)->sin6_port
                              : reinterpret_cast<const sockaddr_in*>(&local)->sin_port);
            const auto options = configureUdpSocket(socket, ipv6);
            if (!options.connResetDisabled || !options.dontFragment
                || setsockopt(socket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bytes), sizeof(bytes))
                || setsockopt(socket, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bytes), sizeof(bytes)))
                throw std::runtime_error("Could not configure UDP socket");

            if (config.receiveMode == UdpReceiveMode::EventDriven) {
                event = WSACreateEvent();
                timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
                if (event == WSA_INVALID_EVENT || !timer || WSAEventSelect(socket, event, FD_READ))
                    throw std::runtime_error("Could not initialize UDP read events");
            } else if (config.receiveMode == UdpReceiveMode::Nonblocking) {
                u_long enabled = 1;
                if (ioctlsocket(socket, FIONBIO, &enabled))
                    throw std::runtime_error("Could not enable nonblocking UDP reads");
            } else if (setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout))) {
                throw std::runtime_error("Could not set UDP receive timeout");
            }

            if (options.gsoAvailable) {
                GUID id = WSAID_WSASENDMSG;
                DWORD returned = 0;
                if (WSAIoctl(socket, SIO_GET_EXTENSION_FUNCTION_POINTER, &id, sizeof(id),
                             &sendMessage, sizeof(sendMessage), &returned, nullptr, nullptr))
                    sendMessage = nullptr;
            }
        } catch (...) {
            close();
            throw;
        }
    }

    ~Impl() { close(); }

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

    const bool ipv6;
    SOCKET socket = INVALID_SOCKET;
    sockaddr_storage peer{};
    WSAEVENT event = WSA_INVALID_EVENT;
    HANDLE timer = nullptr;
    LPFN_WSASENDMSG sendMessage = nullptr;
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
        if (event != WSA_INVALID_EVENT) WSACloseEvent(event);
        if (timer) CloseHandle(timer);
        WSACleanup();
    }
};

UdpEndpoint::UdpEndpoint(const UdpEndpointConfig& config) : impl_(std::make_unique<Impl>(config)) {}
UdpEndpoint::~UdpEndpoint() = default;

bool UdpEndpoint::ipv6() const { return impl_->ipv6; }
std::uint16_t UdpEndpoint::localPort() const { return impl_->port; }
bool UdpEndpoint::setPeer(const UdpPeer& value) { return impl_->setPeer(value); }
bool UdpEndpoint::supportsSegmentation() const { return impl_->sendMessage != nullptr; }

bool UdpEndpoint::hasPendingDatagram() const
{
    u_long available = 0;
    return ioctlsocket(impl_->socket, FIONREAD, &available) == 0 && available != 0;
}

int UdpEndpoint::send(std::span<const std::byte> packet) const
{
    if (!std::in_range<ULONG>(packet.size())) return WSAEMSGSIZE;
    WSABUF buffer{static_cast<ULONG>(packet.size()),
                  const_cast<char*>(reinterpret_cast<const char*>(packet.data()))};
    DWORD written = 0;
    return WSASendTo(impl_->socket, &buffer, 1, &written, 0,
                     reinterpret_cast<const sockaddr*>(&impl_->peer), impl_->addressSize(), nullptr, nullptr)
        ? WSAGetLastError() : 0;
}

int UdpEndpoint::sendSegments(std::span<const std::byte> data, std::size_t segmentBytes) const
{
    if (!impl_->sendMessage) return WSAEOPNOTSUPP;
    if (!segmentBytes || segmentBytes > maxIpv4UdpBytes || !std::in_range<ULONG>(data.size())) return WSAEINVAL;
    WSABUF buffer{static_cast<ULONG>(data.size()), const_cast<char*>(reinterpret_cast<const char*>(data.data()))};
    alignas(WSACMSGHDR) char control[WSA_CMSG_SPACE(sizeof(DWORD))]{};
    WSAMSG message{};
    message.name = reinterpret_cast<sockaddr*>(&impl_->peer);
    message.namelen = impl_->addressSize();
    message.lpBuffers = &buffer;
    message.dwBufferCount = 1;
    message.Control = {sizeof(control), control};
    auto* cmsg = WSA_CMSG_FIRSTHDR(&message);
    cmsg->cmsg_level = IPPROTO_UDP;
    cmsg->cmsg_type = UDP_SEND_MSG_SIZE;
    cmsg->cmsg_len = WSA_CMSG_LEN(sizeof(DWORD));
    const auto segment = static_cast<DWORD>(segmentBytes);
    std::memcpy(WSA_CMSG_DATA(cmsg), &segment, sizeof(segment));
    DWORD written = 0;
    return impl_->sendMessage(impl_->socket, &message, 0, &written, nullptr, nullptr) == 0
        ? 0 : WSAGetLastError();
}

int UdpEndpoint::read(std::span<std::byte> packet, TransportTime& at) const
{
    if (!std::in_range<ULONG>(packet.size())) return -WSAEMSGSIZE;
    const auto& peer = impl_->peer;
    sockaddr_storage from{};
    int size = sizeof(from);
    WSABUF buffer{static_cast<ULONG>(packet.size()), reinterpret_cast<char*>(packet.data())};
    DWORD received = 0, flags = 0;
    const int result = WSARecvFrom(impl_->socket, &buffer, 1, &received, &flags,
                                   reinterpret_cast<sockaddr*>(&from), &size, nullptr, nullptr);
    at = TransportClock::now();
    if (result) return -WSAGetLastError();
    if (from.ss_family != peer.ss_family) return 0;
    if (impl_->ipv6) {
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

bool UdpEndpoint::waitUntil(TransportTime deadline) const
{
    using namespace std::chrono_literals;
    LARGE_INTEGER due;
    due.QuadPart = -std::max<std::int64_t>(1, (deadline - TransportClock::now()) / 100ns);
    if (!SetWaitableTimer(impl_->timer, &due, 0, nullptr, nullptr, FALSE))
        throw std::runtime_error("Could not arm UDP receive timer");
    const HANDLE handles[]{impl_->event, impl_->timer};
    const auto result = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
    if (result == WAIT_FAILED) throw std::runtime_error("UDP wait failed");
    if (result == WAIT_OBJECT_0 + 1) return false;
    WSANETWORKEVENTS events{};
    if (WSAEnumNetworkEvents(impl_->socket, impl_->event, &events))
        throw std::runtime_error("Could not reset UDP read event");
    return true;
}

void UdpEndpoint::wake() const
{
    WSASetEvent(impl_->event);
}
}
