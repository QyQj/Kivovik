module;
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <ks.h>
#include <ksmedia.h>
#include <wrl/client.h>
#include <winrt/base.h>

module kivovik.audio;

import :apartment;
import :loopback_timeline;
import :loopback_clock;
import std;

namespace kivovik::audio {
namespace {
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

void check(HRESULT hr, const char* operation)
{
    if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_RESOURCES_INVALIDATED
        || hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND))
        throw DeviceChanged(operation);
    if (FAILED(hr)) throw std::runtime_error(std::format("WASAPI {} failed: {:#x}", operation, unsigned(hr)));
}

WAVEFORMATEXTENSIBLE floatMixFormat(IAudioClient& client)
{
    WAVEFORMATEX* mix{};
    check(client.GetMixFormat(&mix), "get mix format");
    std::unique_ptr<WAVEFORMATEX, decltype(&CoTaskMemFree)> owner(mix, CoTaskMemFree);
    WAVEFORMATEXTENSIBLE format{};
    if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mix->cbSize >= sizeof(format) - sizeof(*mix))
        format.dwChannelMask = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix)->dwChannelMask;
    if (!mix->nChannels || mix->nChannels > 32 || mix->nSamplesPerSec < 8000 || mix->nSamplesPerSec > 384000)
        throw std::runtime_error("Unsupported device mix format");
    if (std::popcount(format.dwChannelMask) != mix->nChannels) format.dwChannelMask = 0;
    // Keep the endpoint clock and speaker layout. Shared mode converts PCM depth.
    auto& f = format.Format;
    f.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.nChannels = mix->nChannels;
    f.nSamplesPerSec = mix->nSamplesPerSec;
    f.wBitsPerSample = 32;
    f.nBlockAlign = f.nChannels * sizeof(float);
    f.nAvgBytesPerSec = f.nSamplesPerSec * f.nBlockAlign;
    f.cbSize = sizeof(format) - sizeof(f);
    format.Samples.wValidBitsPerSample = f.wBitsPerSample;
    format.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    return format;
}

class WasapiStream {
    AudioApartment apartment;
    winrt::handle event{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    ComPtr<IMMDeviceEnumerator> enumerator;
    std::wstring endpointId;
    Clock::time_point nextCheck{};

    std::wstring idOf(IMMDevice& device) const
    {
        LPWSTR id{};
        check(device.GetId(&id), "get endpoint id");
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owner(id, CoTaskMemFree);
        return id;
    }

public:
    ComPtr<IAudioClient> client;
    PcmFormat format{};
    UINT32 capacity{};

    explicit WasapiStream(bool loopback)
    {
        if (!event) throw std::runtime_error("Cannot create WASAPI event");
        check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)),
              "create device enumerator");
        ComPtr<IMMDevice> device;
        check(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device), "get default output");
        endpointId = idOf(*device.Get());
        check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                               reinterpret_cast<void**>(client.GetAddressOf())), "activate output");
        auto mix = floatMixFormat(*client.Get());
        format = {mix.Format.nSamplesPerSec, mix.Format.nChannels, mix.dwChannelMask};
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | (loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0);
        check(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200'000, 0, &mix.Format, nullptr),
              loopback ? "initialize loopback" : "initialize playback");
        check(client->SetEventHandle(event.get()), "set event handle");
        check(client->GetBufferSize(&capacity), "get buffer size");
        if (!capacity) throw std::runtime_error("Empty WASAPI buffer");
    }

    void wake() const noexcept { SetEvent(event.get()); }

    bool wait(DWORD timeoutMs)
    {
        const auto result = WaitForSingleObject(event.get(), timeoutMs);
        if (result == WAIT_FAILED) throw std::runtime_error("WASAPI event wait failed");
        // Default output can move without invalidating the old endpoint.
        const auto now = Clock::now();
        if (now >= nextCheck) {
            nextCheck = now + std::chrono::milliseconds(500);
            ComPtr<IMMDevice> current;
            check(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &current), "check default output");
            if (idOf(*current.Get()) != endpointId) throw DeviceChanged("Default audio output changed");
        }
        return result == WAIT_OBJECT_0;
    }
};
}

DeviceStats captureLoopback(std::stop_token stop, const std::function<void(const Frame&)>& consume)
{
    WasapiStream stream(true);
    std::stop_callback wake(stop, [&] { stream.wake(); });
    ComPtr<IAudioCaptureClient> reader;
    check(stream.client->GetService(IID_PPV_ARGS(&reader)), "get capture service");
    const auto format = stream.format;
    DeviceStats stats{format};
    Resampler converter(format, standardFormat);
    FrameAssembler frames;
    std::vector<float> scratch(std::size_t(stream.capacity) * format.channels);
    const std::vector<float> zeros(scratch.size());
    const auto silence = [&](std::uint64_t count) {
        stats.silentFrames += count;
        while (count) {
            const auto chunk = std::min<std::uint64_t>(count, stream.capacity);
            auto samples = std::span(zeros).first(chunk * format.channels);
            frames.append(converter.convert(samples), consume);
            count -= chunk;
        }
    };

    check(stream.client->Start(), "start loopback");
    auto lastPacket = Clock::now();
    LoopbackTimeline timeline(format.sampleRate, stream.capacity);
    LoopbackClock clock(format.sampleRate);
    while (!stop.stop_requested()) {
        stream.wait(10);
        if (stop.stop_requested()) break;
        UINT32 available{};
        check(reader->GetNextPacketSize(&available), "query capture packet");
        if (!available) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - lastPacket);
            silence(timeline.idleSilence(elapsed));
        }
        while (available && !stop.stop_requested()) {
            BYTE* data{};
            UINT32 count{};
            DWORD flags{};
            UINT64 position{}, qpc100ns{};
            check(reader->GetBuffer(&data, &count, &flags, &position, &qpc100ns), "get loopback packet");
            const auto read = Clock::now();
            if (!count) break;
            const auto values = std::size_t(count) * format.channels;
            const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
            if (values <= scratch.size() && !silent) std::memcpy(scratch.data(), data, values * sizeof(float));
            check(reader->ReleaseBuffer(count), "release loopback packet");
            check(reader->GetNextPacketSize(&available), "advance capture packet");
            if (values > scratch.size()) throw std::runtime_error("Loopback packet exceeds device buffer");

            if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) {
                if (!stats.deviceFrames) stats.firstPacketDiscontinuous = true;
                else ++stats.discontinuities;
            }
            const bool valid = !(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR);
            const auto [gap, skip] = timeline.packet(position, count, valid);
            const auto stamp = clock.packet(position, count, read, valid ? qpc100ns : 0,
                !available && !gap && !skip && !(flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY));
            silence(gap);
            if (skip < count) {
                if (silent) stats.silentFrames += count - skip;
                const auto packet = (silent ? std::span(zeros) : std::span<const float>(scratch))
                    .first(values).subspan(skip * format.channels);
                auto offset = std::chrono::nanoseconds(skip * 1'000'000'000ll / format.sampleRate)
                    - std::chrono::nanoseconds((converter.delay(48000) + frames.pendingSamples()) * 1'000'000'000ll / 48000);
                frames.append(converter.convert(packet), [&](const Frame& raw) {
                    auto frame = raw;
                    if (stamp.calibrated != Clock::time_point{}) frame.deviceTime = stamp.calibrated + offset;
                    if (stamp.raw != Clock::time_point{}) frame.rawDeviceTime = stamp.raw + offset;
                    consume(frame);
                    offset += std::chrono::milliseconds(5);
                });
            }
            lastPacket = Clock::now();
            stats.deviceFrames += count;
        }
    }
    check(stream.client->Stop(), "stop loopback");
    return stats;
}

DeviceStats play(std::stop_token stop, const std::function<bool(Frame&)>& supply)
{
    WasapiStream stream(false);
    std::stop_callback wake(stop, [&] { stream.wake(); });
    ComPtr<IAudioRenderClient> writer;
    check(stream.client->GetService(IID_PPV_ARGS(&writer)), "get playback service");
    const auto format = stream.format;
    DeviceStats stats{format};
    Resampler converter(standardFormat, format);
    std::vector<float> block(std::size_t(stream.capacity) * format.channels);
    std::span<const float> pending;
    bool started = false, draining = false;
    while (!stop.stop_requested()) {
        UINT32 padding{};
        check(stream.client->GetCurrentPadding(&padding), "get playback padding");
        const auto measured = Clock::now();
        const auto room = std::size_t(stream.capacity - padding) * format.channels;
        std::size_t used = 0;
        while (used < room) {
            if (pending.empty()) {
                Frame frame;
                const auto lead = padding + used / format.channels + converter.delay(format.sampleRate);
                frame.deviceTime = measured + std::chrono::nanoseconds(lead * 1'000'000'000ll / format.sampleRate);
                if (!draining && supply(frame)) {
                    converter.correctClock(frame.correctionPpm);
                    pending = converter.convert(frame.samples);
                } else {
                    draining = true;
                    pending = converter.convert({});
                    if (pending.empty()) break;
                }
            }
            const auto count = std::min(pending.size(), room - used);
            std::ranges::copy(pending.first(count), block.begin() + used);
            pending = pending.subspan(count);
            used += count;
        }
        if (stop.stop_requested()) break;
        if (used) {
            const auto frames = static_cast<UINT32>(used / format.channels);
            BYTE* data{};
            check(writer->GetBuffer(frames, &data), "get playback buffer");
            std::memcpy(data, block.data(), used * sizeof(float));
            check(writer->ReleaseBuffer(frames, 0), "release playback buffer");
            stats.deviceFrames += frames;
            if (!started) {
                check(stream.client->Start(), "start playback");
                started = true;
            }
        } else if (draining && !padding) break;
        if (!stream.wait(500)) throw std::runtime_error("WASAPI playback timed out");
    }
    if (started) check(stream.client->Stop(), "stop playback");
    return stats;
}
}
