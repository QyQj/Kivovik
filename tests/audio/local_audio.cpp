module kivovik.tests;

import std;
import kivovik.audio;

extern "C" void checkLoopbackTimeline() noexcept(false);

namespace kivovik::tests {
namespace {
using namespace kivovik::audio;
constexpr unsigned leftHz = 600, rightHz = 1'400;

float tone(unsigned frequency, std::size_t index, unsigned rate)
{
    return static_cast<float>(std::sin(2 * std::numbers::pi * frequency * index / rate));
}

// Both tones complete an integer number of cycles in each 5 ms frame.
double amplitude(std::span<const Frame> frames, unsigned channel, unsigned frequency)
{
    double sine{}, cosine{};
    for (const auto& frame : frames) {
        for (unsigned i = 0; i < samplesPerChannel; ++i) {
            const double phase = 2 * std::numbers::pi * frequency * i / standardFormat.sampleRate;
            const auto value = frame.samples[2 * i + channel];
            sine += value * std::sin(phase);
            cosine += value * std::cos(phase);
        }
    }
    return 2 * std::hypot(sine, cosine) / (frames.size() * samplesPerChannel);
}

void checkSampleRate(unsigned rate)
{
    const PcmFormat device{rate, 2, 3};
    Resampler capture(device, standardFormat);
    Resampler render(standardFormat, device);
    FrameAssembler assembler;
    Encoder encoder;
    Decoder decoder;
    std::vector<Frame> decoded;
    std::size_t rendered{};
    const auto consume = [&](const Frame& frame) {
        require(frame.firstSample == decoded.size() * 240, "Continuous 5 ms PCM frame offsets");
        auto packet = encoder.encode(frame);
        require(packet.payload().size() == 80 && packet.firstSample == frame.firstSample, "128 kbps Opus CBR");
        decoded.push_back(decoder.decode(packet));
        require(decoded.back().firstSample == frame.firstSample, "Opus preserves the sample timeline");
        rendered += render.convert(decoded.back().samples).size();
    };

    std::vector<float> pcm(rate * 2);
    for (unsigned i = 0; i < rate; ++i) {
        pcm[2 * i] = 0.15f * tone(leftHz, i, rate);
        pcm[2 * i + 1] = 0.15f * tone(rightHz, i, rate);
    }
    // Deliberately split across device periods and Opus frame boundaries.
    auto input = std::span(pcm);
    while (!input.empty()) {
        const auto chunk = input.first(std::min<std::size_t>(137 * 2, input.size()));
        assembler.append(capture.convert(chunk), consume);
        input = input.subspan(chunk.size());
    }
    assembler.append(capture.convert({}), consume);
    rendered += render.convert({}).size();
    require(decoded.size() == 200 && rendered == pcm.size(), "One second in both device and Opus clocks");
    const auto steady = std::span(decoded).subspan(10);
    require(amplitude(steady, 0, leftHz) > .10 && amplitude(steady, 1, rightHz) > .10
         && amplitude(steady, 0, rightHz) < .02 && amplitude(steady, 1, leftHz) < .02,
            "Preserve stereo tones through resampling and Opus");
    std::cout << std::format("Audio {} Hz: {} x 5 ms, 80 B per packet, {} samples/channel rendered\n",
                             rate, decoded.size(), rendered / 2);
}
}

void checkLocalAudio()
{
    checkLoopbackTimeline();
    for (const auto quality : {Quality::smooth, Quality::standard, Quality::high}) {
        Encoder source(quality);
        Decoder sink(quality);
        Frame impulse, tail{samplesPerChannel}, decodedTail;
        impulse.samples[0] = impulse.samples[1] = .8f;
        const bool joined = profile(quality).samples == 2 * samplesPerChannel;
        const auto decoded = sink.decode(source.encode(impulse, joined ? &tail : nullptr), joined ? &decodedTail : nullptr);
        const auto peak = std::ranges::max_element(decoded.samples, {}, [](float value) { return std::abs(value); });
        const auto peakIndex = (peak - decoded.samples.begin()) / 2;
        require(std::abs(*peak) > .1f && std::abs(peakIndex - std::ptrdiff_t(source.delaySamples())) <= 1,
                "Match Opus lookahead to the decoded peak within one sample");
    }
    for (const auto rate : {44'100u, 48'000u}) {
        const auto length = [&](int ppm) {
            Resampler converter(standardFormat, {rate, 2});
            std::size_t count{};
            for (unsigned i = 0; i < 2400; ++i) {
                converter.correctClock(ppm);
                count += converter.convert(Frame{}.samples).size();
            }
            count += converter.convert({}).size();
            return std::int64_t(count / 2);
        };
        const auto nominal = std::int64_t(12 * rate);
        for (int ppm : {-200, 200})
            require(std::abs(length(ppm) - nominal - nominal * ppm / 1'000'000) <= 3,
                    "Keep resampling correction through a compensation refresh");
    }
    checkSampleRate(44'100);
    checkSampleRate(48'000);
    Resampler mono({48'000, 1}, standardFormat);
    const std::array<float, 2> voice{0.5f, -0.5f};
    const auto pair = mono.convert(voice);
    require(pair.size() == 4 && pair[0] > 0 && pair[0] == pair[1] && pair[2] == pair[3] && pair[3] < 0,
            "Route mono to both speakers");
    Resampler surround({48'000, 6, 0x3f}, standardFormat);
    const std::array<float, 6> center{0, 0, 0.5f};
    const auto mixed = surround.convert(center);
    require(mixed.size() == 2 && mixed[0] > 0 && mixed[0] == mixed[1], "Downmix center to stereo");

    Encoder encoder;
    Decoder decoder;
    for (unsigned i = 0; i < 20; ++i) {
        const auto silent = decoder.decode(encoder.encode(Frame{i * 240}));
        require(silent.firstSample == i * 240
                && std::ranges::all_of(silent.samples, [](float v) { return std::abs(v) < 0.0001f; }),
                "Encode continuous silent frames without DTX");
    }
    bool rejected = false;
    try {
        decoder.decode(Packet{});
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    require(rejected, "Reject non-stereo or wrong-duration Opus packets");
}

void checkAudioLoopback(bool throughSession)
{
    // Render only synthetic audio. Never feed captured system audio back to the endpoint.
    Encoder encoder;
    Decoder decoder;
    std::vector<Frame> playback;
    for (unsigned f = 0; f < 140; ++f) {
        Frame frame{f * samplesPerChannel};
        if (f >= 20 && f < 120) {
            for (unsigned i = 0; i < samplesPerChannel; ++i) {
                const auto n = (f - 20) * samplesPerChannel + i;
                const auto gain = .025f * std::min({480u, n, 100 * samplesPerChannel - 1 - n}) / 480;
                frame.samples[2 * i] = gain * tone(leftHz, n, standardFormat.sampleRate);
                frame.samples[2 * i + 1] = gain * tone(rightHz, n, standardFormat.sampleRate);
            }
        }
        playback.push_back(decoder.decode(encoder.encode(frame)));
    }

    std::vector<Frame> captured;
    captured.reserve(600);
    DeviceStats input{};
    unsigned timestamped{};
    std::int64_t rawMinUs = std::numeric_limits<std::int64_t>::max(), rawMaxUs = std::numeric_limits<std::int64_t>::min();
    std::int64_t minAgeUs = std::numeric_limits<std::int64_t>::max(), maxAgeUs = std::numeric_limits<std::int64_t>::min();
    std::promise<void> ready;
    auto started = ready.get_future();
    std::exception_ptr failure;
    std::jthread worker;
    const auto monitor = [&] {
        worker = std::jthread([&](std::stop_token stop) {
            try {
                input = captureLoopback(stop, [&](const Frame& frame) {
                    require(frame.firstSample == captured.size() * 240, "Continuous loopback sample timeline");
                    require(captured.size() < 600, "Loopback exceeded three seconds");
                    if (frame.deviceTime != std::chrono::steady_clock::time_point{}) {
                        const auto now = std::chrono::steady_clock::now();
                        const auto age = (now - frame.deviceTime) / 1us;
                        const auto rawAge = (now - frame.rawDeviceTime) / 1us;
                        rawMinUs = std::min<std::int64_t>(rawMinUs, rawAge);
                        rawMaxUs = std::max<std::int64_t>(rawMaxUs, rawAge);
                        minAgeUs = std::min<std::int64_t>(minAgeUs, age);
                        maxAgeUs = std::max<std::int64_t>(maxAgeUs, age);
                        ++timestamped;
                    }
                    captured.push_back(frame);
                    if (captured.size() == 10) ready.set_value();
                });
            } catch (...) {
                failure = std::current_exception();
                if (captured.size() < 10) ready.set_exception(failure);
            }
        });
        require(started.wait_for(2s) == std::future_status::ready, "Timed out starting WASAPI loopback");
        started.get();
    };
    if (!throughSession) monitor();
    std::size_t next{};
    std::chrono::steady_clock::time_point renderCenter{};
    const auto output = throughSession ? playThroughSession(playback, monitor) : play({}, [&](Frame& frame) {
        if (next == playback.size()) return false;
        if (next == playback.size() / 2)
            renderCenter = frame.deviceTime + std::chrono::microseconds(encoder.delaySamples() * 1000 / 48);
        frame = playback[next++];
        return true;
    });
    std::this_thread::sleep_for(100ms);
    worker.request_stop();
    worker.join();
    if (failure) std::rethrow_exception(failure);
    std::cout << std::format("WASAPI render {} Hz {} ch: {} samples/ch, loopback {} Hz {} ch: {} device, "
                             "{} silent, first packet discontinuity={}, {} later, {} x 5 ms\n",
                             output.format.sampleRate, output.format.channels, output.deviceFrames,
                             input.format.sampleRate, input.format.channels, input.deviceFrames,
                             input.silentFrames, input.firstPacketDiscontinuous, input.discontinuities, captured.size());
    require(timestamped >= 40 && minAgeUs >= -1'000 && maxAgeUs < 100'000,
            "Require fresh loopback timestamps independent of the raw QPC offset");
    std::cout << std::format("WASAPI: {} timed frames, calibrated age {} ... {} us, raw QPC age {} ... {} us.\n",
                             timestamped, minAgeUs, maxAgeUs, rawMinUs, rawMaxUs);
    const auto expected = output.format.sampleRate * 7 / 10;
    require((throughSession ? output.deviceFrames >= expected : output.deviceFrames == expected) && input.deviceFrames > 0,
            "Drain the 700 ms playback and receive actual WASAPI packets");

    if (!throughSession) {
        // Compare the centre of the synthetic stereo burst on both software timelines.
        double weight{}, weightedUs{};
        for (const auto& frame : captured) {
            if (frame.deviceTime == std::chrono::steady_clock::time_point{}) continue;
            const auto chunk = std::span(&frame, 1);
            const auto energy = amplitude(chunk, 0, leftHz) * amplitude(chunk, 1, rightHz);
            weight += energy;
            weightedUs += energy * ((frame.deviceTime + 2500us - renderCenter) / 1us);
        }
        if (weight > 0)
            std::cout << std::format("WASAPI captured vs predicted render centre: {:.2f} ms.\n", weightedUs / weight / 1000);
    }

    Encoder captureEncoder;
    Decoder captureDecoder;
    for (auto& frame : captured) frame = captureDecoder.decode(captureEncoder.encode(frame));
    unsigned consecutive{}, longest{};
    for (std::size_t start = 0; start + 20 <= captured.size(); start += 20) {
        const auto window = std::span(captured).subspan(start, 20);
        const double left = amplitude(window, 0, leftHz), right = amplitude(window, 1, rightHz);
        if (left > .00001 && right > .00001
            && left > 2 * amplitude(window, 1, leftHz) && right > 2 * amplitude(window, 0, rightHz)) {
            longest = std::max(longest, ++consecutive);
        } else {
            consecutive = 0;
        }
    }
    std::cout << std::format("WASAPI + Opus stereo 600/1400 Hz: {} consecutive 100 ms windows\n", longest);
    require(longest >= 3, "Missing sustained stereo test tones in WASAPI loopback after Opus");
}
}
