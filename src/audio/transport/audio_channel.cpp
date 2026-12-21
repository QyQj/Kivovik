module kivovik.audio_transport;

import :playout;
import :packetizer;
import :report_codec;
import :wire_stats;
import :drift_controller;
import kivovik.audio;
import kivovik.transport;
import std;

namespace kivovik::audio {
using namespace std::chrono_literals;
using namespace kivovik::stream;

namespace {
constexpr std::byte hello{1}, ready{2}, confirm{3};
constexpr auto timeout = 1500ms;

// Two endpoints and one replacement each. A blocked device keeps its slot
// until its network worker has joined it, without queuing obsolete starts.
std::mutex workerMutex;
std::array<std::future<void>, 4> workers;

void startWorker(auto run)
{
    std::scoped_lock lock(workerMutex);
    for (auto& slot : workers) {
        if (slot.valid() && slot.wait_for(0s) != std::future_status::ready) continue;
        std::promise<void> finished;
        slot = finished.get_future();
        std::thread([run = std::move(run), finished = std::move(finished)]() mutable {
            run();
            finished.set_value_at_thread_exit();
        }).detach();
        return;
    }
    throw std::runtime_error("Previous audio devices are still closing");
}

bool isFeedback(const PacketHeader& h)
{
    return h.type == PacketType::Feedback && h.flags == encryptedFlag && h.fecK == 1 && !h.fecM
        && !h.shardStride && !h.shardIndex && !h.dataShards && !h.frameId;
}

bool isSignal(const OpenedPacket& packet, std::byte code)
{
    return isFeedback(packet.header) && packet.payload.size() == 1 && packet.payload.front() == code;
}
}

bool waitForAudioWorkers(std::chrono::milliseconds timeout)
{
    const auto deadline = TransportClock::now() + timeout;
    std::scoped_lock lock(workerMutex);
    for (auto& slot : workers)
        if (slot.valid() && slot.wait_until(deadline) != std::future_status::ready) return false;
    return true;
}

struct Channel::Impl {
    UdpEndpoint endpoint;
    std::optional<PacketProtection> protection;
    std::atomic<LinkState> state{LinkState::opening};
    std::mutex captureMutex;
    Quality quality{Quality::standard};
    bool adaptive{};
    WireStats stats;
    std::atomic<unsigned> requestedParity{};
    std::atomic<int> bufferTargetMs{30};
    // One 250 ms loopback correction plus the current device period may arrive together.
    std::array<Frame, 64> captureQueue;
    std::size_t head{}, queued{};
    std::optional<Playout> playout;
    std::stop_source stop;
    std::jthread device;

    explicit Impl(std::string address)
        : endpoint({std::move(address), UdpReceiveMode::EventDriven, 64 * 1024}) {}

    void fail(LinkState reason)
    {
        if (stop.request_stop()) state = reason;
        endpoint.wake();
    }

    void openDevice(bool sender, Devices devices, unsigned codecDelay = 0)
    {
        if (!sender) playout.emplace(quality, adaptive, endpoint.ipv6());
        device = std::jthread([this, sender, codecDelay, devices = std::move(devices)] {
            const auto token = stop.get_token();
            if (token.stop_requested()) return;
            try {
                if (sender) {
                    devices.capture(token, [&](const Frame& frame) {
                        if (token.stop_requested()) return;
                        // The matching sound occurs later in the decoded PCM timeline.
                        stats.observe(frame.deviceTime, frame.firstSample + codecDelay, frame.rawDeviceTime);
                        {
                            std::lock_guard lock(captureMutex);
                            if (queued == captureQueue.size()) {
                                // Do not send stale PCM after a local stall.
                                head = (head + 1) % captureQueue.size();
                                --queued;
                            }
                            captureQueue[(head + queued++) % captureQueue.size()] = frame;
                        }
                        endpoint.wake();
                    });
                } else {
                    DriftController drift;
                    devices.render(token, [&](Frame& frame) {
                        if (token.stop_requested()) return false;
                        const auto at = frame.deviceTime;
                        const auto result = playout->take(frame);
                        if (result == Playout::Result::waiting) {
                            const auto report = playout->report();
                            if (report.underruns) drift.rebuffer();
                            stats.playback({}, 0, 0, 0, false, report);
                        } else {
                            const auto pending = std::chrono::duration<double, std::milli>(at - TransportClock::now()).count();
                            const auto queued = playout->queuedSamples(frame.firstSample) / 48.;
                            const auto depth = queued + std::clamp(pending, 0., 100.);
                            frame.correctionPpm = at == TransportTime{} ? 0 : drift.update(depth, bufferTargetMs.load());
                            // Ignore the residual noise of decoded silence below -60 dBFS.
                            const bool audible = std::ranges::any_of(frame.samples, [](float sample) {
                                return std::abs(sample) >= .001f;
                            });
                            stats.playback(at, frame.firstSample, int(std::lround(depth)), frame.correctionPpm,
                                           audible, playout->report());
                        }
                        return true;
                    });
                }
                if (!token.stop_requested()) fail(LinkState::deviceError);
            } catch (const DeviceChanged&) {
                fail(LinkState::deviceChanged);
            } catch (const std::exception&) {
                fail(LinkState::deviceError);
            }
        });
    }

    void send(PacketHeader header, std::span<const std::byte> bytes)
    {
        std::array<std::byte, packetOverheadBytes + maxPacketBytes> datagram;
        header.flags = encryptedFlag;
        header.sendTsUs = timestampUs(TransportClock::now());
        const auto size = protection->seal(header, bytes, datagram);
        if (!size || endpoint.send(std::span(datagram).first(size)))
            throw std::runtime_error("Audio UDP send failed");
        if (header.type != PacketType::Feedback || bytes.size() == reportSize)
            stats.sent(header.type, unsigned(size) + (endpoint.ipv6() ? 48 : 28), header.fecM, TransportClock::now());
    }

    void signal(std::byte code)
    {
        send({.type = PacketType::Feedback}, {&code, 1});
    }

    void sendCaptured(Packetizer& encoder)
    {
        for (unsigned n = 0; n < 8 && !stop.stop_requested(); ++n) {
            Frame frame;
            {
                std::lock_guard lock(captureMutex);
                if (!queued) return;
                frame = captureQueue[head];
                head = (head + 1) % captureQueue.size();
                --queued;
            }
            if (!encoder.push(frame, requestedParity.load(), [this](auto header, auto data) { send(header, data); })) {
                fail(LinkState::interrupted);
                return;
            }
        }
    }

    void run(bool sender, Devices devices)
    {
        std::optional<Packetizer> encoder;
        TransportTime connectedAt{};
        std::uint32_t reportSequence{};
        const auto liveTimeout = adaptive ? 3000ms : timeout;
        std::array<std::byte, maxIpv4UdpBytes> datagram;
        std::array<std::byte, maxPacketBytes> payload;
        auto expires = TransportClock::now() + timeout;
        auto nextSignal = TransportTime::min();
        bool answered = false;
        bool connected = false;
        while (!stop.stop_requested()) {
            const auto now = TransportClock::now();
            if (now >= expires) {
                fail(LinkState::timeout);
                return;
            }
            if (!sender && now >= nextSignal) {
                if (adaptive && connected) {
                    auto report = playout->report();
                    report.sequence = ++reportSequence;
                    report.elapsedMs = (now - connectedAt) / 1ms;
                    send({.type = PacketType::Feedback}, encodeReport(report));
                    nextSignal = now + 200ms;
                } else {
                    signal(connected ? confirm : hello);
                    nextSignal = now + (connected ? 250ms : 50ms);
                }
            }
            if (encoder) sendCaptured(*encoder);
            // A capture wake can coincide with resetting the socket event.
            // Bound the wait as well as the number of datagrams per iteration.
            const auto until = sender ? std::min(expires, now + 5ms) : std::min(expires, nextSignal);
            if (!endpoint.waitUntil(until)) continue;
            for (unsigned i = 0; i < 32 && !stop.stop_requested(); ++i) {
                TransportTime at;
                const auto size = endpoint.read(datagram, at);
                if (size < 0) break;
                if (size < packetOverheadBytes + 1 || size > packetOverheadBytes + maxPacketBytes) continue;
                const auto packet = protection->open(std::span(datagram).first(size), payload);
                if (!packet || packet->header.flags != encryptedFlag) continue;
                if (sender && !connected && isSignal(*packet, hello)) {
                    signal(ready);
                    answered = true;
                } else if (sender && answered) {
                    const bool confirmation = (!adaptive || !connected) && isSignal(*packet, confirm);
                    if (!confirmation && !(adaptive && isFeedback(packet->header)
                        && stats.acknowledge(packet->payload, at, unsigned(size) + (endpoint.ipv6() ? 48 : 28))))
                        continue;
                    if (!connected) {
                        encoder.emplace(quality);
                        connected = true;
                        state = LinkState::active;
                        openDevice(true, std::move(devices), encoder->delaySamples());
                    }
                    expires = at + liveTimeout;
                } else if (!sender && !connected && isSignal(*packet, ready)) {
                    connected = true;
                    signal(confirm);
                    connectedAt = at;
                    expires = at + liveTimeout;
                    nextSignal = at + (adaptive ? 200ms : 100ms);
                    openDevice(false, std::move(devices));
                } else if (!sender && connected && playout->insert(*packet)) {
                    auto opening = LinkState::opening;
                    state.compare_exchange_strong(opening, LinkState::active);
                    stats.receivedParity(playout->parity());
                    expires = at + liveTimeout;
                }
            }
        }
    }
};

Channel::Channel(std::string address) : impl_(std::make_shared<Impl>(std::move(address))) {}
Channel::~Channel()
{
    impl_->stop.request_stop();
    impl_->endpoint.wake();
}
std::uint16_t Channel::port() const { return impl_->endpoint.localPort(); }
bool Channel::ipv6() const { return impl_->endpoint.ipv6(); }
LinkState Channel::state() const { return impl_->state.load(); }

void Channel::setParity(unsigned parity)
{
    if (!impl_->adaptive || parity > profile(impl_->quality).maxParity)
        throw std::invalid_argument("Unsupported audio protection level");
    impl_->requestedParity = parity;
}

void Channel::setBufferTarget(int milliseconds)
{
    impl_->bufferTargetMs = std::clamp(milliseconds, 25, 40);
}

Metrics Channel::metrics() const { return impl_->stats.snapshot(TransportClock::now()); }

void Channel::start(bool sender, const UdpPeer& peer, std::span<const std::byte> secret, Devices devices,
                    Quality quality, bool adaptive)
{
    auto& s = *impl_;
    if (s.protection || secret.size() != 64 || !s.endpoint.setPeer(peer))
        throw std::runtime_error("Cannot start audio channel");
    const auto keys = deriveSessionKeys(secret);
    s.protection.emplace(sender ? keys.audioH2C : keys.audioC2H, sender ? keys.audioC2H : keys.audioH2C);
    s.quality = quality;
    s.adaptive = adaptive;
    auto run = [state = impl_, sender, devices = std::move(devices)]() mutable {
        try {
            state->run(sender, std::move(devices));
        } catch (const std::exception&) {
            state->fail(LinkState::networkError);
        }
        // Only this worker creates the device thread. Keep every callback target
        // alive until it exits, even after the session drops the channel.
        state->stop.request_stop();
        if (state->device.joinable()) state->device.join();
    };
    startWorker(std::move(run));
}
}
