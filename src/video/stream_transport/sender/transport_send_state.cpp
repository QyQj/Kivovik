module;
#include <winsock2.h>
#include <windows.h>
#include <intrin.h>

module kivovik.stream_transport:send_state;

import kivovik.stream_transport;

import :batch_writer;
import :delivery_tracker;
import :endpoint;
import :packetizer;
import :sent_ring;
import std;

namespace kivovik::stream {
using namespace std::chrono_literals;

struct TransportSendThread {
    TransportSendThread(const UdpTransportConfig& config, const UdpPeer& peer, UdpSenderCallbacks handlers)
        : udp(config), writer(udp), protection(config.keys.videoH2C, config.keys.videoC2H),
          pmtu(PmtuRole::Host, udp.ipv6, protection), callbacks(std::move(handlers)),
          maxFrameBytes(config.maxFrameBytes), trace(GetEnvironmentVariableW(L"KIVOVIK_PACKET_TRACE", traceValue, 2) == 1 && traceValue[0] == L'1')
    {
        if (!udp.setPeer(peer) || !frameReady || !nackUrgent || !timer || !maxFrameBytes || maxFrameBytes > 4 * 1024 * 1024)
            throw std::runtime_error("Could not initialize video UDP sender");
        try {
            recvThread = std::jthread([this](std::stop_token stop) { receive(stop); });
            sendThread = std::jthread([this](std::stop_token stop) {
                try { send(stop); } catch (const std::runtime_error&) { error = WSAEFAULT; }
            });
        } catch (...) {
            recvThread.request_stop();
            throw;
        }
    }

    ~TransportSendThread()
    {
        sendThread.request_stop();
        recvThread.request_stop();
        SetEvent(frameReady.get());
    }

    void recover(LossRecoverPayload loss, std::optional<TransportTime> receivedAt = {},
                 std::optional<std::uint64_t> sendingEpoch = {}, std::unique_lock<std::mutex> lock = {})
    {
        if (!lock.owns_lock()) lock = std::unique_lock(queueMutex);
        if (sendingEpoch && *sendingEpoch != recoveryEpoch.load()) return;
        if (receivedAt) {
            auto effective = loss;
            bool olderOrSame = false;
            bool upgrade = false;
            if (lastLoss) {
                const auto distance = wrappedDifference(loss.lostFrameId, lastLoss->first.lostFrameId);
                upgrade = !loss.lastCompletedFrame && lastLoss->first.lastCompletedFrame;
                if (distance < 0 && !upgrade) return;
                olderOrSame = distance <= 0;
                if (olderOrSame) {
                    if (!lastLoss->first.lastCompletedFrame) effective.lastCompletedFrame = 0;
                    if (distance < 0) effective.lostFrameId = lastLoss->first.lostFrameId;
                }
            }
            const auto matches = [hard = !effective.lastCompletedFrame](unsigned flags) {
                return flags & (hard ? idrCodecFlag : idrCodecFlag | ltrRecoveryCodecFlag);
            };
            const auto protects = [&](std::uint32_t frameId, unsigned flags) {
                return matches(flags) && (olderOrSame || wrappedDifference(frameId, effective.lostFrameId) > 0);
            };
            const bool activeProtects = activeFrameFlags && protects(activeFrameId, *activeFrameFlags);
            const bool queuedProtects = std::ranges::any_of(frames, [&](const auto& frame) {
                return protects(frame.frameId, frame.header.codecFlags);
            });
            if (activeProtects || queuedProtects) {
                if (!lastLoss || upgrade || wrappedDifference(effective.lostFrameId, lastLoss->first.lostFrameId) > 0)
                    lastLoss = std::pair{effective, *receivedAt};
                return;
            }
            if (olderOrSame && !upgrade && *receivedAt - lastLoss->second < 100ms) return;
            loss = effective;
        }
        if (receivedAt || (sendingEpoch && loss.lostFrameId))
            lastLoss = std::pair{loss, receivedAt.value_or(TransportClock::now())};
        activeFrameFlags.reset();
        activeFrameId = 0;
        frames.clear();
        queuedBytes = 0;
        nacks.clear();
        ++recoveryEpoch;
        needKeyframe = true;
        lock.unlock();
        SetEvent(nackUrgent.get());
        if (callbacks.lossRecover) callbacks.lossRecover(loss);
    }

    static void mergeFeedback(std::optional<SenderFeedback>& pending, SenderFeedback sample)
    {
        if (!pending) {
            pending = std::move(sample);
            return;
        }
        auto& merged = *pending;
        merged.wire = std::move(sample.wire);
        merged.receivedAt = sample.receivedAt;
        merged.receivedPackets = sample.receivedPackets;
        merged.lostPackets = std::max(merged.lostPackets, sample.lostPackets);
        merged.maxLossRun = std::max(merged.maxLossRun, sample.maxLossRun);
        if (sample.latestLostSeq && (!merged.latestLostSeq
            || wrappedDifference(*sample.latestLostSeq, *merged.latestLostSeq) > 0))
            merged.latestLostSeq = sample.latestLostSeq;
        if (sample.highestSentSeq && (!merged.highestSentSeq
            || wrappedDifference(*sample.highestSentSeq, *merged.highestSentSeq) > 0))
            merged.highestSentSeq = sample.highestSentSeq;
        if (sample.rtt && (!merged.rtt || *sample.rtt < *merged.rtt)) merged.rtt = sample.rtt;
        merged.groups.append_range(sample.groups);
        // The latest advancing ACK measures cumulative bytes since its anchor was sent.
        if (sample.delivery.bytes > 0) merged.delivery = sample.delivery;
    }

    void handleDatagram(std::span<const std::byte> bytes, TransportTime now, std::span<std::byte> payload,
                        std::span<std::byte> reply, std::optional<SenderFeedback>& pendingFeedback)
    {
        const auto header = readPacketHeader(bytes);
        if (!header) return;
        if (header->type == PacketType::PmtuProbe || header->type == PacketType::PmtuAck) {
            std::size_t written;
            {
                const std::scoped_lock lock(protectionMutex);
                written = pmtu.onDatagram(now, bytes, reply);
                mtu = pmtu.currentMtu();
            }
            if (written && !udp.send(reply.first(written))) ready = true;
            SetEvent(nackUrgent.get());
            return;
        }
        std::optional<OpenedPacket> opened;
        {
            const std::scoped_lock lock(protectionMutex);
            opened = protection.open(bytes, payload);
        }
        if (!opened) return;
        switch (opened->header.type) {
        case PacketType::Feedback:
            if (auto report = readFeedback(opened->payload)) {
                std::optional<SenderFeedback> sample;
                {
                    const std::scoped_lock lock(deliveryMutex);
                    sample = delivery.acknowledge(std::move(*report), now);
                }
                if (sample) {
                    const auto id = sample->wire.lastCompletedFrame;
                    const auto prev = confirmedFrameId.load();
                    if (id && (!prev || wrappedDifference(id, prev) > 0)) confirmedFrameId = id;
                    mergeFeedback(pendingFeedback, std::move(*sample));
                }
            }
            break;
        case PacketType::Nack:
            if (auto nack = readNack(opened->payload); nack && nack->missingShards.size() <= 16) {
                const std::scoped_lock lock(queueMutex);
                if (nacks.size() < 32) nacks.push_back(std::move(*nack));
                SetEvent(nackUrgent.get());
            }
            break;
        case PacketType::LossRecover:
            if (auto loss = readLossRecover(opened->payload)) recover(*loss, now);
            break;
        default:
            break;
        }
    }

    void receive(std::stop_token stop)
    {
        SetThreadDescription(GetCurrentThread(), L"TransportRecvThread");
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        std::array<std::byte, maxProbeMtu> packet, payload, reply;
        while (!stop.stop_requested()) {
            std::optional<SenderFeedback> pendingFeedback;
            for (unsigned count = 0; count < 64; ++count) {
                if (count > 0) {
                    u_long available = 0;
                    if (ioctlsocket(udp.socket, FIONREAD, &available) != 0 || available == 0) break;
                }
                TransportTime now;
                const int size = udp.read(packet, now);
                if (size <= 0) break;
                handleDatagram(std::span(packet).first(size), now, payload, reply, pendingFeedback);
            }
            if (pendingFeedback) {
                if (pendingFeedback->rtt) rtt = *pendingFeedback->rtt;
                if (callbacks.feedback) callbacks.feedback(std::move(*pendingFeedback));
            }
        }
    }

    void probe(TransportTime now)
    {
        std::array<std::byte, maxProbeMtu> packet;
        const std::scoped_lock lock(protectionMutex);
        const auto size = pmtu.poll(now, std::chrono::ceil<std::chrono::milliseconds>(rtt.load()), packet);
        if (size && udp.send(std::span(packet).first(size)) == WSAEMSGSIZE) pmtu.onProbeTooBig(now);
    }

    void wait(TransportTime deadline)
    {
        const auto now = TransportClock::now();
        if (deadline <= now) return;
        HANDLE events[]{frameReady.get(), nackUrgent.get(), timer.get()};
        const auto beforeSpin = deadline - now - 200us;
        if (beforeSpin > 0ns) {
            LARGE_INTEGER due;
            due.QuadPart = -std::max<std::int64_t>(1, beforeSpin / 100ns);
            SetWaitableTimer(timer.get(), &due, 0, nullptr, nullptr, FALSE);
            if (WaitForMultipleObjects(3, events, FALSE, INFINITE) != WAIT_OBJECT_0 + 2) return;
        }
        while (TransportClock::now() < deadline) _mm_pause();
    }

    void send(std::stop_token stop);

    struct CloseHandleDeleter { void operator()(void* p) const { CloseHandle(p); } };
    using Handle = std::unique_ptr<void, CloseHandleDeleter>;
    UdpEndpoint udp;
    GsoBatchWriter writer;
    PacketProtection protection;
    PmtuProber pmtu;
    const UdpSenderCallbacks callbacks;
    const std::uint32_t maxFrameBytes;
    wchar_t traceValue[2]{};
    const bool trace;
    Handle frameReady{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    Handle nackUrgent{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    Handle timer{CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)};
    mutable std::mutex queueMutex;
    std::mutex protectionMutex;
    mutable std::mutex deliveryMutex;
    DeliveryTracker delivery;
    std::deque<TransportFrame> frames;
    std::optional<std::uint8_t> activeFrameFlags;
    std::uint32_t activeFrameId = 0;
    double wireFactor() const;
    std::size_t frameWireBytes(std::size_t payloadBytes) const;
    std::deque<NackPayload> nacks;
    std::atomic<std::uint64_t> recoveryEpoch{};
    std::atomic<std::uint32_t> confirmedFrameId{0};
    bool needKeyframe = false;
    std::atomic<std::uint16_t> mtu{minSafeMtu};
    std::atomic<bool> ready{}, encrypted{true};
    std::atomic<double> bps{12'000'000};
    std::atomic<unsigned> fec{10 << 8};
    std::atomic<std::uint64_t> burstExcess{};
    std::atomic<std::uint64_t> queuedBytes{}, activeBytes{}, wireBytes{}, retx{}, fallbacks{};
    std::atomic<int> error{};
    std::atomic<std::chrono::microseconds> rtt{};
    std::optional<std::pair<LossRecoverPayload, TransportTime>> lastLoss;
    std::jthread recvThread, sendThread;
};

}
