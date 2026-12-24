module;
#include <windows.h>
#include <QWinEventNotifier>
#include <QScopeGuard>

module kivovik.sign_in;

import kivovik.desktop_exchange;
import kivovik.host_ipc;
import kivovik.input;
import kivovik.video;
import kivovik.audio;
import std;

namespace kivovik::sign_in {
using namespace std::chrono_literals;
using namespace kivovik::host;
using Clock = std::chrono::steady_clock;

struct DesktopClient::Impl {
    std::shared_ptr<ConnectionLink> link;
    std::atomic<std::shared_ptr<DesktopExchange>> current;
    std::atomic_bool locked{};
    std::atomic_uint32_t epoch{};
    Clock::time_point nextCheck{};
    // Everything below is owned by the capture thread. A pending event keeps
    // its mapping alive even when the session thread has switched desktops.
    std::shared_ptr<DesktopExchange> capture;
    std::optional<QWinEventNotifier> output;
    std::function<void()> outputReady;
    std::optional<VideoCapabilities> offer;
    SessionEncoders known;
    std::optional<CapturePipelineStats> stats;
    bool newImage{};

    void close()
    {
        output.reset();
        outputReady = {};
        capture.reset();
        offer.reset();
        stats.reset();
        newImage = false;
    }

    Reply request(const Request& command)
    {
        if (!capture || capture != current.load() || capture->state().closing)
            throw std::runtime_error("正在等待 Windows 桌面就绪…");
        auto& data = capture->state();
        data.request = command;
        const auto id = ++data.requestId;
        capture->signal(Signal::capture);
        const auto timeout = command.operation == Operation::capabilities ? 12000 : 4000;
        if (!capture->wait(Signal::reply, timeout) || data.closing || data.responseId != id) {
            if (link && !data.closing) link->state().restart = epoch.load();
            capture->close();
            throw std::runtime_error("Windows 桌面已切换，正在等待新画面…");
        }
        auto reply = data.reply;
        reply.error.back() = 0;
        if (!reply.accepted)
            throw std::invalid_argument(reply.error.front() ? reply.error.data() : "无法读取当前 Windows 桌面。");
        return reply;
    }

    VideoCapabilities capabilities()
    {
        const auto active = current.load();
        if (!active || active->state().closing) {
            if (!link) throw std::runtime_error("Windows 已锁定。请在被控机同时开启“开机自启”和“允许本机被控制”。");
            throw std::runtime_error("正在等待 Windows 桌面就绪…");
        }
        if (capture == active && offer) return *offer;
        close();
        capture = active;
        output.emplace(capture->event(Signal::output));
        QObject::connect(&*output, &QWinEventNotifier::activated, &*output, [this] {
            if (outputReady && capture && !capture->state().closing) outputReady();
        });
        capture->state().encoders = known;
        const auto reply = request({Operation::capabilities});
        known = capture->state().encoders;
        if (reply.payloadSize > maxModes || ((reply.hardware | reply.software) & ~allVideoCodecs))
            throw std::runtime_error("无效的桌面画面能力。");
        VideoCapabilities caps;
        caps.display = reply.size;
        caps.hardwareCodecs = reply.hardware;
        caps.softwareCodecs = reply.software;
        caps.canRenderLocalCursor = reply.localCursor != 0;
        caps.canSelectVideoEncryption = capture->state().user;
        caps.canUseDxgi = reply.dxgi != 0;
        caps.canUseVirtualDisplay = reply.virtualDisplay != 0;
        caps.paired444Codecs = reply.paired;
        caps.nativeHevc444 = reply.nativeHevc != 0;
        caps.canUseH264Roi = reply.h264Roi != 0;
        caps.canUseHevcRoi = reply.hevcRoi != 0;
        caps.signInOnly = !capture->state().user;
        const auto& modes = capture->state().modes;
        caps.resolutions.assign(modes.begin(), modes.begin() + reply.payloadSize);
        offer = caps;
        return caps;
    }
};

DesktopClient::DesktopClient() : impl(std::make_unique<Impl>()) {}
DesktopClient::~DesktopClient() = default;

void DesktopClient::bind(std::shared_ptr<ConnectionLink> link)
{
    impl->link = std::move(link);
    impl->locked = true;
}

void DesktopClient::switchTo(std::shared_ptr<DesktopExchange> next, std::uint32_t generation)
{
    if (auto previous = impl->current.exchange(next)) previous->close();
    impl->locked = !next || !next->state().user;
    impl->epoch = generation;
}

bool DesktopClient::required()
{
    if (impl->link) return impl->locked;
    const auto now = Clock::now();
    if (now >= impl->nextCheck) {
        impl->nextCheck = now + 100ms;
        const auto state = stateOf(currentSession());
        if (state == SessionState::locked || state == SessionState::disconnected) impl->locked = true;
        else if (state == SessionState::unlocked) impl->locked = false;
    }
    return impl->locked;
}

bool DesktopClient::managed() const { return bool(impl->link); }
bool DesktopClient::active() const { return impl->locked; }
std::uint32_t DesktopClient::generation() const { return impl->epoch.load(); }
void DesktopClient::reset() { impl->close(); }
bool DesktopClient::capturedNewImage() const { return impl->newImage; }
std::optional<CapturePipelineStats> DesktopClient::pipelineStats() const { return impl->stats; }
VideoCapabilities DesktopClient::capabilities() { return impl->capabilities(); }

void DesktopClient::suspend()
{
    if (impl->capture && !impl->capture->state().closing) impl->request({Operation::suspend});
    impl->close();
}

std::optional<bool> DesktopClient::input(InputEvent event)
{
    if (!managed() && !impl->locked) return {};
    const bool release = event.kind == InputKind::keyUp || event.kind == InputKind::buttonUp;
    auto exchange = impl->current.load();
    if (!exchange || !exchange->state().presented || exchange->state().closing) return release;
    auto& data = exchange->state();
    data.input = event;
    const auto id = ++data.inputId;
    exchange->signal(Signal::input);
    if (!exchange->wait(Signal::applied, 250) || data.appliedId != id || data.closing) {
        if (!data.closing) {
            impl->link->state().restart = generation();
            exchange->close();
        }
        return release;
    }
    return data.accepted;
}

std::optional<PointerState> DesktopClient::pointer() const
{
    auto exchange = impl->current.load();
    if (!exchange || !exchange->state().user) return {};
    auto& data = exchange->state();
    data.survey = true;
    return PointerState{data.pointerVisible, data.pointerX, data.pointerY};
}

std::optional<CursorAppearance> DesktopClient::cursor(std::uintptr_t& last, bool systemArrow) const
{
    auto exchange = impl->current.load();
    if (!exchange || !exchange->state().user) return {};
    auto& data = exchange->state();
    data.systemArrow = systemArrow;
    data.cursorEnabled = true;
    const auto stamp = data.cursorId.load();
    if (!stamp || (stamp & 1) || stamp == last) return {};
    const auto& report = data.cursor;
    CursorAppearance result{report.width, report.height, report.hotX, report.hotY, {}, report.systemArrow};
    if (result.width || result.height) {
        if (!validCursorGeometry(result.width, result.height, result.hotX, result.hotY)) return {};
        result.premultipliedArgb.assign(report.pixels.begin(), report.pixels.begin() + result.width * result.height);
    }
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (stamp != data.cursorId.load()) return {};
    last = stamp;
    return result;
}

audio::Devices DesktopClient::devices() const
{
    return {.capture = [exchange = impl->current.load()](std::stop_token stop,
        const std::function<void(const audio::Frame&)>& consume) {
        if (!exchange || !exchange->state().user) throw audio::DeviceChanged("Windows 桌面不可用。");
        auto& data = exchange->state();
        data.audio.read = data.audio.write.load();
        data.audioFailed = false;
        data.recording = true;
        const auto done = qScopeGuard([&] { data.recording = false; });
        audio::DeviceStats stats{audio::standardFormat};
        while (!stop.stop_requested() && !data.closing) {
            if (data.audioFailed) throw audio::DeviceChanged("无法读取被控机系统声音。");
            audio::Frame frame;
            if (!data.audio.pop(frame)) {
                exchange->wait(Signal::audio, 25);
                continue;
            }
            consume(frame);
            stats.deviceFrames += audio::samplesPerChannel;
        }
        return stats;
    }};
}

std::optional<EncodedVideoFrame> DesktopClient::capture(VideoSettings settings, const VideoCaptureRate& rate,
                                                         std::optional<CapturePickup>& pickup)
{
    if (rate.outputOnly && !impl->offer) return {};
    if (!impl->offer || impl->capture != impl->current.load()) impl->capabilities();
    if (!rate.outputOnly) impl->outputReady = rate.outputReady;
    if (settings.virtualDisplay || settings.display == impl->offer->display) settings.display = {};
    const Request request{.operation = rate.outputOnly ? Operation::output : Operation::capture, .display = settings.display,
        .bitrate = settings.bitrate, .targetBitrate = rate.bitrate, .frameRate = settings.frameRate,
        .captureRate = rate.frameRate, .minQp = rate.minQp, .codec = std::to_underlying(settings.codec),
        .preference = std::to_underlying(settings.preference), .captureBackend = std::to_underlying(settings.capture),
        .chroma = settings.chroma444, .nativeHevc = settings.nativeHevc444, .roi = settings.roiEnabled,
        .refresh = rate.recovery.has_value(), .retryHardware = rate.retryHardware, .regional = rate.regionalChroma,
        .localCursor = settings.localCursor && impl->capture->state().user,
        .recovery = rate.recovery.value_or(VideoRecovery{}), .pendingMs = rate.pendingMs, .budget = rate.budget};
    const auto reply = impl->request(request);
    if (reply.picked) pickup = reply.pickup;
    impl->newImage = reply.newImage;
    if (reply.hasStats) impl->stats = reply.stats;
    if (!reply.payloadSize) return {};
    auto& data = impl->capture->state();
    const auto slot = data.consumed.load();
    if (reply.payloadSize > maxDesktopFrameBytes || !validVideoSize(reply.size.width, reply.size.height)
        || reply.codec > std::to_underlying(VideoCodec::av1) || reply.slot != slot || data.produced.load() != slot + 1)
        throw std::runtime_error("桌面画面格式无效。");
    EncodedVideoFrame frame{reply.size.width, reply.size.height, {}, reply.keyFrame != 0,
        reply.hardware ? VideoEncoder::hardware : VideoEncoder::software, reply.streamStart != 0,
        VideoCodec(reply.codec), reply.encodeTimeUs, reply.localCursor != 0, reply.frameRate};
    frame.chroma444 = reply.chroma != 0;
    frame.nativeHevc444 = reply.nativeHevc != 0;
    frame.sourceWidth = reply.source.width;
    frame.sourceHeight = reply.source.height;
    frame.drsAtLowestTier = reply.lowestTier != 0;
    frame.usedMainReference = reply.usedMainReference != 0;
    frame.ltrRecovery = reply.ltrRecovery != 0;
    frame.markedLtrSlot = static_cast<std::int8_t>(reply.markedLtrSlot);
    frame.ltrToken = reply.ltrToken;
    if (reply.hasBudget) frame.appliedBudget = reply.budget;
    if (reply.hasTiming) frame.pipelineTiming = reply.timing;
    const auto& payload = data.video[slot % data.video.size()];
    frame.bytes.assign(payload.begin(), payload.begin() + reply.payloadSize);
    data.consumed = slot + 1;
    if (data.closing) return {};
    data.presented = true;
    return frame;
}
}
