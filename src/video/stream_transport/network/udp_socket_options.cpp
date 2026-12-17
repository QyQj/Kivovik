module;
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>

module kivovik.stream_transport;

import std;

namespace kivovik::stream {
UdpSocketOptions configureUdpSocket(std::uintptr_t socket, bool ipv6)
{
    const auto udp = static_cast<SOCKET>(socket);
    BOOL reset = FALSE;
    DWORD returned = 0;
    const bool connResetDisabled = WSAIoctl(udp, SIO_UDP_CONNRESET, &reset, sizeof(reset),
                                             nullptr, 0, &returned, nullptr, nullptr) == 0;

    const DWORD enabled = 1;
    const bool dontFragment = setsockopt(udp, ipv6 ? IPPROTO_IPV6 : IPPROTO_IP,
                                        ipv6 ? IPV6_DONTFRAG : IP_DONTFRAGMENT,
                                        reinterpret_cast<const char*>(&enabled), sizeof(enabled)) == 0;

    DWORD segmentSize = 0;
    int size = sizeof(segmentSize);
    const bool gsoAvailable = getsockopt(udp, IPPROTO_UDP, UDP_SEND_MSG_SIZE,
                                        reinterpret_cast<char*>(&segmentSize), &size) == 0;
    return {connResetDisabled, dontFragment, gsoAvailable};
}
}
