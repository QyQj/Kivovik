module;
#include <winsock2.h>
#include <windows.h>
#include <intrin.h>

module kivovik.stream_transport;

import :send_state;
import :batch_writer;
import kivovik.transport;
import :packetizer;
import :sent_ring;
import std;

namespace kivovik::stream {
using namespace std::chrono_literals;

void TransportSendThread::send(std::stop_token stop)
{
    SetThreadDescription(GetCurrentThread(), L"TransportSendThread");
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    std::optional<SentPacketRing> ring{std::in_place};
    std::optional<FramePacketizer> frame;
    unsigned activeFrameFps = 30;
    std::deque<MediaShard> urgent;
    auto timestamp = TransportClock::now();
    auto nextProbe = timestamp, quantumEnd = timestamp;
    double tokens = 0, nominalTokens = 0, burstPeak = 0;
    std::size_t burstLeft = 0;
    std::size_t inQuantum = 0;
    std::uint64_t epoch = 0;
    std::optional<MediaShard> next;
    std::optional<std::chrono::duration<double>> queuedLimit;
    const auto ipOverhead = udp.ipv6() ? 48u : 28u;
    const auto finishFrame = [&] {
        const std::scoped_lock lock(queueMutex);
        activeFrameFlags.reset();
        activeFrameId = 0;
        frame.reset();
        activeBytes = 0;
        burstLeft = 0;
        tokens = nominalTokens;
    };
    while (!stop.stop_requested()) {
        const auto now = TransportClock::now();
        if (now >= nextProbe) {
            probe(now);
            nextProbe = now + 10ms;
        }
        if (now >= quantumEnd) {
            quantumEnd = now + 500us;
            inQuantum = 0;
        }
        const auto rate = bps.load();
        {
            std::unique_lock lock(queueMutex);
            if (epoch != recoveryEpoch.load()) {
                frame.reset();
                next.reset();
                queuedLimit.reset();
                activeFrameId = 0;
                activeBytes = 0;
                burstLeft = 0;
                tokens = nominalTokens;
                urgent.clear();
                ring.emplace();
                epoch = recoveryEpoch.load();
            }
            const bool sendingRecovery = activeFrameFlags && (*activeFrameFlags & (idrCodecFlag | ltrRecoveryCodecFlag));
            bool discard = false;
            bool expiredIdr = false;
            bool expiredRecovery = false;
            if (!sendingRecovery && !frames.empty()) {
                const auto& queued = frames.front();
                auto limit = std::chrono::duration<double>(200ms);
                if (queued.isRecovery()) {
                    const auto txTime = std::chrono::duration<double>(frameWireBytes(queued.bytes.size()) * 8.0 / rate);
                    limit = std::clamp(txTime + std::chrono::duration<double>(250ms), limit, std::chrono::duration<double>(2s));
                }
                if (!queuedLimit && frame && !queued.isRecovery()) {
                    const auto remaining = std::chrono::duration<double>(frameWireBytes(activeBytes.load()) * 8.0 / rate);
                    queuedLimit = std::clamp(remaining + std::chrono::duration<double>(150ms),
                        limit, std::chrono::duration<double>(600ms));
                }
                discard = now - queued.firstPacket > queuedLimit.value_or(limit);
                expiredRecovery = discard && queued.isRecovery();
                expiredIdr = discard && queued.isIdr();
            }
            if (!sendingRecovery && frame && !discard) {
                const double msPerByte = 8000.0 * wireFactor() / rate;
                const double remainingMs = activeBytes.load() * msPerByte;
                const double queuedMs = queuedBytes.load() * msPerByte;
                const double periodMs = 1000.0 / std::max(1u, activeFrameFps);
                if (remainingMs > 60.0)
                    discard = frames.empty() ? remainingMs > 600.0
                        : remainingMs > std::max(2 * periodMs, 100.0)
                            || remainingMs + queuedMs > std::max(3 * periodMs, 120.0);
            }
            if (discard) {
                // A usable recovery already in the queue can replace the old frame immediately.
                const auto begin = expiredRecovery ? std::next(frames.begin()) : frames.begin();
                const auto recovery = std::find_if(begin, frames.end(), [&](const TransportFrame& queued) {
                    return expiredIdr ? queued.isIdr() : queued.isRecovery();
                });
                if (recovery != frames.end()) {
                    for (auto it = frames.begin(); it != recovery; ++it)
                        queuedBytes -= it->bytes.size() + frameHeaderBytes;
                    frames.erase(frames.begin(), recovery);
                    activeFrameFlags.reset();
                    activeFrameId = 0;
                    nacks.clear();
                    ++recoveryEpoch;
                } else {
                    const LossRecoverPayload drop{.lastCompletedFrame = expiredIdr ? 0u : confirmedFrameId.load(),
                        .lostFrameId = frame ? activeFrameId : frames.front().frameId};
                    recover(drop, {}, epoch, std::move(lock));
                }
                continue;
            }
            for (const auto& request : nacks) {
                for (const auto index : request.missingShards) {
                    if (urgent.size() >= 64) break;
                    if (const auto* sent = ring->find(request.frameId, index)) {
                        urgent.push_back(*sent);
                        urgent.back().header.type = PacketType::Retx;
                    }
                }
            }
            nacks.clear();
            if (ready && !frame && !frames.empty()) {
                auto value = std::move(frames.front());
                frames.pop_front();
                queuedLimit.reset();
                const auto bytes = value.bytes.size() + frameHeaderBytes;
                queuedBytes -= bytes;
                activeBytes = bytes;
                const auto kAndM = fec.load();
                const auto stride = shardStrideForMtu(mtu, udp.ipv6());
                burstLeft = value.burst.burstCapBytes;
                burstPeak = value.burst.peakBps;
                activeFrameId = value.frameId;
                activeFrameFps = value.header.fps ? value.header.fps : 30;
                activeFrameFlags = value.header.codecFlags;
                frame.emplace(std::move(value), stride, kAndM >> 8, kAndM & 255);
            }
        }
        const auto peak = burstLeft > 0 ? std::max(rate, burstPeak) : rate;
        const auto cap = std::max(4.0 * mtu, std::min(32.0 * 1024, rate * 0.010 / 8));
        const auto elapsed = std::chrono::duration<double>(now - timestamp).count();
        nominalTokens = std::min(cap, nominalTokens + elapsed * rate / 8);
        tokens = std::min(cap, tokens + elapsed * peak / 8);
        if (!frame && urgent.empty() && !next) tokens = nominalTokens = cap;
        timestamp = now;
        auto deadline = nextProbe;
        if (inQuantum == GsoBatchWriter::maxPackets) {
            wait(std::min(deadline, quantumEnd));
            continue;
        }

        std::array<MediaShard, GsoBatchWriter::maxPackets> sent;
        std::size_t count = 0;
        std::array<DeliveryTracker::Packet, GsoBatchWriter::maxPackets> packets;
        std::uint64_t batchWireBytes = 0, batchExcess = 0;
        std::size_t segment = 0;
        while (inQuantum < GsoBatchWriter::maxPackets && epoch == recoveryEpoch.load()) {
            // Repair traffic may interrupt a frame that is waiting for pacing credit.
            auto* shard = urgent.empty() ? nullptr : &urgent.front();
            if (!shard) {
                if (!next && frame && !frame->done()) next = frame->take();
                if (!next) break;
                shard = &*next;
            }
            const auto strideBytes = shard->header.shardStride + packetOverheadBytes;
            if (count && strideBytes != segment) break;
            const auto wire = shard->payload.size() + packetOverheadBytes + ipOverhead;
            const bool burst = peak > rate && wire <= burstLeft;
            if (!burst) {
                tokens = nominalTokens;
                burstLeft = 0;
            }
            if (tokens < wire) {
                const auto delay = std::chrono::ceil<std::chrono::microseconds>(
                    std::chrono::duration<double>((wire - tokens) * 8 / (burst ? peak : rate)));
                deadline = std::min(deadline, now + delay);
                break;
            }
            if (!count) {
                segment = strideBytes;
                writer.begin(segment);
            }
            auto header = shard->header;
            if (encrypted) header.flags |= encryptedFlag;
            header.sendTsUs = timestampUs(TransportClock::now());
            const auto buffer = writer.nextBuffer();
            std::size_t written;
            {
                const std::scoped_lock lock(protectionMutex);
                written = protection.seal(header, shard->payload, buffer);
            }
            if (!written) throw std::runtime_error("Could not protect video shard");
            const auto seq = readPacketHeader(buffer.first(written)).value().packetSeq;
            packets[count] = {seq, header.frameId, header.sendTsUs, static_cast<std::uint32_t>(wire), burst};
            tokens -= wire;
            if (burst) {
                burstLeft -= wire;
                batchExcess += static_cast<std::uint64_t>(std::max(0.0, wire - nominalTokens));
            }
            nominalTokens = std::max(0.0, nominalTokens - wire);
            batchWireBytes += wire;
            ++inQuantum;
            if (trace) std::clog << "video tx " << header.frameId << ' ' << header.shardIndex << ' ' << written << '\n';
            sent[count++] = std::move(*shard);
            if (urgent.empty()) next.reset();
            else urgent.pop_front();
            if (writer.append(written)) break;
        }

        if (count) {
            if (epoch != recoveryEpoch.load()) continue;
            int result;
            {
                const std::scoped_lock lock(deliveryMutex);
                const auto sentAt = TransportClock::now();
                result = writer.flush();
                if (!result) delivery.sent(sentAt, std::span(packets).first(count), batchWireBytes);
            }
            if (!result) {
                burstExcess += batchExcess;
                wireBytes += batchWireBytes;
                for (const auto& shard : std::span(sent).first(count)) {
                    if (shard.header.type == PacketType::Retx) ++retx;
                    else if (shard.header.type == PacketType::Data) {
                        ring->add(shard);
                        activeBytes -= shard.payload.size();
                    }
                }
            } else {
                error = result;
                if (result == WSAEMSGSIZE) {
                    {
                        const std::scoped_lock lock(protectionMutex);
                        pmtu.onSendTooBig(TransportClock::now());
                        mtu = pmtu.currentMtu();
                    }
                    ++fallbacks;
                }
                recover({.lostFrameId = sent[0].header.frameId}, {}, epoch);
            }
            if (frame && frame->done() && !next) finishFrame();
            continue;
        }
        if (frame && frame->done() && !next) {
            finishFrame();
            continue;
        }
        wait(deadline);
    }
}

UdpGsoSender::UdpGsoSender(const UdpTransportConfig& config, const UdpPeer& peer, UdpSenderCallbacks callbacks)
    : impl_(std::make_unique<TransportSendThread>(config, peer, std::move(callbacks))) {}
UdpGsoSender::~UdpGsoSender() = default;
std::uint16_t UdpGsoSender::localPort() const { return impl_->udp.localPort(); }
bool UdpGsoSender::videoReady() const { return impl_->ready.load(); }
std::uint16_t UdpGsoSender::mtu() const { return impl_->mtu.load(); }

UdpSenderStats UdpGsoSender::stats() const
{
    const auto& s = *impl_;
    return {s.wireBytes.load(), s.writer.batches.load(), s.writer.segments.load(),
            s.writer.shortTailBatches.load(), s.writer.fallbacks.load(), s.retx.load(),
            s.fallbacks.load(), s.error.load(), s.writer.enabled.load()};
}

bool UdpGsoSender::enqueue(TransportFrame frame)
{
    auto& s = *impl_;
    const auto size = frame.bytes.size();
    if (!frame.frameId || size > s.maxFrameBytes) return false;
    const std::scoped_lock lock(s.queueMutex);
    if (s.frames.size() == 2 || (s.needKeyframe && !frame.isRecovery())) return false;
    s.needKeyframe = false;
    frame.firstPacket = TransportClock::now();
    s.frames.push_back(std::move(frame));
    s.queuedBytes += size + frameHeaderBytes;
    SetEvent(s.frameReady.get());
    return true;
}

bool UdpGsoSender::hasSpace() const
{
    const std::scoped_lock lock(impl_->queueMutex);
    return impl_->frames.size() < 2;
}

double TransportSendThread::wireFactor() const
{
    const auto kAndM = fec.load();
    const auto pathMtu = mtu.load();
    return double(pathMtu) / shardStrideForMtu(pathMtu, udp.ipv6()) * (1.0 + double(kAndM & 255) / (kAndM >> 8));
}

double UdpGsoSender::pendingMs() const
{
    const auto& s = *impl_;
    return (s.queuedBytes.load() + s.activeBytes.load()) * 8000.0 * s.wireFactor() / s.bps.load();
}

void UdpGsoSender::setPacingRate(double rate) { impl_->bps = std::max(rate, 1.0); }

std::size_t UdpGsoSender::frameWireBytes(std::size_t payloadBytes) const
{
    return impl_->frameWireBytes(payloadBytes);
}

std::size_t TransportSendThread::frameWireBytes(std::size_t payloadBytes) const
{
    const auto kAndM = fec.load();
    const auto pathMtu = mtu.load();
    const auto stride = shardStrideForMtu(pathMtu, udp.ipv6());
    const auto data = payloadBytes + frameHeaderBytes;
    const auto shards = (data + stride - 1) / stride;
    const auto k = kAndM >> 8;
    return data + shards * (pathMtu - stride) + ((shards + k - 1) / k) * (kAndM & 255) * pathMtu;
}

congestion::Traffic UdpGsoSender::traffic(double currentBps) const
{
    const std::scoped_lock lock(impl_->deliveryMutex);
    return impl_->delivery.activity(TransportClock::now(), pendingMs(), currentBps);
}

std::uint64_t UdpGsoSender::takeBurstExcess() { return impl_->burstExcess.exchange(0); }

void UdpGsoSender::setFec(int k, int m)
{
    if (k >= 1 && k <= 16 && m >= 0 && m <= 15)
        impl_->fec = static_cast<unsigned>((k << 8) | m);
}

void UdpGsoSender::setEncrypted(bool encrypted) { impl_->encrypted = encrypted; }
void UdpGsoSender::discardForRecovery() { impl_->recover({}); }
}
