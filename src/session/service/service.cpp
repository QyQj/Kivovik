module;
#include <QObject>
#include <QThread>

module kivovik.session;

import :capture_worker;
import :service_loop;
import std;

namespace kivovik {

struct SessionService::Impl {
    QThread sessionThread;
    QThread captureThread;
    CaptureWorker* captureWorker;
    SessionLoop* loop;
    std::mutex sessionLifetimeMutex;
    Session* inputSession = nullptr;
    std::wstring name;
    std::string id;

    Impl(std::wstring profile, Playback::Submit submit, FrameSource source, VideoCapabilities sourceCapabilities,
         AuthorizationPolicy policy = AuthorizationPolicy::automatic)
        : captureWorker(new CaptureWorker(std::move(source), std::move(sourceCapabilities))),
          loop(new SessionLoop(*captureWorker))
    {
        captureWorker->moveToThread(&captureThread);
        QObject::connect(&captureThread, &QThread::finished, captureWorker, &QObject::deleteLater);
        loop->moveToThread(&sessionThread);
        QObject::connect(&sessionThread, &QThread::finished, loop, &QObject::deleteLater);
        captureThread.start();
        sessionThread.start();
        try {
            wait([&] {
                loop->start(std::move(profile), std::move(submit), policy);
                inputSession = &*loop->session;
                name = loop->session->computerName();
                id = loop->session->deviceId();
            });
        } catch (...) {
            stop();
            throw;
        }
    }

    ~Impl() { stop(); }

    template<class Action>
    void wait(Action action)
    {
        std::exception_ptr failure;
        QMetaObject::invokeMethod(loop, [&] {
            try {
                action();
            } catch (...) {
                failure = std::current_exception();
            }
        }, Qt::BlockingQueuedConnection);
        if (failure) std::rethrow_exception(failure);
    }

    void stop()
    {
        {
            std::lock_guard lock(sessionLifetimeMutex);
            inputSession = nullptr;
        }
        wait([this] { loop->stop(); });
        // Capture completions can still post to the session loop until the capture thread exits.
        captureThread.quit();
        captureThread.wait();
        sessionThread.quit();
        sessionThread.wait();
    }
};

SessionService::SessionService(std::wstring profile, Playback::Submit submit, FrameSource source,
                               VideoCapabilities sourceCapabilities)
    : impl(std::make_unique<Impl>(std::move(profile), std::move(submit), std::move(source),
                                  std::move(sourceCapabilities))) {}

SessionService::SessionService(AuthorizationPolicy policy, std::wstring ticket)
    : impl(std::make_unique<Impl>(std::move(ticket), Playback::Submit{}, FrameSource{}, VideoCapabilities{}, policy)) {}

SessionService::~SessionService() = default;
const std::wstring& SessionService::computerName() const { return impl->name; }
const std::string& SessionService::deviceId() const { return impl->id; }

void SessionService::sendInput(InputEvent event, RawMouseSample raw)
{
    std::lock_guard lock(impl->sessionLifetimeMutex);
    if (impl->inputSession) impl->inputSession->sendInput(event, raw);
}

void SessionService::post(Command command)
{
    auto* loop = impl->loop;
    QMetaObject::invokeMethod(loop, [loop, command = std::move(command)] {
        command(*loop->session);
    }, Qt::QueuedConnection);
}

SessionStatus SessionService::call(Command command)
{
    SessionStatus status;
    impl->wait([&] {
        auto& session = *impl->loop->session;
        command(session);
        impl->loop->publish();
        status = session.status();
    });
    return status;
}

void SessionService::onUpdate(std::function<void()> notify)
{
    auto* loop = impl->loop;
    QMetaObject::invokeMethod(loop, [loop, notify = std::move(notify)]() mutable {
        loop->observe(std::move(notify));
    }, Qt::QueuedConnection);
}

ControllerProgress& SessionService::controllerProgress() { return impl->captureWorker->controller; }

SessionSnapshot SessionService::takeUpdate() { return impl->loop->takeUpdate(); }

void SessionService::requestDesktopFrame(bool receive)
{
    auto* loop = impl->loop;
    if (loop->requestFrame(receive))
        QMetaObject::invokeMethod(loop, [loop] { loop->publish(); }, Qt::QueuedConnection);
}

SessionSnapshot SessionService::snapshot(bool receiveFrame)
{
    SessionSnapshot snapshot;
    impl->wait([&] {
        auto& loop = *impl->loop;
        snapshot.status = loop.session->status();
        snapshot.captureError = loop.captureError;
        snapshot.videoEncoder = loop.videoEncoder;
        if (receiveFrame) snapshot.frame = loop.session->takeDesktopFrame();
    });
    return snapshot;
}
}
