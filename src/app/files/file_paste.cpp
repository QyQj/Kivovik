module;
#include <windows.h>
#include <QObject>

module kivovik.clipboard_sync:file_paste;

import std;
import kivovik.session;
import kivovik.paste_directory;
import kivovik.shell_folder;

namespace kivovik {
// Only a remote selection needs a local shortcut outside the remote window.
class FilePaste final : public QObject {
    static inline thread_local FilePaste* current = nullptr;
    HHOOK hook = nullptr;
    bool pressed = false;
    DWORD sequence = 0;
    FileRequest download;
    PasteDirectory directory;

    static LRESULT CALLBACK route(int code, WPARAM message, LPARAM data)
    {
        if (code == HC_ACTION && current && reinterpret_cast<KBDLLHOOKSTRUCT*>(data)->vkCode == 'V'
            && current->consume(message == WM_KEYDOWN || message == WM_SYSKEYDOWN)) return 1;
        return CallNextHookEx(nullptr, code, message, data);
    }

    bool consume(bool down)
    {
        if (pressed) {
            pressed = down;
            return true;
        }
        const auto held = [](int key) { return GetAsyncKeyState(key) < 0; };
        if (!down || !held(VK_CONTROL) || held(VK_SHIFT) || held(VK_MENU) || held(VK_LWIN) || held(VK_RWIN)
            || sequence != GetClipboardSequenceNumber()) return false;
        const auto view = files::shellView();
        if (!view) return false;
        pressed = true;
        directory.request(view, files::shellDirectory, [this, view, stamp = sequence] {
            return hook && stamp == sequence && stamp == GetClipboardSequenceNumber()
                && view == files::shellView();
        }, [this](std::wstring path) {
            auto task = download;
            task.localDirectory = std::move(path);
            start(std::move(task));
        });
        return true;
    }

public:
    std::function<void(FileRequest)> start;

    ~FilePaste() override { clear(); }

    void clear()
    {
        directory.cancel();
        if (hook) UnhookWindowsHookEx(std::exchange(hook, nullptr));
        if (current == this) current = nullptr;
        pressed = false;
        download = {};
    }

    bool listen(ClipboardContent content, DWORD stamp)
    {
        clear();
        sequence = stamp;
        download = {.operation = FileOperation::download, .names = std::move(content.files),
                    .target = FileTarget::foreground, .clipboardRevision = content.revision};
        hook = SetWindowsHookExW(WH_KEYBOARD_LL, route, GetModuleHandleW(nullptr), 0);
        if (hook) current = this;
        return hook != nullptr;
    }
};
}