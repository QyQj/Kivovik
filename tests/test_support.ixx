module;
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>

export module kivovik.tests;

import std;
import kivovik.session;

export extern "C" void checkV2RoiRefiner();
export extern "C" void checkV2Drs();

export namespace kivovik::tests {
using namespace std::chrono_literals;

void checkSettings();
void checkLocalAudio();
void checkAudioLoopback(bool throughSession = false);
void checkAudioSessions();
audio::DeviceStats playThroughSession(std::span<const audio::Frame> frames, const std::function<void()>& monitor);
void checkInputLanes();
void checkGameMouseMotion();
void checkAutomaticPointerMode();
void checkPresentationQueue();
void checkKeyboardRoute();
void checkPasteDirectory();
void checkVideoLabResult();
void checkAmdSync();
void checkConnectionMetrics();
void checkRateGuidance();
void checkClipboard();
void checkFileDrag();
void checkFileTransfer();
void checkV2WireCrypto();
void checkV2FecPmtu();
void checkV2EjyCc();
void checkNeutralText(bool softwareOnly);
void checkV2CodecBackends();
void checkV2CapturePipeline();
void checkV2HwCodecs();
void checkRefinementSamples(VideoCodec codec);
bool checkHardwareDesktop(bool chroma444, VideoCodec codec, bool switchToDxgi, bool exerciseMotion);
void checkDisplayTextures(const EncodedVideoFrame& red, const EncodedVideoFrame& blue);
void checkSessionLifecycle();
void checkSessionReconnect();
void checkInputRejection();
void checkDefaultAuthorization();
void checkLockedDesktop();
void checkChromaSession();
void checkDesktopStartup(bool stalledHardware, std::optional<VideoSettings> refreshSettings = {});
void checkBackgroundHost();

std::uint16_t freePort();
void connectAndAuthorize(Session& controller, Session& host, std::uint16_t port, bool firstPair);
void capture(Session& controller, Session& host);

void require(bool condition, const char* operation)
{
    if (!condition) throw std::runtime_error(operation);
}

template<class Check>
void waitFor(Session& controller, Session& host, Check check, const char* operation, bool updateController = true)
{
    const auto deadline = std::chrono::steady_clock::now() + 8s;
    while (std::chrono::steady_clock::now() < deadline) {
        QCoreApplication::processEvents();
        if (updateController) controller.update();
        host.update();
        if (check()) return;
        std::this_thread::sleep_for(2ms);
    }
    std::wcerr << L"Controller: " << controller.status().message
               << L"\nHost: " << host.status().message << L'\n';
    throw std::runtime_error(operation);
}

void visitSessionLog(const QString& name, const QString& session, auto visit)
{
    const QDir logs(QCoreApplication::applicationDirPath() + "/logs");
    require(logs.entryList({name, name + ".*"}, QDir::Files).size() <= 20, "Retain at most 20 segments per stream");
    const auto sessionBytes = session.toUtf8();
    for (int part = 19; part >= 0; --part) {
        QFile file(logs.filePath(part ? name + '.' + QString::number(part) : name));
        if (!file.open(QIODevice::ReadOnly)) continue;
        require(file.size() <= 1024 * 1024, "Fit complete log records in 1 MiB segments");
        while (!file.atEnd()) {
            const auto line = file.readLine();
            if (!line.contains(sessionBytes)) continue;
            const auto row = QJsonDocument::fromJson(line).object();
            if (row["session"] == session) visit(row);
        }
    }
}
}
