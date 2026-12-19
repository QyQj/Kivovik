export module kivovik.clipboard_sync;

import std;
import kivovik.session;

namespace kivovik {
export class ClipboardSync {
public:
    ClipboardSync(SessionService& service, std::function<void(FileRequest)> transfer);
    bool pasteFiles();
    ~ClipboardSync();

    void setSession(const SessionStatus& status);
    void receive(ClipboardContent content);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
