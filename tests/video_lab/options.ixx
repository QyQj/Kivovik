module;
#include <QStringList>

export module video_lab.options;
export import video_lab.adapters;
export import kivovik.session;
import std;

namespace lab {
using namespace kivovik;

export struct Options {
    std::vector<Adapter> adapters = enumerateAdapters();
    int encoder = 0;
    int decoder = 0;
    VideoSettings video{.display = {1280, 720}, .preference = EncoderPreference::hardware};
    bool fixedBitrate = false;
    bool gpuInput = false;
    bool swapTiming = false;
    bool hostOnly = false;
    bool autoStart = false;
    bool client = false;
    int seconds = 0;
    int port = 49761;
    std::string peer;

    VideoDeviceInfo deviceInfo(bool sending) const
    {
        const int selected = sending ? encoder : decoder;
        const auto& gpu = adapters[selected];
        return {selected, gpu.luid, gpu.vendor, gpu.name, sending ? gpu.encoder : L"D3D11VA", video};
    }

    int index(const QString& id) const
    {
        for (int i = 0; i < int(adapters.size()); ++i) {
            if (id == QString::number(i) || id == QString::fromStdString(adapters[i].vendor)
                || id == QStringLiteral("luid-%1").arg(adapters[i].luid)) return i;
        }
        throw std::runtime_error("未找到指定显卡 " + id.toStdString());
    }

    void configure(int enc, int dec, const QString& codec, const QString& size, int fps, int mbps, bool paired, bool fixed, bool gpu)
    {
        if (enc < 0 || dec < 0 || std::max(enc, dec) >= int(adapters.size()))
            throw std::invalid_argument("请选择可用的硬件显卡");
        encoder = enc;
        decoder = dec;
        if (codec == "h264") video.codec = VideoCodec::h264;
        else if (codec == "hevc") video.codec = VideoCodec::hevc;
        else if (codec == "av1") video.codec = VideoCodec::av1;
        else throw std::invalid_argument("编码格式应为 h264、hevc 或 av1");
        const auto dimensions = size.split('x');
        if (dimensions.size() != 2 || !validVideoSize(dimensions[0].toInt(), dimensions[1].toInt()))
            throw std::invalid_argument("分辨率应为有效的偶数宽高，例如 1280x720");
        video.display = {dimensions[0].toInt(), dimensions[1].toInt()};
        video.frameRate = fps;
        video.chroma444 = paired;
        fixedBitrate = fixed;
        gpuInput = gpu;
        if (mbps < 1 || mbps > 100) throw std::invalid_argument("码率范围为 1–100 Mbps");
        video.bitrate = mbps * 1'000'000u;
        if (!validVideoSettings(video)) throw std::invalid_argument("帧率范围为 15–144 FPS");
    }

    QStringList clientArguments(const std::string& hostId) const
    {
        const auto size = video.display;
        return {"--client", "--port", QString::number(port), "--peer", QString::fromStdString(hostId),
            "--encoder", QStringLiteral("luid-%1").arg(adapters[encoder].luid),
            "--gpu", QStringLiteral("luid-%1").arg(adapters[decoder].luid),
            "--codec", video.codec == VideoCodec::h264 ? "h264" : video.codec == VideoCodec::hevc ? "hevc" : "av1",
            "--size", QStringLiteral("%1x%2").arg(size.width).arg(size.height),
            "--fps", QString::number(video.frameRate), "--mbps", QString::number(video.bitrate / 1'000'000),
            "--seconds", QString::number(seconds)};
    }
};
}

export extern "C++" int runHost(lab::Options options);
export extern "C++" int runClient(const lab::Options& options);
