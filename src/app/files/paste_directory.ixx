module;
#include <QDeadlineTimer>
#include <QTimer>

export module kivovik.paste_directory;

import std;

namespace kivovik {
export class PasteDirectory final : public QObject {
    std::uint64_t generation = 0;
    std::future<std::wstring> result;

    void poll(std::uint64_t ticket, QDeadlineTimer deadline, std::function<std::wstring()> resolve,
              std::function<bool()> current, std::function<void(std::wstring)> ready)
    {
        if (generation != ticket || !current()) return;
        if (deadline.hasExpired()) {
            ready({});
            return;
        }

        // Never accumulate blocked COM threads. A newer paste waits for the old query
        // to return, then replaces its result without using it.
        if (!result.valid() || result.wait_for(std::chrono::seconds::zero()) == std::future_status::ready) {
            if (!resolve) {
                ready(result.get());
                return;
            }
            // The worker owns only its arguments. Destroying a packaged_task future never joins it.
            std::packaged_task<std::wstring()> lookup(std::exchange(resolve, {}));
            result = lookup.get_future();
            try {
                std::thread(std::move(lookup)).detach();
            } catch (const std::system_error& error) {
                qWarning("Cannot start folder lookup: %s", error.what());
                ready({});
                return;
            }
        }
        QTimer::singleShot(25, this, [this, ticket, deadline, resolve = std::move(resolve),
                                     current = std::move(current), ready = std::move(ready)]() mutable {
            poll(ticket, deadline, std::move(resolve), std::move(current), std::move(ready));
        });
    }

public:
    void cancel() { ++generation; }

    void request(std::uintptr_t view, std::function<std::wstring(std::uintptr_t)> resolve,
                 std::function<bool()> current, std::function<void(std::wstring)> ready)
    {
        QTimer::singleShot(0, this, [this, ticket = ++generation, deadline = QDeadlineTimer(5000),
                                    lookup = [view, resolve = std::move(resolve)] { return resolve(view); },
                                    current = std::move(current), ready = std::move(ready)]() mutable {
            poll(ticket, deadline, std::move(lookup), std::move(current), std::move(ready));
        });
    }
};
}
