import std;
import kivovik.video;
import kivovik.presentation_queue;
import kivovik.tests;

namespace kivovik::tests {
using namespace std::chrono_literals;

static void checkCatchUpPixels()
{
    constexpr int width = 320, height = 180;
    SoftwareVideoEncoder encoder(width, height, {.bitrate = 3'000'000});
    std::vector<std::uint32_t> pixels(width * height, 0xff345678u);
    VideoDecoder sequential, paced;
    PresentationQueue queue;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i <= 14; ++i) {
        for (int y = 20; y < height - 20; ++y)
            std::fill_n(pixels.data() + y * width + 16 * i, 16, 0xff801020u + i * 0x00050809u);
        if (i == 6) require(encoder.tryUpdateBitrate(2'000'000), "Adjust libx264 inside the prediction chain");
        auto frame = encoder.encode(pixels);
        require(frame && frame->keyFrame == (i == 0), "Encode an IDR and fourteen dependent P pictures");
        frame->timing.number = i + 1;
        frame->timing.receivedAt = start;
        queue.push(std::move(*frame));
        if (i > 0 && i < 13) continue;
        while (!queue.empty()) {
            const auto reference = queue.takeReference(queue.backlog(start));
            if (reference) require(sequential.decode(*reference).has_value(), "Decode the reference on the comparison path");
            const auto target = queue.pop();
            const auto expected = sequential.decode(target);
            const auto actual = decodeForPresentation(paced, target, reference);
            require(expected && actual && expected->pixels && actual->pixels
                && std::equal(expected->pixels.get(), expected->pixels.get() + pixels.size(), actual->pixels.get()),
                "Every displayed picture matches sequential H.264 decoding through and after a burst");
        }
    }
}

static void checkBurstRecovery(int burstSize)
{
    using Clock = std::chrono::steady_clock;
    const auto period = std::chrono::duration_cast<Clock::duration>(1s) / 60;
    auto now = Clock::time_point{1s};
    PresentationQueue queue;
    int received = 0;
    const auto append = [&] {
        EncodedVideoFrame frame{1280, 720, {std::byte{1}}};
        frame.timing.number = ++received;
        frame.timing.receivedAt = now;
        queue.push(std::move(frame));
    };
    for (int i = 0; i < burstSize; ++i) append();
    int last = 0;
    bool skipped = false;
    int omitted = 0;
    for (int tick = 0; !queue.empty(); ++tick) {
        const auto reference = queue.takeReference(queue.backlog(now));
        const auto target = queue.pop();
        if (reference) {
            require(!skipped && reference->timing.number == last + 1, "Leave an ordinary step between single omissions");
            ++omitted;
        }
        require(target.timing.number == last + (reference ? 2 : 1), "Never jump across a run of queued pictures");
        skipped = reference.has_value();
        last = static_cast<int>(target.timing.number);
        queue.committed(now, 60, 0);
        now += period;
        if (tick < 90) append();
        if (tick == 60) require(queue.backlog(now) <= 67ms, "Recover during continuous 60 Hz playback");
    }
    require(last == received && omitted > 0 && omitted < burstSize, "Drain a burst and keep the last picture");
}

void checkPresentationQueue()
{
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::time_point{1s};
    PresentationQueue queue;
    const auto append = [&](int number, int gap = 0) {
        EncodedVideoFrame frame{1280, 720, {std::byte{1}}};
        frame.timing.number = number;
        frame.timing.receivedAt = start;
        frame.timing.host.emplace().sourceGapMs = gap;
        queue.push(std::move(frame));
    };
    const auto take = [&](Clock::time_point now, int skipped, int expected) {
        const auto reference = queue.takeReference(queue.backlog(now));
        require(int(reference.has_value()) == skipped && queue.front().timing.number == expected,
            "Select the correct display target and preserve every reference");
        if (reference) require(reference->timing.number == expected - 1, "Decode the omitted frame in order");
        queue.pop();
    };
    // At frame 19784 the controller held nine pictures spanning 133 ms after a delivery gap.
    for (int id = 19776; id <= 19784; ++id) append(id);
    const auto burst = queue.takeReference(queue.backlog(start + 14ms));
    require(burst && burst->timing.number == 19776 && queue.front().timing.number == 19777,
        "A 133 ms burst must not jump eight pictures to frame 19784");
    queue.clear();
    append(1);
    append(2);
    append(3);
    take(start, 0, 1);
    queue.committed(start, 60, 0);
    require(queue.deadline(start + 1ms, 60, 0, start) < start + 12ms,
        "Use spare refreshes while two more pictures are queued");
    const auto delayed = queue.deadline(start + 1ms, 60, 0, start - 114ms);
    require(queue.size() == 2 && delayed > start + 1ms && delayed <= start + 5ms,
        "After a 114 ms GUI pause, catch up within a quarter period while preserving reference order");
    take(start + 16ms, 0, 2);
    require(queue.deadline(start + 1ms, 60, 0, start - 114ms) > start + 8ms,
        "Leave the last pair at the normal catch-up pace");
    take(start + 32ms, 0, 3);
    require(queue.empty(), "A three-frame arrival burst loses no pictures");
    for (int id = 4; id <= 9; ++id) append(id);
    take(start + 67ms, 0, 4);
    take(start + 90ms, 1, 6);
    take(start + 120ms, 0, 7);
    take(start + 500ms, 0, 8);
    take(start + 500ms, 0, 9);
    for (const int burstSize : {9, 12, 13, 20}) checkBurstRecovery(burstSize);
    queue.clear();
    for (int id = 1; id <= 20; ++id) append(id);
    require(queue.full(), "Bound compressed frame memory");
    queue.allowDecodeSkipping = false;
    for (int id = 1; id <= 20; ++id) take(start + 500ms, 0, id);
    queue.clear();
    for (int id = 1; id <= 5; ++id) append(id);
    take(start + 500ms, 0, 1);
    queue.allowDecodeSkipping = true;
    take(start + 500ms, 1, 3);
    queue.clear();
    require(queue.empty() && queue.deadline(start, 60, 0, start) == start,
        "Clearing a stream cancels both old output and timing");
    queue.committed(start, 90, 0);
    const auto next90 = queue.deadline(start + 1ms, 90, 0, start);
    require(next90 > start + 1ms && next90 <= start + 11ms,
        "A ready 90 FPS picture is due within one period without a window sync callback");
    queue.clear();
    queue.committed(start, 60, 0);
    require(queue.deadline(start, 60, 20, start) == start + 18ms,
        "Follow the measured source interval when available");
    require(queue.deadline(start + 1s, 60, 0, start + 1s) < start + 1s,
        "Resume after idle without a startup buffer");
    for (int delay : {33, 34, 66, 67, 68, 120, 121}) {
        queue.clear();
        append(1, 16);
        append(2, 16);
        append(3, 16);
        const int skipped = delay > 120 ? 1 : 0;
        take(start + std::chrono::milliseconds(delay), skipped, 1 + skipped);
    }
    queue.clear();
    queue.committed(start, 60, 0);
    append(1);
    require(queue.deadline(start + 1ms, 60, 0, start) <= start + 13ms,
        "When the following frame is already queued, use an earlier refresh without skipping");
    queue.clear();
    for (int id = 1; id <= 5; ++id) append(id);
    take(start + 70ms, 0, 1);
    take(start + 80ms, 1, 3);
    queue.clear();
    for (int id = 1; id <= 4; ++id) append(id);
    take(start + 150ms, 1, 2);
    take(start + 160ms, 0, 3);
    take(start + 170ms, 0, 4);
    for (const int fps : {30, 60, 90, 120, 144}) {
        queue.clear();
        const auto period = std::chrono::duration_cast<Clock::duration>(1s) / fps;
        const auto rounded = static_cast<int>(std::chrono::round<std::chrono::milliseconds>(period).count());
        for (int i = 0; i < fps * 10; ++i) {
            const auto arrived = start + period * i + (i % 2 ? 1ms : 0ms);
            EncodedVideoFrame frame{1280, 720, {std::byte{1}}};
            frame.frameRate = fps;
            frame.timing.number = i + 1;
            frame.timing.receivedAt = arrived;
            frame.timing.host.emplace().sourceGapMs = rounded;
            queue.push(std::move(frame));
            take(arrived, 0, i + 1);
            const auto due = queue.deadline(arrived, fps, rounded, arrived);
            require(due <= arrived && (i == 0 || due > arrived - period),
                "Normal cadence needs no extra frame of buffering or time drift");
            queue.committed(arrived, fps, rounded);
        }
    }
    for (int kind = 0; kind < 3; ++kind) {
        queue.clear();
        EncodedVideoFrame boundary{1280, 720, {std::byte{1}}};
        boundary.timing.number = 1;
        boundary.keyFrame = kind == 0;
        boundary.streamStart = kind == 1;
        boundary.ltrRecovery = kind == 2;
        queue.push(std::move(boundary));
        append(2);
        append(3);
        take(start + 500ms, 0, 1);
    }
    checkCatchUpPixels();
    std::cout << "Presentation queue: H.264 pixels, ordered, spare refresh, single omissions, continuous burst recovery and reset passed.\n";
}
}
