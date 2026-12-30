module;
#include <winsock2.h>
#include <windows.h>

module kivovik.stream_transport;

import kivovik.transport;
import :assembly;
import :decode_queue;
import :loss_recovery;
import :receive_feedback;
import std;

namespace kivovik::stream {
using namespace std::chrono_literals;

struct UdpReceiver::Impl {
    static constexpr std::size_t reorderWindow = 16;

    Impl(const UdpTransportConfig& config, std::function<void()> notify)
        : udp({config.localAddress, UdpReceiveMode::EventDriven}), protection(config.keys.videoC2H, config.keys.videoH2C),
          pmtu(PmtuRole::Controller, udp.ipv6(), protection), frameReady(std::move(notify)),
          maxFrame(config.maxFrameBytes)
    {
        if (!maxFrame || maxFrame > 4 * 1024 * 1024)
            throw std::runtime_error("Could not initialize video UDP receiver");
    }

    ~Impl()
    {
        if (thread.joinable()) {
            thread.request_stop();
            udp.wake();
            thread.join();
        }
    }

    void send(PacketType type, std::span<const std::byte> payload, TransportTime now = TransportClock::now())
    {
        std::array<std::byte, maxProbeMtu> bytes;
        const auto count = protection.seal({.type = type, .sendTsUs = timestampUs(now)}, payload, bytes);
        if (!count) throw std::runtime_error("Could not protect video feedback");
        if (const auto result = udp.send(std::span(bytes).first(count))) error = result;
    }

    void report(TransportTime now)
    {
        std::array<std::byte, maxProbeMtu> buffer;
        const auto report = feedback.take(now, static_cast<std::uint32_t>(repaired), lastCompleted);
        settledPackets = feedback.settledPackets();
        lostPackets = feedback.losses();
        const auto bytes = writeFeedback(report, buffer);
        if (bytes) {
            send(PacketType::Feedback, std::span(buffer).first(bytes));
            ++feedbacks;
        }
    }

    void receive(std::span<const std::byte> packet, TransportTime at)
    {
        const auto header = readPacketHeader(packet);
        if (!header) {
            ++authFailures;
            return;
        }
        if (header->type == PacketType::PmtuProbe || header->type == PacketType::PmtuAck) {
            std::array<std::byte, maxProbeMtu> reply;
            const auto bytes = pmtu.onDatagram(at, packet, reply);
            if (bytes) udp.send(std::span(reply).first(bytes));
            const bool advanced = pmtu.currentMtu() != mtu || (pmtu.videoReady() && !ready);
            if (bytes || advanced) feedback.control(header->packetSeq);
            if (advanced) {
                if (probeSent != TransportTime{} && at >= probeSent)
                    rttUs = std::chrono::duration_cast<std::chrono::microseconds>(at - probeSent).count();
                mtu = pmtu.currentMtu();
                ready = pmtu.videoReady();
            }
            return;
        }
        std::array<std::byte, maxProbeMtu> clear;
        const auto opened = protection.open(packet, clear);
        if (!opened) {
            ++authFailures;
            return;
        }
        if (header->type != PacketType::Data && header->type != PacketType::Fec && header->type != PacketType::Retx) return;
        ++packets;
        const auto wire = static_cast<unsigned>(packet.size()) + (udp.ipv6() ? 48 : 28);
        wireBytes += wire;
        feedback.record(*opened, at, wire);
        if (FrameAssembly::valid(*header, opened->payload.size(), maxFrame, udp.ipv6())
            && (!waitingKeyframe || (header->flags & keyframeFlag))
            && wrappedDifference(header->frameId, expectedFrame) >= 0) {
            // A missing frame must still be able to enter a full reorder window on retransmission.
            const auto limit = reorderWindow + (header->frameId == expectedFrame ? 2u
                : (header->flags & keyframeFlag) ? 1u + frames.contains(expectedFrame) : 0u);
            if (frames.size() < limit || frames.contains(header->frameId)) {
                auto [it, inserted] = frames.try_emplace(header->frameId, *header, at);
                repaired += it->second.insert(*opened, at);
                if (!it->second.missing) advance(TransportClock::now());
            }
        }
        if (feedback.due(at)) {
            advance(TransportClock::now());
            report(TransportClock::now());
        }
    }

    void lose(std::uint32_t frame, TransportTime now, bool decoderReset = false)
    {
        ++lostFrames;
        absent.reset();
        if (auto it = frames.find(frame); it != frames.end()) {
            missingShards += it->second.missing;
            frames.erase(it);
        }
        waitingKeyframe = true;
        std::erase_if(frames, [](const auto& entry) { return !entry.second.keyframe(); });
        requireIdr |= decoderReset || lastCompleted == 0;
        lossRecovery.request(requireIdr ? 0 : lastCompleted, frame, now);
    }

    void sendNack(const NackPayload& nack)
    {
        std::array<std::byte, 64> buffer;
        const auto size = writeNack(nack, buffer);
        send(PacketType::Nack, std::span(buffer).first(size));
        ++nacks;
    }

    static std::chrono::microseconds recoveryQuiet(const FrameAssembly& frame, std::chrono::microseconds rtt)
    {
        const auto pace = frame.shardPace();
        const auto paced = pace > 0us ? std::min(4 * pace, std::chrono::microseconds(600ms)) : 0us;
        return std::max({4 * rtt, std::chrono::microseconds(250ms), paced});
    }

    static std::chrono::microseconds recoveryRecent(const FrameAssembly& frame, std::chrono::microseconds rtt)
    {
        const auto pace = frame.shardPace();
        const auto paced = pace > 0us ? std::min(3 * pace, std::chrono::microseconds(450ms)) : 0us;
        return std::max({2 * rtt, std::chrono::microseconds(120ms), paced});
    }

    static std::chrono::microseconds recoveryMaxAge(const FrameAssembly& frame, std::chrono::microseconds rtt)
    {
        const auto pace = frame.shardPace();
        const auto paced = pace > 0us
            ? std::min(pace * frame.dataShards() + 4 * rtt, std::chrono::microseconds(4s)) : 0us;
        return std::max({10 * rtt, std::chrono::microseconds(2s), paced});
    }

    void advance(TransportTime now)
    {
        const auto rtt = std::chrono::microseconds(rttUs.load());
        while (!decode.full()) {
            auto current = frames.find(expectedFrame);
            if (waitingKeyframe || current == frames.end() || current->second.missing) {
                auto candidate = frames.end();
                bool laterRecoveryArrived = false;
                for (auto it = frames.begin(); it != frames.end(); ++it) {
                    auto& [id, frame] = *it;
                    if (!frame.keyframe() || (!waitingKeyframe && wrappedDifference(id, expectedFrame) <= 0)) continue;
                    if (!frame.missing) {
                        if (candidate == frames.end() || (waitingKeyframe ? wrappedDifference(id, candidate->first) < 0
                                                                          : wrappedDifference(id, candidate->first) > 0))
                            candidate = it;
                    } else if (!waitingKeyframe && now - frame.last < recoveryQuiet(frame, rtt)
                               && now - frame.first < recoveryMaxAge(frame, rtt)) {
                        laterRecoveryArrived = true;
                        if (auto nack = LossRecovery::takeNack(id, frame, now, false, rtt)) sendNack(*nack);
                    }
                }
                if (candidate != frames.end()) {
                    absent.reset();
                    if (!waitingKeyframe) {
                        // Frame zero is reserved when the sequence wraps.
                        lostFrames += wrappedDifference(candidate->first, expectedFrame) - (candidate->first < expectedFrame);
                    }
                    expectedFrame = candidate->first;
                    std::erase_if(frames, [&](const auto& entry) {
                        if (wrappedDifference(entry.first, expectedFrame) >= 0) return false;
                        if (!waitingKeyframe) missingShards += entry.second.missing;
                        return true;
                    });
                    current = candidate;
                } else if (laterRecoveryArrived) {
                    absent.reset();
                    break;
                } else if (waitingKeyframe) {
                    absent.reset();
                    std::optional<std::uint32_t> abandoned;
                    std::optional<std::uint32_t> oldestLive;
                    for (auto& [id, frame] : frames) {
                        if (now - frame.last >= recoveryQuiet(frame, rtt)
                            || now - frame.first >= recoveryMaxAge(frame, rtt)) {
                            if (!abandoned || wrappedDifference(id, *abandoned) > 0) abandoned = id;
                        } else {
                            if (!oldestLive || wrappedDifference(id, *oldestLive) < 0) oldestLive = id;
                            if (auto nack = LossRecovery::takeNack(id, frame, now, false, rtt)) sendNack(*nack);
                        }
                    }
                    if (abandoned && (!oldestLive || wrappedDifference(*oldestLive, *abandoned) > 0)) {
                        const auto id = *abandoned;
                        std::erase_if(frames, [&](const auto& entry) {
                            if (wrappedDifference(entry.first, id) > 0) return false;
                            ++lostFrames;
                            missingShards += entry.second.missing;
                            return true;
                        });
                        expectedFrame = id + 1;
                        if (!expectedFrame) ++expectedFrame;
                        lossRecovery.request(requireIdr ? 0 : lastCompleted, id, now);
                    }
                    break;
                }
            }
            if (current != frames.end() && !current->second.missing) {
                if (auto frame = current->second.take(maxFrame)) {
                    if (waitingKeyframe && !(requireIdr ? frame->isIdr() : frame->isRecovery())) {
                        frames.erase(current);
                        continue;
                    }
                    waitingKeyframe = requireIdr = false;
                    absent.reset();
                    lastCompleted = expectedFrame++;
                    if (!expectedFrame) ++expectedFrame;
                    frames.erase(current);
                    decode.push(std::move(*frame));
                    if (frameReady) frameReady();
                    continue;
                }
                lose(expectedFrame, now);
                break;
            }
            auto laterAt = TransportTime::max();
            bool laterComplete = false;
            for (const auto& [id, frame] : frames) {
                if (wrappedDifference(id, expectedFrame) <= 0) continue;
                laterAt = std::min(laterAt, frame.first);
                laterComplete |= !frame.missing;
            }
            if (current == frames.end()) {
                // A control hint is evidence only for an absent frame inside the reorder window.
                // Never jump the decode sequence or restart the timeout on repeated hints.
                if (laterAt == TransportTime::max()) {
                    auto tail = announcedTail.load();
                    const auto distance = wrappedDifference(tail, expectedFrame);
                    if (!tail || distance < 0 || std::cmp_greater(distance, reorderWindow)) {
                        if (tail) announcedTail.compare_exchange_strong(tail, 0);
                        absent.reset();
                        break;
                    }
                    laterAt = absent.frameId == expectedFrame ? absent.laterAt : now;
                }
                if (absent.frameId != expectedFrame)
                    absent = {expectedFrame, laterAt, laterAt, {}, 0};
                else
                    laterAt = absent.laterAt = std::min(absent.laterAt, laterAt);
                if (rtt >= 150ms) {
                    if (laterComplete || now - laterAt >= 120ms) lose(expectedFrame, now);
                    break;
                }
                const auto abandonAfter = std::max(rtt * 5 / 2 + 15ms, std::chrono::microseconds(70ms));
                if (now - laterAt >= abandonAfter) {
                    lose(expectedFrame, now);
                    break;
                }
                const auto retryInterval = std::max(rtt + 4ms, std::chrono::microseconds(15ms));
                if (absent.nackRounds < 2 && now - absent.firstSeen >= 2ms
                    && (absent.nackRounds == 0 || now - absent.lastNack >= retryInterval)) {
                    sendNack({expectedFrame, {0}});
                    absent.lastNack = now;
                    ++absent.nackRounds;
                }
                break;
            }
            absent.reset();
            auto& frame = current->second;
            if (LossRecovery::shouldAbandon(frame, now, laterAt, laterComplete, rtt)) {
                lose(expectedFrame, now);
                break;
            }
            if (auto nack = LossRecovery::takeNack(expectedFrame, frame, now, laterAt != TransportTime::max(), rtt))
                sendNack(*nack);
            break;
        }
    }

    void run(std::stop_token stop)
    {
        SetThreadDescription(GetCurrentThread(), L"NetRecvThread");
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        struct Datagram { std::array<std::byte, maxProbeMtu> bytes; TransportTime at; int size; };
        std::vector<Datagram> batch(1024);
        std::array<std::byte, maxProbeMtu> probe;
        while (!stop.stop_requested()) {
            const auto now = TransportClock::now();
            const auto size = pmtu.poll(now, std::chrono::ceil<std::chrono::milliseconds>(
                std::chrono::microseconds(rttUs.load())), probe);
            if (size) {
                probeSent = now;
                if (udp.send(std::span(probe).first(size)) == WSAEMSGSIZE) pmtu.onProbeTooBig(now);
            }
            std::size_t count = 0;
            for (auto attempts = batch.size(); attempts > 0; --attempts) {
                auto& entry = batch[count];
                entry.size = udp.read(entry.bytes, entry.at);
                if (entry.size == -WSAEWOULDBLOCK) break;
                if (entry.size > 0) ++count;
                else if (entry.size < 0 && entry.size != -WSAEMSGSIZE) break;
            }
            for (const auto& entry : std::span(batch).first(count))
                receive(std::span(entry.bytes).first(entry.size), entry.at);
            const auto after = TransportClock::now();
            if (const auto requested = requestedLoss.exchange(0); requested) lose(requested, after, true);
            advance(after);
            const auto current = frames.find(expectedFrame);
            progress = current != frames.end() && current->second.missing ? current->second.progress() : 0;
            if (feedback.due(after)) report(after);
            const auto rtt = std::chrono::microseconds(rttUs.load());
            const bool receivingRecovery = waitingKeyframe && !lossRecovery.hasPendingCopy() && std::ranges::any_of(frames, [&](const auto& entry) {
                return entry.second.missing && after - entry.second.last < recoveryRecent(entry.second, rtt);
            });
            if (auto loss = receivingRecovery ? std::nullopt : lossRecovery.takeDue(after, rtt, waitingKeyframe)) {
                std::array<std::byte, 8> bytes;
                const auto size = writeLossRecover(*loss, bytes);
                send(PacketType::LossRecover, std::span(bytes).first(size), after);
                ++lossRequests;
            }
            if (count < batch.size()) {
                const auto now = TransportClock::now();
                const auto wake = std::min({now + (frames.empty() || decode.full() ? 10ms : 1ms), feedback.deadline(),
                                            receivingRecovery ? TransportTime::max() : lossRecovery.deadline(waitingKeyframe),
                                            waitingKeyframe || decode.full() ? TransportTime::max() : absent.deadline(rtt)});
                udp.waitUntil(wake);
            }
        }
    }

    UdpEndpoint udp;
    PacketProtection protection;
    PmtuProber pmtu;
    std::function<void()> frameReady;
    std::uint32_t maxFrame;
    std::atomic<std::uint16_t> mtu{minSafeMtu};
    std::atomic<bool> ready{};
    std::atomic<std::uint64_t> packets{}, wireBytes{}, authFailures{}, repaired{}, lostFrames{};
    std::atomic<std::uint64_t> missingShards{}, nacks{}, lossRequests{}, feedbacks{};
    std::atomic<std::uint64_t> settledPackets{}, lostPackets{}, progress{};
    std::atomic<std::int64_t> rttUs{};
    std::atomic<int> error{};
    std::atomic<std::uint32_t> requestedLoss{};
    std::atomic<std::uint32_t> announcedTail{};
    DecodeQueue decode;
    std::unordered_map<std::uint32_t, FrameAssembly> frames;
    ReceiveFeedback feedback;
    TransportTime probeSent{};
    struct AbsentFrame {
        std::uint32_t frameId = 0;
        TransportTime firstSeen{};
        TransportTime laterAt{};
        TransportTime lastNack{};
        unsigned nackRounds = 0;

        void reset() { *this = {}; }

        TransportTime deadline(std::chrono::microseconds rtt) const
        {
            if (!frameId || rtt >= 150ms) return TransportTime::max();
            auto due = laterAt + std::max(rtt * 5 / 2 + 15ms, std::chrono::microseconds(70ms));
            if (nackRounds == 0)
                due = std::min(due, firstSeen + 2ms);
            else if (nackRounds == 1)
                due = std::min(due, lastNack + std::max(rtt + 4ms, std::chrono::microseconds(15ms)));
            return due;
        }
    };
    LossRecovery lossRecovery;
    AbsentFrame absent;
    std::uint32_t lastCompleted{}, expectedFrame = 1;
    bool waitingKeyframe = false;
    bool requireIdr = false;
    std::jthread thread;
};

UdpReceiver::UdpReceiver(const UdpTransportConfig& config, std::function<void()> frameReady)
    : impl_(std::make_unique<Impl>(config, std::move(frameReady))) {}
UdpReceiver::~UdpReceiver() = default;

bool UdpReceiver::start(const UdpPeer& peer)
{
    auto& r = *impl_;
    if (r.thread.joinable() || !r.udp.setPeer(peer)) return false;
    try {
        r.thread = std::jthread([state = &r](std::stop_token stop) {
            try { state->run(stop); } catch (const std::runtime_error&) { state->error = WSAEFAULT; }
        });
    } catch (const std::system_error&) {
        return false;
    }
    return true;
}

std::uint16_t UdpReceiver::localPort() const { return impl_->udp.localPort(); }
bool UdpReceiver::videoReady() const { return impl_->ready.load(); }
std::uint16_t UdpReceiver::mtu() const { return impl_->mtu.load(); }

UdpReceiverStats UdpReceiver::stats() const
{
    const auto& r = *impl_;
    const auto progress = r.progress.load();
    return {r.packets.load(), r.wireBytes.load(), r.authFailures.load(), r.repaired.load(),
            r.lostFrames.load(), r.missingShards.load(), r.nacks.load(), r.lossRequests.load(),
            r.feedbacks.load(), r.settledPackets.load(), r.lostPackets.load(),
            static_cast<std::uint32_t>(progress), static_cast<std::uint32_t>(progress >> 32), std::chrono::microseconds(r.rttUs.load()), r.error.load()};
}

std::optional<TransportFrame> UdpReceiver::takeFrame()
{
    auto result = impl_->decode.pop();
    if (result) impl_->udp.wake();
    return result;
}

void UdpReceiver::noteVideoTail(std::uint32_t frameId)
{
    if (!frameId) return;
    impl_->announcedTail = frameId;
    impl_->udp.wake();
}

void UdpReceiver::requestRecovery(std::uint32_t frame)
{
    impl_->requestedLoss = std::max(1u, frame);
    impl_->udp.wake();
}

void UdpReceiver::updateRtt(std::chrono::microseconds rtt)
{
    if (rtt <= 0us || rtt > 5s) return;
    const auto sample = rtt.count();
    const auto current = impl_->rttUs.load(std::memory_order_relaxed);
    impl_->rttUs.store(current > 0 ? (current + sample) / 2 : sample, std::memory_order_relaxed);
}
}
