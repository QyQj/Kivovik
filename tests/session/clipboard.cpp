module kivovik.tests;

import std;
import kivovik.session;

namespace kivovik::tests {
void checkClipboard()
{
    Session controller(L"clipboard-controller");
    Session host(L"clipboard-host", [](InputEvent) { return true; }, AuthorizationPolicy::explicitApproval);
    const auto port = freePort();
    require(host.setListening(true, port, ListenScope::loopback), "Listen for clipboard exchange");
    host.setAudioSharing(false);
    connectAndAuthorize(controller, host, port, true);
    const auto a = controller.status().clipboardSession;
    const auto b = host.status().clipboardSession;
    require(a && b && !host.takeClipboard() && !controller.takeClipboard(),
            "Negotiate clipboard sync without exchanging existing contents");

    const auto expect = [&](Session& receiver, ClipboardFormat format, const std::string& bytes) {
        std::optional<ClipboardContent> result;
        waitFor(controller, host, [&] {
            result = receiver.takeClipboard();
            return result.has_value();
        }, "Receive an entire clipboard item");
        require(result->format == format && result->bytes == bytes && !receiver.takeClipboard(),
                "Deliver the exact clipboard bytes once");
    };

    const std::string text = "远程剪贴板 🎨\r\n\t" + std::string(100'000, 'a');
    require(controller.sendClipboard(a, {ClipboardFormat::text, text}), "Send UTF-8 before input capture");
    expect(host, ClipboardFormat::text, text);
    std::string image(640'000, '\0');
    for (std::size_t i = 0; i < image.size(); ++i) image[i] = char(i % 256);
    require(host.sendClipboard(b, {ClipboardFormat::png, image}), "Send binary image blocks in reverse");
    expect(controller, ClipboardFormat::png, image);

    require(!host.sendClipboard(b, {ClipboardFormat::text, {}})
            && !host.sendClipboard(b, {ClipboardFormat::text, std::string(maxClipboardTextBytes + 1, 'x')}),
            "Reject empty and oversized items without truncation");
    require(controller.sendClipboard(a, {ClipboardFormat::png, image})
            && controller.sendClipboard(a, {ClipboardFormat::text, "newer"}),
            "Replace a partially sent image");
    expect(host, ClipboardFormat::text, "newer");

    require(host.sendClipboard(b, {ClipboardFormat::text, "host"})
            && controller.sendClipboard(a, {ClipboardFormat::text, "controller"}),
            "Copy on both peers before either reads the other");
    expect(host, ClipboardFormat::text, "controller");
    require(!controller.takeClipboard(), "Both endpoints prefer the controller on a tie");
    require(host.sendClipboard(b, {ClipboardFormat::text, "next"}), "Copy again after concurrent changes");
    expect(controller, ClipboardFormat::text, "next");

    require(controller.sendClipboard(a, {ClipboardFormat::png, image}), "Start one final image transfer");
    controller.disconnect();
    waitFor(controller, host, [&] { return host.status().state == SessionState::idle; }, "Close clipboard session");
    require(!host.takeClipboard() && !controller.takeClipboard()
            && !host.sendClipboard(b, {ClipboardFormat::text, "offline"}),
            "Discard partial data and reject further changes on disconnect");
}
}
