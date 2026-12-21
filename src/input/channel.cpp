module;
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>
#include <ikcp.h>

module kivovik.input;

import std;
import kivovik.transport;

namespace kivovik {
namespace {
using Payload = std::array<std::uint32_t, 4>;
using RelativeDatagram = std::array<std::byte, 24>;
using Lane = std::unique_ptr<ikcpcb, decltype(&ikcp_release)>;
using Clock = std::chrono::steady_clock;
constexpr int kcpMtu = 1024;
constexpr auto maxDatagramBytes = kcpMtu + stream::packetOverheadBytes;
constexpr int maxQueuedEvents = 16384;
constexpr std::uint32_t relativeMouseChannel = 2;
constexpr auto desktopMoveInterval = std::chrono::milliseconds(4);
constexpr auto relativeTailRepeatDelay = std::chrono::milliseconds(10);

struct RelativePacketFields {
    std::uint32_t seq = 0;
    std::uint32_t modeGeneration = 0;
    std::uint32_t cumX = 0;
    std::uint32_t cumY = 0;
};

RelativeDatagram packRelativePacket(const RelativePacketFields& fields)
{
    RelativeDatagram out{};
    const std::array<std::uint32_t, 6> words{
        relativeMouseChannel,
        htonl(fields.seq),
        htonl(fields.modeGeneration),
        htonl(fields.cumX),
        htonl(fields.cumY),
        0u
    };
    std::memcpy(out.data(), words.data(), out.size());
    return out;
}

RelativePacketFields unpackRelativePacket(std::span<const std::byte> data)
{
    std::array<std::uint32_t, 6> words{};
    std::memcpy(words.data(), data.data(), words.size() * sizeof(std::uint32_t));
    return {ntohl(words[1]), ntohl(words[2]), ntohl(words[3]), ntohl(words[4])};
}

bool keyboard(InputKind kind) { return kind == InputKind::keyDown || kind == InputKind::keyUp; }
bool movement(InputKind kind) { return kind == InputKind::relativeMove || kind == InputKind::absoluteMove; }

bool supersedesPosition(const InputEvent& next, const InputEvent& previous)
{
    return next.kind == InputKind::absoluteMove && previous.kind == next.kind
        && previous.modeGeneration == next.modeGeneration;
}

template<class Duration>
std::uint32_t clockLowBits()
{
    return static_cast<std::uint32_t>(std::chrono::duration_cast<Duration>(Clock::now().time_since_epoch()).count());
}
}

struct InputLink::Impl {
    using Handler = std::function<void(InputEvent)>;
    stream::PacketProtection protection;
    Lane mouse{ikcp_create(0, this), ikcp_release};
    Lane keys{ikcp_create(1, this), ikcp_release};
    bool winsockStarted = false;
    SOCKET socket = INVALID_SOCKET;
    WSAEVENT rxEvent = WSA_INVALID_EVENT;
    HANDLE wakeEvent = nullptr, timer = nullptr;
    sockaddr_in peer{AF_INET};
    std::atomic<std::uint16_t> peerPort{};
    std::atomic<bool> stopping{}, failed{}, activeTimer{};
    std::mutex queueMutex;
    std::deque<InputEvent> outbound, inbound;
    Handler handler;
    std::array<std::uint32_t, 2> nextFirstSn{};
    Clock::time_point nextDesktopMove{};
    std::uint32_t desktopGeneration = 0;
    bool hasTxRel = false;
    std::uint32_t txRelSeq = 0;
    std::uint32_t txRelGen = 0;
    std::uint32_t txRelCumX = 0;
    std::uint32_t txRelCumY = 0;
    std::optional<RelativeDatagram> pendingRelRepeat;
    Clock::time_point relRepeatDue{};
    bool hasRxRel = false;
    std::uint32_t rxRelSeq = 0;
    std::uint32_t rxRelGen = 0;
    std::uint32_t rxRelCumX = 0;
    std::uint32_t rxRelCumY = 0;
    std::jthread worker;
    std::mutex joinMutex;
    static inline thread_local Impl* currentWorker = nullptr;

    Impl(const stream::SessionKeys& secret, bool host)
        : protection(host ? secret.inputH2C : secret.inputC2H, host ? secret.inputC2H : secret.inputH2C) {}

    ~Impl()
    {
        // Only callback-initiated destruction can leave the last reference on the worker itself.
        if (worker.joinable()) worker.detach();
        if (socket != INVALID_SOCKET) closesocket(socket);
        if (rxEvent != WSA_INVALID_EVENT) WSACloseEvent(rxEvent);
        if (wakeEvent) CloseHandle(wakeEvent);
        if (timer) CloseHandle(timer);
        if (winsockStarted) WSACleanup();
    }

    std::uint16_t bindSocket(std::string_view localIp, std::string_view peerIp)
    {
        WSADATA data{};
        winsockStarted = WSAStartup(MAKEWORD(2, 2), &data) == 0;
        sockaddr_in local{AF_INET};
        if (!winsockStarted || InetPtonA(AF_INET, std::string(localIp).c_str(), &local.sin_addr) != 1
            || InetPtonA(AF_INET, std::string(peerIp).c_str(), &peer.sin_addr) != 1) return 0;
        socket = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_OVERLAPPED);
        if (socket == INVALID_SOCKET) return 0;
        BOOL reset = FALSE;
        DWORD returned{};
        const int bufferBytes = 256 * 1024, tos = 0xb8;
        if (WSAIoctl(socket, SIO_UDP_CONNRESET, &reset, sizeof(reset), nullptr, 0, &returned, nullptr, nullptr)
            || setsockopt(socket, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufferBytes), sizeof(bufferBytes))
            || setsockopt(socket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufferBytes), sizeof(bufferBytes)))
            return 0;
        setsockopt(socket, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&tos), sizeof(tos));
        rxEvent = WSACreateEvent();
        wakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                      TIMER_MODIFY_STATE | SYNCHRONIZE);
        int size = sizeof(local);
        if (rxEvent == WSA_INVALID_EVENT || !wakeEvent || !timer
            || bind(socket, reinterpret_cast<sockaddr*>(&local), sizeof(local))
            || getsockname(socket, reinterpret_cast<sockaddr*>(&local), &size)
            || WSAEventSelect(socket, rxEvent, FD_READ)) return 0;
        for (auto* lane : {mouse.get(), keys.get()}) {
            if (!lane || ikcp_setmtu(lane, kcpMtu) < 0) return 0;
            ikcp_setoutput(lane, output);
            ikcp_nodelay(lane, 1, 5, 1, 1);
            lane->interval = 5; // The bundled KCP clamps the API argument to 10 ms.
            lane->rx_minrto = 15;
            ikcp_wndsize(lane, 256, 256);
        }
        return ntohs(local.sin_port);
    }

    bool transmit(std::span<const std::byte> payload)
    {
        auto destination = peer;
        destination.sin_port = htons(peerPort.load());
        std::array<std::byte, maxDatagramBytes> packet;
        const auto bytes = protection.seal(
            {.flags = stream::encryptedFlag, .sendTsUs = clockLowBits<std::chrono::microseconds>()}, payload, packet);
        if (bytes) {
            if (sendto(socket, reinterpret_cast<const char*>(packet.data()), static_cast<int>(bytes), 0,
                       reinterpret_cast<const sockaddr*>(&destination), sizeof(destination)) != SOCKET_ERROR) return true;
            const int error = WSAGetLastError();
            if (error == WSAEWOULDBLOCK || error == WSAENOBUFS) return true; // KCP will retry.
        }
        failed = true;
        return false;
    }

    static int output(const char* data, int size, ikcpcb* lane, void* context)
    {
        auto& link = *static_cast<Impl*>(context);
        auto payload = std::as_bytes(std::span(data, static_cast<std::size_t>(size)));
        if (!link.transmit(payload)) return -1;

        // A window reopening can put new events, retries and ACKs in one KCP datagram.
        // Copy only first-transmission discrete PUSH segments, even in a mixed flush.
        std::array<std::byte, kcpMtu> redundant;
        std::size_t used = 0;
        auto& next = link.nextFirstSn[lane->conv];
        constexpr int headerBytes = 24;
        static_assert(std::endian::native == std::endian::little); // KCP header fields are little-endian.
        while (payload.size() >= headerBytes) {
            std::uint32_t sn, length;
            std::memcpy(&sn, payload.data() + 12, sizeof(sn));
            std::memcpy(&length, payload.data() + 20, sizeof(length));
            if (length > payload.size() - headerBytes) break;
            const auto segment = payload.first(headerBytes + length);
            // Every local PUSH holds one 16-byte input message; KCP control segments have no payload.
            if (length == sizeof(Payload) && sn == next) {
                ++next;
                std::uint32_t kind;
                std::memcpy(&kind, segment.data() + headerBytes, sizeof(kind));
                if (!movement(static_cast<InputKind>(ntohl(kind)))) {
                    std::memcpy(redundant.data() + used, segment.data(), segment.size());
                    used += segment.size();
                }
            }
            payload = payload.subspan(segment.size());
        }
        return !used || link.transmit(std::span(redundant).first(used)) ? 0 : -1;
    }

    void deliver(std::optional<InputEvent> event = {})
    {
        Handler receive;
        std::deque<InputEvent> cached;
        {
            std::lock_guard lock(queueMutex);
            receive = handler;
            if (!receive) {
                if (event && !inbound.empty() && supersedesPosition(*event, inbound.back())) inbound.back() = *event;
                else if (event && inbound.size() < maxQueuedEvents) inbound.push_back(*event);
                else if (event) failed = true;
                return;
            }
            cached.swap(inbound);
        }
        for (auto prior : cached) {
            if (stopping) return;
            receive(prior);
        }
        if (event && !stopping) receive(*event);
    }

    void readPackets()
    {
        WSANETWORKEVENTS events{};
        if (WSAEnumNetworkEvents(socket, rxEvent, &events) || events.iErrorCode[FD_READ_BIT]) {
            failed = true;
            return;
        }
        // Drain the ready datagrams without replaying stale desktop positions after a stall.
        std::optional<InputEvent> position;
        const auto flushPosition = [&] {
            if (position) deliver(std::exchange(position, std::nullopt));
        };
        for (int i = 0; i < 64 && !stopping && !failed; ++i) {
            std::array<std::byte, maxDatagramBytes> buffer;
            sockaddr_in source{};
            int sourceBytes = sizeof(source);
            const int bytes = recvfrom(socket, reinterpret_cast<char*>(buffer.data()), static_cast<int>(buffer.size()),
                                       0, reinterpret_cast<sockaddr*>(&source), &sourceBytes);
            if (bytes == SOCKET_ERROR) {
                const int error = WSAGetLastError();
                if (error == WSAEMSGSIZE) continue;
                if (error != WSAEWOULDBLOCK) failed = true;
                break;
            }
            if (source.sin_addr.s_addr != peer.sin_addr.s_addr || ntohs(source.sin_port) != peerPort
                || bytes < stream::packetOverheadBytes + 24) continue;
            auto packet = std::span(buffer).first(bytes);
            const auto header = stream::readPacketHeader(packet);
            if (!header || header->type != stream::PacketType::Data || header->flags != stream::encryptedFlag) continue;
            const auto opened = protection.open(packet, packet.subspan(stream::packetHeaderBytes));
            if (!opened) continue;
            const auto* data = reinterpret_cast<const char*>(opened->payload.data());
            const auto channel = ikcp_getconv(data);
            if (channel == relativeMouseChannel) {
                if (opened->payload.size() != sizeof(RelativeDatagram)) continue;
                const auto fields = unpackRelativePacket(opened->payload);
                if (hasRxRel && static_cast<std::int32_t>(fields.seq - rxRelSeq) <= 0) continue;
                std::int32_t dx = 0;
                std::int32_t dy = 0;
                if (!hasRxRel || fields.modeGeneration != rxRelGen) {
                    dx = static_cast<std::int32_t>(fields.cumX);
                    dy = static_cast<std::int32_t>(fields.cumY);
                } else {
                    dx = static_cast<std::int32_t>(fields.cumX - rxRelCumX);
                    dy = static_cast<std::int32_t>(fields.cumY - rxRelCumY);
                }
                hasRxRel = true;
                rxRelSeq = fields.seq;
                rxRelGen = fields.modeGeneration;
                rxRelCumX = fields.cumX;
                rxRelCumY = fields.cumY;
                // Resynchronize the cumulative counters but discard implausible jumps.
                constexpr auto maxDelta = 8 * maxRelativeMoveCounts;
                if (dx < -maxDelta || dx > maxDelta || dy < -maxDelta || dy > maxDelta) continue;
                flushPosition();
                do {
                    const auto stepX = std::clamp(dx, -maxRelativeMoveCounts, maxRelativeMoveCounts);
                    const auto stepY = std::clamp(dy, -maxRelativeMoveCounts, maxRelativeMoveCounts);
                    dx -= stepX;
                    dy -= stepY;
                    deliver(InputEvent{InputKind::relativeMove, stepX, stepY, fields.modeGeneration});
                } while ((dx != 0 || dy != 0) && !stopping && !failed);
                continue;
            }
            if (channel > 1) continue;
            auto* lane = channel ? keys.get() : mouse.get();
            lane->current = clockLowBits<std::chrono::milliseconds>();
            if (ikcp_input(lane, data, static_cast<long>(opened->payload.size())) < 0) continue;
            while (!stopping && !failed && ikcp_peeksize(lane) >= 0) {
                Payload fields;
                if (ikcp_recv(lane, reinterpret_cast<char*>(fields.data()), sizeof(fields)) != sizeof(fields)) {
                    failed = true;
                    return;
                }
                const auto kind = static_cast<InputKind>(ntohl(fields[0]));
                if (kind < InputKind::absoluteMove || kind > InputKind::wheel || keyboard(kind) != (channel == 1))
                    continue;
                const InputEvent event{kind, std::bit_cast<std::int32_t>(ntohl(fields[1])),
                                       std::bit_cast<std::int32_t>(ntohl(fields[2])), ntohl(fields[3])};
                if (position && !supersedesPosition(event, *position)) flushPosition();
                if (kind == InputKind::absoluteMove) position = event;
                else deliver(event);
            }
        }
        if (!failed && !stopping) flushPosition();
    }

    bool sendQueued()
    {
        std::deque<InputEvent> events;
        {
            std::lock_guard lock(queueMutex);
            // Leave a lone position replaceable until due. A following button or wheel
            // forces its exact position out first, even within the four-millisecond window.
            if (outbound.size() == 1 && outbound.front().kind == InputKind::absoluteMove
                && outbound.front().modeGeneration == desktopGeneration && Clock::now() < nextDesktopMove)
                return true;
            events.swap(outbound);
        }
        for (auto event : events) {
            if (stopping || failed) break;
            if (event.kind == InputKind::relativeMove) {
                if (!hasTxRel || event.modeGeneration != txRelGen) {
                    hasTxRel = true;
                    txRelGen = event.modeGeneration;
                    txRelCumX = 0;
                    txRelCumY = 0;
                }
                ++txRelSeq;
                txRelCumX += static_cast<std::uint32_t>(event.x);
                txRelCumY += static_cast<std::uint32_t>(event.y);
                const auto datagram = packRelativePacket({txRelSeq, txRelGen, txRelCumX, txRelCumY});
                if (!transmit(datagram)) break;
                pendingRelRepeat = datagram;
                relRepeatDue = Clock::now() + relativeTailRepeatDelay;
                continue;
            }
            auto* lane = keyboard(event.kind) ? keys.get() : mouse.get();
            const Payload fields{htonl(std::to_underlying(event.kind)), htonl(event.x), htonl(event.y),
                                 htonl(event.modeGeneration)};
            if (ikcp_waitsnd(lane) >= maxQueuedEvents
                || ikcp_send(lane, reinterpret_cast<const char*>(fields.data()), sizeof(fields)) < 0) {
                failed = true;
                break;
            }
            ikcp_update(lane, clockLowBits<std::chrono::milliseconds>());
            ikcp_flush(lane);
            if (event.kind == InputKind::absoluteMove) {
                desktopGeneration = event.modeGeneration;
                nextDesktopMove = Clock::now() + desktopMoveInterval;
            }
        }
        return false;
    }

    void scheduleFlush(bool desktopMovePending)
    {
        const auto now = clockLowBits<std::chrono::milliseconds>();
        const auto steadyNow = Clock::now();
        unsigned delayMs = 11;
        if (pendingRelRepeat) {
            if (steadyNow >= relRepeatDue) {
                const auto repeat = *pendingRelRepeat;
                pendingRelRepeat.reset();
                transmit(repeat);
            } else {
                const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                    (relRepeatDue - steadyNow) + std::chrono::microseconds(999)).count();
                delayMs = std::min(delayMs, std::clamp<unsigned>(static_cast<unsigned>(remaining), 1, 10));
            }
        }
        for (auto* lane : {mouse.get(), keys.get()}) {
            if (!ikcp_waitsnd(lane) && !lane->ackcount) continue;
            ikcp_update(lane, now);
            if (lane->ackcount) ikcp_flush(lane);
            if (lane->state == static_cast<IUINT32>(-1)) failed = true;
            if (ikcp_waitsnd(lane) || lane->ackcount)
                delayMs = std::min(delayMs, std::clamp<unsigned>(ikcp_check(lane, now) - now, 1, 5));
        }
        if (delayMs <= 10 || desktopMovePending) {
            LARGE_INTEGER due{};
            due.QuadPart = -10'000LL * delayMs;
            if (desktopMovePending) {
                using TimerTick = std::chrono::duration<LONGLONG, std::ratio<1, 10'000'000>>;
                const auto ticks = std::chrono::ceil<TimerTick>(nextDesktopMove - Clock::now()).count();
                due.QuadPart = -std::min(-due.QuadPart, std::max(1LL, ticks));
            }
            if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) failed = true;
            activeTimer = true;
        } else {
            if (activeTimer) CancelWaitableTimer(timer);
            std::lock_guard lock(queueMutex);
            activeTimer = !outbound.empty();
        }
    }

    void run()
    {
        currentWorker = this;
        SetThreadDescription(GetCurrentThread(), L"InputLinkThread");
        if (!SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL)) failed = true;
        const HANDLE handles[]{wakeEvent, rxEvent, timer};
        while (!stopping && !failed) {
            const DWORD ready = WaitForMultipleObjects(3, handles, FALSE, INFINITE);
            if (stopping) break;
            if (ready == WAIT_FAILED) { failed = true; break; }
            if (ready == WAIT_OBJECT_0 + 1 || WaitForSingleObject(rxEvent, 0) == WAIT_OBJECT_0) readPackets();
            if (ready == WAIT_OBJECT_0) deliver();
            const bool desktopMovePending = sendQueued();
            scheduleFlush(desktopMovePending);
        }
        closesocket(std::exchange(socket, INVALID_SOCKET));
        activeTimer = false;
    }
};

InputLink::InputLink() = default;
InputLink::~InputLink() { close(); }

std::uint16_t InputLink::open(std::string_view localIpv4, std::string_view peerIpv4,
                             const InputMasterKey& keys, bool host)
{
    close();
    try {
        auto link = std::make_shared<Impl>(stream::deriveSessionKeys(std::as_bytes(std::span(keys))), host);
        const auto port = link->bindSocket(localIpv4, peerIpv4);
        if (!port) return 0;
        link->worker = std::jthread([link] { link->run(); });
        impl.store(link);
        return port;
    } catch (const std::runtime_error&) {
        return 0;
    }
}

void InputLink::setPeerPort(std::uint16_t port)
{
    if (auto link = impl.load()) link->peerPort = port;
}

void InputLink::setReceiveHandler(std::function<void(InputEvent)> receive)
{
    if (auto link = impl.load()) {
        std::lock_guard lock(link->queueMutex);
        link->handler = std::move(receive);
        SetEvent(link->wakeEvent);
    }
}

bool InputLink::isFlushTimerActive() const
{
    auto link = impl.load();
    return link && link->activeTimer;
}

bool InputLink::hasFailed() const
{
    auto link = impl.load();
    return link && link->failed;
}

void InputLink::close()
{
    auto link = impl.load();
    if (!link) return;
    link->stopping = true;
    SetEvent(link->wakeEvent);
    if (Impl::currentWorker == link.get()) return;
    std::lock_guard lock(link->joinMutex);
    if (link->worker.joinable()) link->worker.join();
    auto expected = link;
    impl.compare_exchange_strong(expected, {});
}

bool InputLink::send(InputEvent event)
{
    auto link = impl.load();
    if (!link || event.kind < InputKind::absoluteMove || event.kind > InputKind::wheel) return false;
    std::lock_guard lock(link->queueMutex);
    auto& queue = link->outbound;
    if (link->stopping || link->failed || !link->peerPort) return false;
    if (!queue.empty() && supersedesPosition(event, queue.back())) {
        queue.back() = event;
        return true; // The worker already has a wake event or a deadline for this position.
    }
    if (queue.size() >= maxQueuedEvents) return false;
    queue.push_back(event);
    link->activeTimer = true;
    SetEvent(link->wakeEvent);
    return true;
}

bool InputLink::service(const std::function<void(InputEvent)>& receive)
{
    auto link = impl.load();
    if (!link) return true;
    std::deque<InputEvent> cached;
    {
        std::lock_guard lock(link->queueMutex);
        if (receive && !link->handler) cached.swap(link->inbound);
    }
    for (auto event : cached) {
        if (link->stopping) break;
        receive(event);
    }
    return !link->failed;
}
}
