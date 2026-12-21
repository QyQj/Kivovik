module;
#include <windows.h>
#include <QObject>
#include <QString>
#include <QTimer>

module kivovik.remote_input:keyboard;

import std;
import kivovik.input;
import kivovik.keyboard_route;

namespace kivovik {

// Qt's GUI thread owns the hook and its message loop. Only a confirmed, foreground
// capture may consume events. A release invalidates all still-queued deliveries.
class KeyboardCapture : public QObject {
public:
    std::function<void(InputEvent)> forward;
    std::function<void(bool)> local;
    std::function<bool()> pasteFiles;
    bool pasting = false;

    bool handlePaste(unsigned vk, bool down, bool shortcut)
    {
        if (vk != 'V') return false;
        if (pasting) {
            pasting = down;
            return true;
        }
        pasting = down && shortcut && pasteFiles();
        return pasting;
    }
    int mode = 0;

    ~KeyboardCapture() override { detach(); }

    bool ready() const { return armed; }
    bool hooked() const { return hook && armed; }
    bool held() const { return keys.held(); }
    bool localHold(unsigned vk, bool down) { return keys.localHold(vk, down); }

    void release()
    {
        armed = false;
        pasting = false;
        ++generation;
        activeWindow = nullptr;
        if (!held()) {
            detach();
        } else {
            // Swallow trailing releases, but secure desktops can consume the key-up entirely.
            QTimer::singleShot(400, this, [this, epoch = generation] {
                if (!armed && generation == epoch) detach();
            });
        }
    }

    void activate(HWND window, bool fullScreen, QString& notice)
    {
        if (armed || hook || !window || GetForegroundWindow() != window) return;
        // Repeats of a key pressed before capture belong to the local desktop.
        std::bitset<256> down;
        for (int key = VK_BACK; key < 256; ++key)
            down[key] = (GetAsyncKeyState(key) & 0x8000) != 0;
        if (!keys.begin(down)) return;
        armed = true;
        activeWindow = window;
        if (mode == 2 || (mode == 1 && !fullScreen)) return;
        current = this;
        hook = SetWindowsHookExW(WH_KEYBOARD_LL, route, GetModuleHandleW(nullptr), 0);
        if (!hook) {
            current = nullptr;
            notice = QStringLiteral("无法启用系统快捷键透传，当前仅转发窗口按键。");
        }
    }

private:
    static inline thread_local KeyboardCapture* current = nullptr;
    HWND activeWindow = nullptr;
    HHOOK hook = nullptr;
    KeyboardRoute keys;
    bool armed = false;
    unsigned generation = 0;

    void detach()
    {
        if (hook) UnhookWindowsHookEx(std::exchange(hook, nullptr));
        if (current == this) current = nullptr;
        keys = {};
    }

    static LRESULT CALLBACK route(int code, WPARAM message, LPARAM data)
    {
        if (code == HC_ACTION && current && current->consume(*reinterpret_cast<KBDLLHOOKSTRUCT*>(data),
                message == WM_KEYDOWN || message == WM_SYSKEYDOWN)) return 1;
        return CallNextHookEx(nullptr, code, message, data);
    }

    bool consume(const KBDLLHOOKSTRUCT& key, bool down)
    {
        const auto [decision, scan] = keys.decide(key.vkCode, key.scanCode, key.flags & LLKHF_EXTENDED,
                                                  down, armed && GetForegroundWindow() == activeWindow);
        if (decision == KeyRoute::local) return false;
        if (decision == KeyRoute::swallow) {
            if (!held()) QTimer::singleShot(0, this, [this] { if (!armed && !held()) detach(); });
            return true;
        }
        const bool toggle = decision == KeyRoute::fullScreen;
        if (decision == KeyRoute::release || toggle) {
            armed = false;
            QMetaObject::invokeMethod(this, [this, toggle, epoch = ++generation] {
                if (generation == epoch) local(toggle);
            }, Qt::QueuedConnection);
            return true;
        }
        const auto vk = key.vkCode;
        const bool paste = vk == 'V' && keys.pasteShortcut();
        QMetaObject::invokeMethod(this, [this, vk, paste, scan, down, epoch = generation] {
            if (epoch == generation && armed && GetForegroundWindow() == activeWindow && !handlePaste(vk, down, paste))
                forward({down ? InputKind::keyDown : InputKind::keyUp, scan});
        }, Qt::QueuedConnection);
        return true;
    }
};

}
