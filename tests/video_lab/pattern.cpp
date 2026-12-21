module;
#include <QPainter>
#include <QImage>
#include <QDateTime>

module video_lab.pattern;
import kivovik.video;
import std;

namespace lab {
std::vector<std::uint32_t> pattern(kivovik::DisplayResolution size, int fps, std::uint64_t sequence)
{
    const auto [w, h] = size;
    std::vector<std::uint32_t> pixels(w * h);
    QImage image(reinterpret_cast<uchar*>(pixels.data()), w, h, QImage::Format_RGB32);
    const auto phase = sequence % (fps * 12);
    const bool still = phase >= fps * 10;
    const double time = std::min<double>(phase, fps * 10) / fps;
    QPainter p(&image);
    p.scale(w / 1280., h / 720.);
    p.fillRect(0, 0, 1280, 720, time < 6 ? QColor(15, 27, 47) : QColor(53, 22, 65));
    p.setPen(QColor(255, 255, 255, 25));
    for (int x = 0; x < 1280; x += 40) p.drawLine(x, 0, x, 720);
    for (int y = 0; y < 720; y += 40) p.drawLine(0, y, 1280, y);
    constexpr std::array<QRgb, 8> bars{0xf5f5f5, 0xffdb4b, 0x3be5ee, 0x40dc91, 0xe75fd4, 0xf9545d, 0x4466f4, 0x10131a};
    for (int i = 0; i < 8; ++i) p.fillRect(56 + i * 146, 136, 146, 144, QColor::fromRgb(bars[i]));
    for (int x = 56; x < 1224; ++x)
        p.fillRect(x, 288, 1, 44, (x / (1 + (x - 56) / 292)) % 2 ? Qt::red : Qt::blue);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(53, 226, 196));
    p.drawEllipse(QPointF(640 + 530 * std::sin(3.1 * time), 458 + 66 * std::cos(6.2 * time)), 45, 45);
    QFont font("Consolas");
    font.setPixelSize(35);
    font.setBold(true);
    p.setFont(font);
    p.setPen(Qt::white);
    p.drawText(56, 88, QStringLiteral("KIVOVIK    /    %1").arg(still ? "STATIC" : "MOTION"));
    p.drawText(875, 88, QStringLiteral("%1 x %2").arg(w).arg(h));
    font.setPixelSize(24);
    p.setFont(font);
    p.drawText(56, 642, QStringLiteral("FRAME  %1      %2").arg(sequence, 7, 10, QChar('0'))
        .arg(QDateTime::currentDateTime().toString("HH:mm:ss.zzz")));
    p.setPen(QColor(80, 230, 220));
    p.drawText(730 + int(std::sin(time) * 130), 642, QStringLiteral("细线与文字   RGB   0123456789"));
    p.end();
    return pixels;
}
}
