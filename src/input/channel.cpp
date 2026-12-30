module;
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>
#include <ikcp.h>

module kivovik.input;

import :desktop_positions;
import std;
import kivovik.transport;

namespace kivovik {
namespace {
using Payload = std::array<std::uint32_t, 4>;
using PositionedPayload = std::array<std::uint32_t, 7>;
using TurnPayload = std::array<std::uint32_t, 8>;
using MotionDatagram = std::array<std::byte, 24>;
using Lane = std::unique_ptr<ikcpcb, decltype(&ikcp_release)>;
using Clock = std::chrono::steady_clock;
constexpr int kcpMtu = 1024;
constexpr auto maxDatagramBytes = kcpMtu + stream::packetOverheadBytes;
constexpr int maxQueuedEvents = 16384;
constexpr std::uint32_t relativeMouseChannel = 2;
constexpr std::uint32_t desktopMouseChannel = 3;
constexpr auto tailRepeatDelay = std::chrono::milliseconds(10);

struct MotionFields {
    std::uint32_t seq = 0;
    std::uint32_t modeGeneration = 0;
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t afterMessages = 0;
};

MotionDatagram packMotionPacket(std::uint32_t channel, const MotionFields& fields)
{
    MotionDatagram out{};
    const std::array<std::uint32_t, 6> words{
        channel,
        htonl(fields.seq),
        htonl(fields.modeGeneration),
        htonl(fields.x),
        htonl(fields.y),
        htonl(fields.afterMessages)
    };
    std::memcpy(out.data(), words.data(), out.size());
    return out;
}

MotionFields unpackMotionPacket(std::span<const std::byte> data)
{
    std::array<std::uint32_t, 6> words{};
    std::memcpy(words.data(), data.data(), data.size());
    return {ntohl(words[1]), ntohl(words[2]), ntohl(words[3]), ntohl(words[4]), ntohl(words[5])};
}

bool keyboard(InputKind kind)
{
    return kind == InputKind::keyDown || kind == InputKind::keyUp || kind == InputKind::lockKeys;
}

bool wireInput(InputEvent event, bool lockKeys)
{
    return (event.kind >= InputKind::absoluteMove && event.kind <= InputKind::wheel)
        || (lockKeys && validLockKeys(event));
}

bool movement(InputKind kind) { return kind == InputKind::relativeMove || kind == InputKind::absoluteMove; }

bool rightEdge(const InputEvent& event)
{
    return (event.kind == InputKind::buttonDown || event.kind == InputKind::buttonUp)
        && event.x == std::to_underlying(MouseButton::right);
}

void trackRightButton(const InputEvent& event, bool& held)
{
    if (rightEdge(event)) held = event.kind == InputKind::buttonDown;
}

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
    using Handler = std::function<void(ReceivedInput)>;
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
    const bool hostSide;
    std::condition_variable playbackReady;
    struct Outgoing {
        InputEvent event;
        RawMouseSample raw;
    };
    std::deque<Outgoing> outbound;
    MousePacketHandler trace;
    std::deque<ReceivedInput> inbound;
    Clock::time_point queuedAt{};
    std::atomic<int> maxQueueWaitUs{-1};
    bool queuedRightDown = false; // Protected by queueMutex, may be ahead of the worker.
    Handler handler;
    std::array<std::uint32_t, 2> nextFirstSn{};
    std::atomic<bool> desktopPositions{};
    std::atomic<std::uint32_t> firstGeneration{};
    std::atomic_bool desktopChanged{};
    bool txRightDown = false, rxRightDown = false;
    std::uint32_t txMouseMessages = 0, txPositionSeq = 0;
    std::optional<InputEvent> lastPosition;
    DesktopPositions rxPositions;
    std::atomic<bool> cursorTurnFences{}, lockKeys{};
    std::uint32_t txRightEdges = 0, rxRightEdges = 0;
    std::deque<MotionFields> pendingRelative;
    bool hasTxRel = false;
    std::uint32_t txRelSeq = 0;
    std::uint32_t txRelGen = 0;
    std::uint32_t txRelCumX = 0;
    std::uint32_t txRelCumY = 0;
    std::optional<MotionDatagram> pendingRepeat;
    Clock::time_point repeatDue{};
    bool hasRxRel = false;
    std::uint32_t rxRelSeq = 0;
    std::uint32_t rxRelGen = 0;
    std::uint32_t rxRelCumX = 0;
    std::uint32_t rxRelCumY = 0;
    std::jthread worker, playback;
    std::mutex joinMutex;
    static inline thread_local Impl* currentWorker = nullptr;

    Impl(const stream::SessionKeys& secret, bool host)
        : protection(host ? secret.inputH2C : secret.inputC2H, host ? secret.inputC2H : secret.inputH2C),
          hostSide(host) {}

    ~Impl()
    {
        // Only callback-initiated destruction can leave the last reference on the worker itself.
        if (worker.joinable()) worker.detach();
        if (playback.joinable()) playback.detach();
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

    bool transmit(std::span<const std::byte> payload, int* sendError = nullptr)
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
            if (sendError) *sendError = error;
            if (error == WSAEWOULDBLOCK || error == WSAENOBUFS) return true; // KCP retries edges. Motion has a cumulative value or a final repeat.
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
            if ((length == sizeof(Payload) || length == sizeof(PositionedPayload) || length == sizeof(TurnPayload))
                && sn == next) {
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

    void runPlayback()
    {
        currentWorker = this;
        SetThreadDescription(GetCurrentThread(), L"InputPlayback");
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        std::unique_lock lock(queueMutex);
        for (;;) {
            playbackReady.wait(lock, [&] { return stopping || failed || (handler && !inbound.empty()); });
            if (stopping || failed) return;
            auto receive = handler;
            const auto event = inbound.front();
            inbound.pop_front();
            lock.unlock();
            if (event.modeGeneration >= firstGeneration) receive(event);
            lock.lock();
        }
    }

    void deliver(std::optional<InputEvent> event = {}, std::uint32_t rxSeq = 0)
    {
        if (hostSide && !event) return;
        Handler receive;
        std::deque<ReceivedInput> cached;
        {
            std::lock_guard lock(queueMutex);
            if (event && event->modeGeneration < firstGeneration) return;
            if (hostSide || !handler) {
                if (!event) return;
                const ReceivedInput item{*event, Clock::now(), rxSeq};
                if (!rxRightDown && !inbound.empty() && supersedesPosition(*event, inbound.back()))
                    inbound.back() = item;
                else if (inbound.size() < maxQueuedEvents) inbound.push_back(item);
                else failed = true;
                if (handler) playbackReady.notify_one();
                return;
            }
            receive = handler;
            cached.swap(inbound);
        }
        for (auto prior : cached) {
            if (stopping) return;
            if (prior.modeGeneration >= firstGeneration) receive(prior);
        }
        if (event && !stopping) receive({*event, Clock::now()});
    }

    void deliverRelative(const MotionFields& fields)
    {
        if (fields.modeGeneration < firstGeneration
            || (hasRxRel && static_cast<std::int32_t>(fields.seq - rxRelSeq) <= 0)) return;
        std::int32_t dx = 0;
        std::int32_t dy = 0;
        if (!hasRxRel || fields.modeGeneration != rxRelGen) {
            dx = static_cast<std::int32_t>(fields.x);
            dy = static_cast<std::int32_t>(fields.y);
        } else {
            dx = static_cast<std::int32_t>(fields.x - rxRelCumX);
            dy = static_cast<std::int32_t>(fields.y - rxRelCumY);
        }
        hasRxRel = true;
        rxRelSeq = fields.seq;
        rxRelGen = fields.modeGeneration;
        rxRelCumX = fields.x;
        rxRelCumY = fields.y;
        // Resynchronize the cumulative counters but discard implausible jumps.
        constexpr auto maxDelta = 8 * maxRelativeMoveCounts;
        if (dx < -maxDelta || dx > maxDelta || dy < -maxDelta || dy > maxDelta) return;
        do {
            const auto stepX = std::clamp(dx, -maxRelativeMoveCounts, maxRelativeMoveCounts);
            const auto stepY = std::clamp(dy, -maxRelativeMoveCounts, maxRelativeMoveCounts);
            dx -= stepX;
            dy -= stepY;
            deliver(InputEvent{InputKind::relativeMove, stepX, stepY, fields.modeGeneration}, fields.seq);
        } while ((dx != 0 || dy != 0) && !stopping && !failed);
    }

    void receiveRelative(const MotionFields& fields)
    {
        const auto ahead = static_cast<std::int32_t>(fields.afterMessages - rxRightEdges);
        if (!cursorTurnFences || ahead == 0) {
            deliverRelative(fields);
        } else if (ahead > 0) {
            // Keep reversals while a press is in flight. Newer cumulative reports
            // and the next reliable edge cover older samples if the queue fills.
            if (pendingRelative.size() == 256) pendingRelative.pop_front();
            pendingRelative.push_back(fields);
        }
    }

    void advanceRightEdge()
    {
        ++rxRightEdges;
        hasRxRel = false;
        if (pendingRelative.empty()) return;
        // Only reports already waiting for this edge can be reordered without
        // adding latency. Project from a fixed sequence to handle wraparound.
        std::ranges::sort(pendingRelative, {}, [base = pendingRelative.front().seq](const MotionFields& fields) {
            return static_cast<std::int32_t>(fields.seq - base);
        });
        std::erase_if(pendingRelative, [&](const MotionFields& fields) {
            if (fields.afterMessages != rxRightEdges) return false;
            if (!stopping && !failed) deliverRelative(fields);
            return true;
        });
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
        const auto queuePosition = [&](std::optional<InputEvent> next) {
            if (!next || rxRightDown) return;
            if (position && !supersedesPosition(*next, *position)) flushPosition();
            position = next;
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
            if (channel == desktopMouseChannel) {
                if (opened->payload.size() != sizeof(MotionDatagram)) continue;
                const auto fields = unpackMotionPacket(opened->payload);
                if (fields.modeGeneration < firstGeneration || fields.x > 65535 || fields.y > 65535) continue;
                queuePosition(rxPositions.receive({fields.seq, fields.afterMessages,
                    {InputKind::absoluteMove, static_cast<int>(fields.x), static_cast<int>(fields.y), fields.modeGeneration}}));
                continue;
            }
            if (channel == relativeMouseChannel) {
                if (opened->payload.size() != sizeof(MotionDatagram)) continue;
                const auto fields = unpackMotionPacket(opened->payload);
                if (trace) trace({MousePacket::Stage::rx, Clock::now(), fields.modeGeneration, fields.seq});
                if (fields.modeGeneration < firstGeneration) continue;
                flushPosition();
                receiveRelative(fields);
                continue;
            }
            if (channel > 1) continue;
            auto* lane = channel ? keys.get() : mouse.get();
            lane->current = clockLowBits<std::chrono::milliseconds>();
            if (ikcp_input(lane, data, static_cast<long>(opened->payload.size())) < 0) continue;
            while (!stopping && !failed && ikcp_peeksize(lane) >= 0) {
                TurnPayload fields{};
                const int length = ikcp_recv(lane, reinterpret_cast<char*>(fields.data()), sizeof(fields));
                const bool turnPayload = cursorTurnFences && length == sizeof(TurnPayload);
                if (length != sizeof(Payload) && length != sizeof(PositionedPayload) && !turnPayload) {
                    failed = true;
                    return;
                }
                const auto kind = static_cast<InputKind>(ntohl(fields[0]));
                const InputEvent event{kind, std::bit_cast<std::int32_t>(ntohl(fields[1])),
                                       std::bit_cast<std::int32_t>(ntohl(fields[2])), ntohl(fields[3])};
                if (keyboard(kind) != (channel == 1) || !wireInput(event, hostSide && lockKeys)) continue;
                if (event.modeGeneration < firstGeneration) {
                    // KCP still counts this message in the position stream even though it belonged to the old desktop.
                    if (cursorTurnFences && rightEdge(event)) advanceRightEdge();
                    if (!channel) queuePosition(rxPositions.afterMouseMessage());
                    continue;
                }
                if (turnPayload) {
                    if (!rightEdge(event)) continue;
                    flushPosition();
                    if (trace) trace({MousePacket::Stage::fence, Clock::now(), ntohl(fields[5]), ntohl(fields[4])});
                    deliverRelative({ntohl(fields[4]), ntohl(fields[5]), ntohl(fields[6]), ntohl(fields[7])});
                } else if (length == sizeof(PositionedPayload)) {
                    if (keyboard(kind) || movement(kind)) continue;
                    queuePosition(rxPositions.receive({ntohl(fields[4]), rxPositions.messageCount(),
                        {InputKind::absoluteMove, std::bit_cast<std::int32_t>(ntohl(fields[5])),
                         std::bit_cast<std::int32_t>(ntohl(fields[6])), event.modeGeneration}}));
                }
                if (kind == InputKind::absoluteMove && !rxRightDown) queuePosition(event);
                else {
                    flushPosition();
                    trackRightButton(event, rxRightDown);
                    deliver(event);
                    if (cursorTurnFences && rightEdge(event)) advanceRightEdge();
                }
                if (!channel) queuePosition(rxPositions.afterMouseMessage());
            }
        }
        if (!failed && !stopping) flushPosition();
    }

    void sendQueued()
    {
        std::deque<Outgoing> events;
        {
            std::lock_guard lock(queueMutex);
            if (outbound.empty()) return;
            events.swap(outbound);
            const auto waitUs = static_cast<int>((Clock::now() - queuedAt) / std::chrono::microseconds(1));
            if (waitUs > maxQueueWaitUs.load(std::memory_order_relaxed))
                maxQueueWaitUs.store(waitUs, std::memory_order_relaxed);
        }
        for (const auto& [event, raw] : events) {
            if (stopping || failed) break;
            if (event.kind == InputKind::relativeMove) {
                // Preserve sub-count and coalesced reports in diagnostics without sending an empty move.
                if (raw.captured != Clock::time_point{} && !event.x && !event.y) {
                    if (trace) trace({MousePacket::Stage::raw, raw.captured, event.modeGeneration, 0, 0, 0, raw});
                    continue;
                }
                if (!hasTxRel || event.modeGeneration != txRelGen) {
                    hasTxRel = true;
                    txRelGen = event.modeGeneration;
                    txRelCumX = 0;
                    txRelCumY = 0;
                }
                ++txRelSeq;
                txRelCumX += static_cast<std::uint32_t>(event.x);
                txRelCumY += static_cast<std::uint32_t>(event.y);
                lastPosition.reset();
                pendingRepeat = packMotionPacket(relativeMouseChannel,
                    {txRelSeq, txRelGen, txRelCumX, txRelCumY, txRightEdges});
                const auto at = Clock::now();
                int error = 0;
                const bool ok = transmit(*pendingRepeat, &error);
                if (trace) trace({MousePacket::Stage::tx, at, txRelGen, txRelSeq, event.x, event.y, raw, error});
                if (!ok) break;
                repeatDue = Clock::now() + tailRepeatDelay;
                continue;
            }
            if (event.kind == InputKind::absoluteMove && !txRightDown && desktopPositions) {
                lastPosition = event;
                pendingRepeat = packMotionPacket(desktopMouseChannel, {++txPositionSeq, event.modeGeneration,
                    static_cast<std::uint32_t>(event.x), static_cast<std::uint32_t>(event.y), txMouseMessages});
                if (!transmit(*pendingRepeat)) break;
                repeatDue = Clock::now() + tailRepeatDelay;
                continue;
            }
            auto* lane = keyboard(event.kind) ? keys.get() : mouse.get();
            TurnPayload fields{htonl(std::to_underlying(event.kind)), htonl(event.x), htonl(event.y),
                               htonl(event.modeGeneration)};
            int length = sizeof(Payload);
            if (lane == mouse.get()) {
                // The reliable edge carries its own landing point even if the last UDP move was lost.
                if (lastPosition && lastPosition->modeGeneration == event.modeGeneration && !movement(event.kind)) {
                    fields[4] = htonl(txPositionSeq);
                    fields[5] = htonl(lastPosition->x);
                    fields[6] = htonl(lastPosition->y);
                    length = sizeof(PositionedPayload);
                }
                if (cursorTurnFences && rightEdge(event)) {
                    // Close this phase before changing the playback button state,
                    // even if the last UDP report was lost or overtaken by the edge.
                    if (hasTxRel && !lastPosition) {
                        fields[4] = htonl(txRelSeq);
                        fields[5] = htonl(txRelGen);
                        fields[6] = htonl(txRelCumX);
                        fields[7] = htonl(txRelCumY);
                        length = sizeof(TurnPayload);
                    }
                    ++txRightEdges;
                    hasTxRel = false;
                    pendingRepeat.reset();
                }
                if (lastPosition) pendingRepeat.reset();
                lastPosition.reset();
                trackRightButton(event, txRightDown);
                ++txMouseMessages;
            }
            if (ikcp_waitsnd(lane) >= maxQueuedEvents
                || ikcp_send(lane, reinterpret_cast<const char*>(fields.data()), length) < 0) {
                failed = true;
                break;
            }
            ikcp_update(lane, clockLowBits<std::chrono::milliseconds>());
            ikcp_flush(lane);
            if (trace && length == sizeof(TurnPayload))
                trace({MousePacket::Stage::fence, Clock::now(), txRelGen, txRelSeq});
        }
    }

    void scheduleFlush()
    {
        const auto now = clockLowBits<std::chrono::milliseconds>();
        const auto steadyNow = Clock::now();
        unsigned delayMs = 11;
        if (pendingRepeat) {
            if (steadyNow >= repeatDue) {
                const auto repeat = *pendingRepeat;
                pendingRepeat.reset();
                int error = 0;
                const auto at = Clock::now();
                transmit(repeat, &error);
                if (trace && repeat.front() == std::byte{relativeMouseChannel})
                    trace({MousePacket::Stage::repeat, at, txRelGen, txRelSeq, 0, 0, {}, error});
            } else {
                const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                    (repeatDue - steadyNow) + std::chrono::microseconds(999)).count();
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
        if (delayMs <= 10) {
            LARGE_INTEGER due{};
            due.QuadPart = -10'000LL * delayMs;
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
            if (desktopChanged.exchange(false)) {
                txRightDown = rxRightDown = false;
                lastPosition.reset();
                pendingRepeat.reset();
                hasTxRel = hasRxRel = false;
                // Right-button counts follow the KCP lane for the lifetime of the link.
                std::erase_if(pendingRelative, [first = firstGeneration.load()](const MotionFields& fields) {
                    return fields.modeGeneration < first;
                });
            }
            if (ready == WAIT_OBJECT_0 + 1 || WaitForSingleObject(rxEvent, 0) == WAIT_OBJECT_0) readPackets();
            if (ready == WAIT_OBJECT_0) deliver();
            sendQueued();
            scheduleFlush();
        }
        closesocket(std::exchange(socket, INVALID_SOCKET));
        activeTimer = false;
    }
};

InputLink::InputLink() = default;
InputLink::~InputLink() { close(); }

std::uint16_t InputLink::open(std::string_view localIpv4, std::string_view peerIpv4,
                             const InputMasterKey& keys, bool host, MousePacketHandler trace)
{
    close();
    try {
        auto link = std::make_shared<Impl>(stream::deriveSessionKeys(std::as_bytes(std::span(keys))), host);
        link->trace = std::move(trace);
        const auto port = link->bindSocket(localIpv4, peerIpv4);
        if (!port) return 0;
        link->worker = std::jthread([link] { link->run(); });
        impl.store(link);
        return port;
    } catch (const std::runtime_error&) {
        return 0;
    }
}

void InputLink::setPeerPort(std::uint16_t port, bool desktopPositions, bool cursorTurnFences, bool lockKeys)
{
    if (auto link = impl.load()) {
        link->desktopPositions = desktopPositions;
        link->cursorTurnFences = cursorTurnFences;
        link->lockKeys = lockKeys;
        link->peerPort = port;
    }
}

void InputLink::setReceiveHandler(std::function<void(ReceivedInput)> receive)
{
    if (auto link = impl.load()) {
        std::lock_guard lock(link->queueMutex);
        if (link->stopping) return;
        link->handler = std::move(receive);
        if (link->hostSide) {
            if (!link->playback.joinable()) {
                try {
                    link->playback = std::jthread([link] { link->runPlayback(); });
                } catch (const std::system_error&) {
                    link->failed = true;
                }
            }
            link->playbackReady.notify_one();
        } else SetEvent(link->wakeEvent);
    }
}

void InputLink::discardDesktopInput(std::uint32_t firstGeneration)
{
    if (auto link = impl.load()) {
        std::lock_guard lock(link->queueMutex);
        link->outbound.clear();
        link->inbound.clear();
        link->queuedRightDown = false;
        link->firstGeneration = firstGeneration;
        link->desktopChanged = true;
        SetEvent(link->wakeEvent);
    }
}

bool InputLink::isFlushTimerActive() const
{
    auto link = impl.load();
    return link && link->activeTimer;
}

int InputLink::takeMaxQueueWaitUs()
{
    auto link = impl.load();
    return link ? link->maxQueueWaitUs.exchange(-1) : -1;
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
    {
        std::lock_guard lock(link->queueMutex);
        link->stopping = true;
    }
    link->playbackReady.notify_one();
    SetEvent(link->wakeEvent);
    if (Impl::currentWorker == link.get()) return;
    std::lock_guard lock(link->joinMutex);
    if (link->worker.joinable()) link->worker.join();
    if (link->playback.joinable()) link->playback.join();
    auto expected = link;
    impl.compare_exchange_strong(expected, {});
}

bool InputLink::send(InputEvent event, RawMouseSample raw)
{
    auto link = impl.load();
    if (!link || !wireInput(event, !link->hostSide && link->lockKeys)) return false;
    std::lock_guard lock(link->queueMutex);
    auto& queue = link->outbound;
    if (link->stopping || link->failed || !link->peerPort) return false;
    if (!link->queuedRightDown && !queue.empty() && supersedesPosition(event, queue.back().event)) {
        queue.back().event = event;
        return true; // The worker already has a wake event for this position.
    }
    if (queue.size() >= maxQueuedEvents) return false;
    if (queue.empty()) link->queuedAt = Clock::now();
    queue.push_back({event, raw});
    trackRightButton(event, link->queuedRightDown);
    link->activeTimer = true;
    SetEvent(link->wakeEvent);
    return true;
}

bool InputLink::service(const std::function<void(InputEvent)>& receive)
{
    auto link = impl.load();
    if (!link) return true;
    std::deque<ReceivedInput> cached;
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
