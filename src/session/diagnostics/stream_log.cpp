module;
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QThreadPool>

export module kivovik.session:stream_log;
import std;
import kivovik.input;

namespace kivovik {
export QString streamLogFolder()
{
    const auto app = QCoreApplication::applicationName();
    if (app == QStringLiteral("Kivovik") || app == QStringLiteral("KivovikStream") || app == QStringLiteral("KivovikService"))
        return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/Kivovik/logs");
    const auto root = QCoreApplication::applicationDirPath() + QStringLiteral("/logs");
    return app == QStringLiteral("Kivovik.VideoTest")
        ? root + QStringLiteral("/video-test") : root;
}

namespace {
constexpr qint64 maxLogBytes = 1024 * 1024;
constexpr int maxHistoryFiles = 19;

bool rotateStreamLog(const QString& path)
{
    const auto archive = [&](int number) { return path + '.' + QString::number(number); };
    int slot = 1;
    while (slot < maxHistoryFiles && QFile::exists(archive(slot))) ++slot;
    if (QFile::exists(archive(slot)) && !QFile::remove(archive(slot))) return false;
    for (; slot > 1; --slot)
        if (!QFile::rename(archive(slot - 1), archive(slot))) return false;
    return QFile::rename(path, archive(1));
}

QString logFilePrefix()
{
    const auto app = QCoreApplication::applicationName();
    if (app == QStringLiteral("KivovikService")) return QStringLiteral("/service-");
    if (app == QStringLiteral("KivovikStream")) return QStringLiteral("/stream-");
    return QStringLiteral("/");
}

class StreamLogWriter {
public:
    StreamLogWriter() { thread.setMaxThreadCount(1); }

    template<class MakeLine>
    void append(bool host, const char* suffix, MakeLine makeLine)
    {
        // A slow disk must neither block streaming nor accumulate an unbounded backlog.
        if (pending.fetch_add(1) >= 128) {
            --pending;
            ++dropped;
            return;
        }
        thread.start([this, host, suffix, makeLine = std::move(makeLine)] {
            const auto completed = qScopeGuard([this] { --pending; });
            if (!QDir().mkpath(directory)) {
                qWarning() << "Cannot create stream log folder" << directory;
                return;
            }
            const auto path = prefix + (host ? QStringLiteral("host") : QStringLiteral("controller"))
                + QLatin1StringView(suffix) + QStringLiteral(".jsonl");
            QFile file(path);
            auto line = makeLine();
            const auto lost = dropped.load();
            if (lost > 0)
                line.prepend(QJsonDocument(QJsonObject{{"event", "log_overflow"}, {"lines", lost}}).toJson(QJsonDocument::Compact) + '\n');
            const auto size = file.size();
            if (size > 0 && size + line.size() > maxLogBytes && !rotateStreamLog(path)) {
                qWarning() << "Cannot rotate stream log" << path;
                return;
            }
            if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) {
                qWarning() << "Cannot open stream log" << path << file.errorString();
                return;
            }
            if (file.write(line) != line.size() || !file.flush()) qWarning() << "Cannot write stream log" << path;
            else dropped -= lost;
        });
    }

private:
    std::atomic<int> pending = 0;
    std::atomic<int> dropped = 0;
    const QString directory = streamLogFolder();
    const QString prefix = directory + logFilePrefix();
    QThreadPool thread;
};

std::unique_ptr<StreamLogWriter[]> writers;
QJsonObject displayRefresh;
}

export QJsonObject displayRefreshSettings() { return displayRefresh; }

export void startStreamLogs(QJsonObject display)
{
    displayRefresh = std::move(display);
    writers = std::make_unique<StreamLogWriter[]>(4);
}

export void stopStreamLogs()
{
    // Pool destruction drains queued writes before the cached directories go away.
    writers.reset();
    displayRefresh = {};
}

export void recordStreamEvent(bool host, const std::string& id, QJsonObject event)
{
    if (!writers) return;
    event.insert("time", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    event.insert("session", QString::fromStdString(id));
    writers[0].append(host, "", [event = std::move(event)] {
        return QJsonDocument(event).toJson(QJsonDocument::Compact) + '\n';
    });
}

void appendMousePackets(bool host, std::function<QByteArray()> makeLines)
{
    if (writers) writers[3].append(host, host ? "-mouse-wire" : "-mouse", std::move(makeLines));
}

export class MouseTimingLog {
    using Clock = std::chrono::steady_clock;
    struct Row {
        MouseInjection move;
        qint64 dtUs, queueUs, toSendUs, totalUs;
        std::uint32_t generation, rxSeq;
    };
    QString session;
    Clock::time_point previous{};
    std::vector<Row> rows;
    bool usedWindows{}, usedHid{};

public:
    explicit MouseTimingLog(const std::string& id) : session(QString::fromStdString(id)) {}
    ~MouseTimingLog() { flush(); }
    MouseTimingLog(const MouseTimingLog&) = delete;
    MouseTimingLog& operator=(const MouseTimingLog&) = delete;

    // Record each actual backend once per grant. A multi-monitor grant can use both.
    void noteBackend(InputBackend backend)
    {
        if (backend != InputBackend::windows && backend != InputBackend::umdf) return;
        const auto hid = backend == InputBackend::umdf;
        if (!std::exchange(hid ? usedHid : usedWindows, true))
            recordStreamEvent(true, session.toStdString(), {{"event", "input_backend"}, {"backend", hid ? "umdf2" : "SendInput"}});
    }

    void add(const MouseInjection& move, const ReceivedInput& event, Clock::time_point start, Clock::time_point end)
    {
        constexpr auto us = std::chrono::microseconds(1);
        rows.push_back({move, previous == Clock::time_point{} ? -1 : (move.started - previous) / us,
                        (start - event.queuedAt) / us, (move.started - start) / us, (end - start) / us,
                        event.modeGeneration, event.rxSeq});
        previous = move.started;
        if (rows.size() >= 128 || previous - rows.front().move.started >= std::chrono::milliseconds(250)) flush();
    }

    void flush()
    {
        if (rows.empty()) return;
        if (!writers) {
            rows.clear();
            return;
        }
        const auto now = Clock::now();
        const auto utc = QDateTime::currentMSecsSinceEpoch();
        writers[2].append(true, "-mouse", [data = std::exchange(rows, {}), id = session, now, utc] {
            QByteArray lines;
            for (const auto& row : data) {
                const auto& m = row.move;
                const auto kind = m.kind == InputKind::rawTurn ? "raw" :
                    m.kind == InputKind::cursorDelta ? "cursor" : "relative";
                QJsonObject item{{"session", id}, {"kind", kind}, {"dx", m.dx}, {"dy", m.dy},
                    {"utcUs", utc * 1000 - (now - m.started) / std::chrono::microseconds(1)},
                    {"generation", qint64(row.generation)}, {"rxSeq", qint64(row.rxSeq)},
                    {"dtUs", row.dtUs}, {"queueUs", row.queueUs}, {"toSendUs", row.toSendUs},
                    {"costUs", m.costUs}, {"totalUs", row.totalUs}, {"count", int(m.count)}, {"sent", int(m.sent)}};
                if (m.backend == InputBackend::windows) item.insert("backend", "SendInput");
                if (m.backend == InputBackend::umdf) item.insert("backend", "umdf2");
                lines += QJsonDocument(item).toJson(QJsonDocument::Compact) + '\n';
            }
            return lines;
        });
    }
};

// Local times are relative to trace start. The last take field echoes a peer packet timestamp.
export class UdpTimingLog {
    using Clock = std::chrono::steady_clock;
    struct Row {
        const char* event;
        int count;
        std::array<qint64, 15> fields;
    };
    bool host;
    QString session;
    Clock::time_point origin, lastFlush, lastTick;
    qint64 batch = 0;
    std::vector<Row> rows;

public:
    UdpTimingLog(bool incoming, const std::string& id, Clock::time_point start)
        : host(incoming), session(QString::fromStdString(id)), origin(start), lastFlush(start), lastTick(start) {}
    ~UdpTimingLog() { flush(); }
    UdpTimingLog(const UdpTimingLog&) = delete;
    UdpTimingLog& operator=(const UdpTimingLog&) = delete;

    qint64 us(Clock::time_point t) const
    {
        return std::chrono::duration_cast<std::chrono::microseconds>(t - origin).count();
    }

    template<class... Values>
    void add(const char* event, Values... values)
    {
        rows.push_back({event, sizeof...(values), {static_cast<qint64>(values)...}});
        if (rows.size() >= 2048) flush();
    }

    void tick(Clock::time_point now)
    {
        if (now - lastTick >= std::chrono::milliseconds(10)) add("loop_gap", us(lastTick), us(now));
        lastTick = now;
        if (now - lastFlush >= std::chrono::seconds(1)) {
            flush();
            lastFlush = now;
        }
    }

private:
    void flush()
    {
        if (rows.empty()) return;
        if (!writers) return;
        writers[1].append(host, "-udp", [data = std::exchange(rows, {}), id = session, serial = ++batch] {
            QJsonArray records;
            for (const auto& row : data) {
                QJsonArray item{QString::fromLatin1(row.event)};
                for (int i = 0; i < row.count; ++i) item.append(row.fields[i]);
                records.append(item);
            }
            QJsonObject event{{"event", "udp_timing"}, {"format", 1}, {"session", id}, {"batch", serial}, {"rows", records}};
            return QJsonDocument(event).toJson(QJsonDocument::Compact) + '\n';
        });
    }
};
}
