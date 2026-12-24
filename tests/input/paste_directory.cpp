#include <QCoreApplication>
#include <QTimer>

import std;
import kivovik.paste_directory;
import kivovik.tests;

namespace kivovik::tests {
void checkPasteDirectory()
{
    using namespace std::string_view_literals;
    const auto pump = [](auto condition, std::chrono::seconds timeout = 2s) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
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

    PasteDirectory directory;
    auto blocked = std::make_shared<std::binary_semaphore>(0);
    auto started = std::make_shared<std::atomic_bool>();
    auto attempts = std::make_shared<std::atomic_int>();
    std::vector<std::wstring> replies;
    const auto complete = [&](std::wstring path) {
        replies.push_back(std::this_thread::get_id() == ui ? path : L"wrong thread");
    };
    const auto retry = [attempts](auto pinned) {
        ++*attempts;
        return std::to_wstring(pinned);
    };
    directory.request(42, [=](auto) {
        *started = true;
        return std::wstring(blocked->try_acquire_for(12s) ? L"stale" : L"timeout");
    }, [] { return true; }, [&](std::wstring) { replies.push_back(L"replaced"); });
    pump([&] { return started->load(); });
    const auto requested = std::chrono::steady_clock::now();
    directory.request(73, retry, [] { return true; }, complete);
    pump([&] { return !replies.empty(); }, 7s);
    require(std::chrono::steady_clock::now() - requested >= 4s
            && replies == std::vector<std::wstring>{L""} && !*attempts,
            "Report the current deadline once without starting another blocked worker");
    directory.request(81, retry, [] { return true; }, complete);
    blocked->release();
    pump([&] { return replies.size() >= 2; });
    require(replies == std::vector<std::wstring>{L"", L"81"} && *attempts == 1,
            "Retry after timeout ignores both the stale result and the expired replacement");
}
}
