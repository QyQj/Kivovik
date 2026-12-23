#include <QCoreApplication>
#include <QTimer>

import std;
import kivovik.paste_directory;
import kivovik.tests;

namespace kivovik::tests {
void checkPasteDirectory()
{
    using namespace std::string_view_literals;
    const auto pump = [](auto condition) {
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (!condition() && std::chrono::steady_clock::now() < deadline) {
            QCoreApplication::processEvents();
            std::this_thread::sleep_for(2ms);
        }
        require(condition(), "Process UI events during folder resolution");
    };
    const auto ui = std::this_thread::get_id();
    for (const auto scenario : {"valid"sv, "session"sv, "clipboard"sv, "window"sv, "replace"sv, "close"sv}) {
        auto directory = std::make_unique<PasteDirectory>();
        auto entered = std::make_shared<std::atomic_bool>();
        auto finished = std::make_shared<std::atomic_bool>();
        auto release = std::make_shared<std::binary_semaphore>(0);
        unsigned stamp = 11;
        std::uintptr_t view = 42;
        std::vector<std::wstring> transfers;
        directory->request(view, [=](std::uintptr_t pinned) {
            *entered = pinned == 42 && std::this_thread::get_id() != ui;
            const bool released = release->try_acquire_for(3s);
            *finished = true;
            return std::wstring(released ? L"selected" : L"timeout");
        }, [&] {
            return stamp == 11 && view == 42 && std::this_thread::get_id() == ui;
        }, [&](std::wstring path) {
            transfers.push_back(std::this_thread::get_id() == ui ? path : L"wrong thread");
        });
        pump([&] { return entered->load(); });
        bool tick = false;
        QTimer::singleShot(0, directory.get(), [&] { tick = true; });
        pump([&] { return tick; });
        if (scenario == "session") directory->cancel();
        if (scenario == "clipboard") ++stamp;
        if (scenario == "window") ++view;
        if (scenario == "replace") {
            directory->request(73, [](auto pinned) { return std::to_wstring(pinned); }, [] { return true; },
                               [&](std::wstring path) { transfers.push_back(path); });
        }
        if (scenario == "close") directory.reset();
        require(!*finished, "UI and shutdown do not wait for Explorer");
        release->release();
        pump([&] { return finished->load(); });
        if (scenario == "replace" || scenario == "valid") pump([&] { return !transfers.empty(); });
        const auto until = std::chrono::steady_clock::now() + 100ms;
        pump([&] { return std::chrono::steady_clock::now() >= until; });
        std::vector<std::wstring> expected;
        if (scenario == "valid") expected.push_back(L"selected");
        if (scenario == "replace") expected.push_back(L"73");
        require(transfers == expected, "Only a current paste can start a transfer");
    }
}
}
