module;
#include <QByteArray>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>

module kivovik.session:mouse_packets;

import std;
import kivovik.input;
import :stream_log;

namespace kivovik {
namespace {
class MousePacketLog {
    using Clock = std::chrono::steady_clock;
    bool host;
    QString session;
    std::vector<MousePacket> rows;
    Clock::time_point lastRaw{};

public:
    MousePacketLog(bool incoming, const std::string& id) : host(incoming), session(QString::fromStdString(id)) {}
    ~MousePacketLog() { flush(); }

    void add(const MousePacket& packet)
    {
        rows.push_back(packet);
        if (rows.size() >= 128 || packet.at - rows.front().at >= std::chrono::milliseconds(250)
            || packet.stage == MousePacket::Stage::repeat || packet.stage == MousePacket::Stage::fence) flush();
    }

private:
    void flush()
    {
        if (rows.empty()) return;
        const auto now = Clock::now();
        const auto utc = QDateTime::currentMSecsSinceEpoch();
        const auto previous = lastRaw;
        for (const auto& p : rows) if (p.raw.captured != Clock::time_point{}) lastRaw = p.raw.captured;
        appendMousePackets(host,
            [data = std::exchange(rows, {}), id = session, now, utc, previous, incoming = host] {
                constexpr auto us = std::chrono::microseconds(1);
                constexpr std::array names{"raw", "tx", "repeat", "rx", "fence"};
                auto prior = previous;
                QByteArray lines;
                for (const auto& p : data) {
                    using Stage = MousePacket::Stage;
                    QJsonObject item{{"session", id}, {"stage", names[std::to_underlying(p.stage)]},
                        {"generation", qint64(p.generation)}, {"atUs", p.at.time_since_epoch() / us},
                        {"utcUs", utc * 1000 - (now - p.at) / us}};
                    if (p.stage != Stage::raw) item.insert(incoming ? "rxSeq" : "txSeq", qint64(p.seq));
                    if (p.stage == Stage::tx) {
                        item.insert("dx", p.dx);
                        item.insert("dy", p.dy);
                    }
                    if (p.error) item.insert("sendError", p.error);
                    if (p.raw.captured != Clock::time_point{}) {
                        item.insert("rawDx", p.raw.dx);
                        item.insert("rawDy", p.raw.dy);
                        item.insert("messageMs", qint64(p.raw.messageMs));
                        item.insert("rawUs", p.raw.captured.time_since_epoch() / us);
                        item.insert("rawDtUs", prior == Clock::time_point{} ? -1 : (p.raw.captured - prior) / us);
                        prior = p.raw.captured;
                    }
                    lines += QJsonDocument(item).toJson(QJsonDocument::Compact) + '\n';
                }
                return lines;
            });
    }
};
}

MousePacketHandler traceMousePackets(bool incoming, const std::string& id)
{
    return [log = std::make_shared<MousePacketLog>(incoming, id)](const MousePacket& packet) { log->add(packet); };
}
}
