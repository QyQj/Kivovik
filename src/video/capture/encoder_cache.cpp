module;
#include <dxgi1_2.h>
#include <winrt/base.h>
#include <QDir>
#include <QFile>
#include <QLoggingCategory>
#include <QSaveFile>

module kivovik.video:encoder_cache;

import std;
import kivovik.video;
import :d3d11_encoder;

namespace kivovik {
class EncoderCache {
    std::mutex mutex_;
    QString file_;
    QString activeKey_;
    unsigned activeFlags_ = 0;
    bool partial_ = false;

    static constexpr unsigned native444 = 8, h264Roi = 16, hevcRoi = 32;
    static_assert(!(allVideoCodecs & (native444 | h264Roi | hevcRoi)));

    // The isolated encoder checks use the default D3D11 hardware adapter.
    static QString adapterKey(HardwarePath& path)
    {
        winrt::com_ptr<IDXGIFactory1> factory;
        winrt::com_ptr<IDXGIAdapter1> adapter;
        DXGI_ADAPTER_DESC1 desc{};
        LARGE_INTEGER version{};
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), factory.put_void()))
            || FAILED(factory->EnumAdapters1(0, adapter.put()))
            || FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
            || FAILED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version)) || !version.QuadPart)
            return {};
        path = hardwarePath(desc.VendorId);
        return QStringLiteral("v2/" KIVOVIK_VERSION "/%1/%2/%3/%4/%5")
            .arg(desc.VendorId).arg(desc.DeviceId).arg(desc.SubSysId).arg(desc.Revision).arg(version.QuadPart);
    }

    static void apply(VideoCapabilities& caps, unsigned flags)
    {
        caps.hardwareCodecs = flags & allVideoCodecs;
        caps.nativeHevc444 = flags & native444;
        caps.canUseH264Roi = flags & h264Roi;
        caps.canUseHevcRoi = flags & hevcRoi;
    }

    bool load(const QString& key, HardwarePath path)
    {
        if (key == activeKey_) return true;
        QFile data(file_);
        if (!data.open(QIODevice::ReadOnly) || data.size() > 256) return false;
        const auto fields = data.readAll().split('\n');
        if (fields.size() != 2 || fields.front() != key.toUtf8()) return false;
        bool valid = false;
        const auto flags = fields.back().toUInt(&valid);
        if (!valid || !(flags & allVideoCodecs) || (flags & ~(allVideoCodecs | native444 | h264Roi | hevcRoi))
            || ((flags & native444) && (path != HardwarePath::nativeGpu || !(flags & codecBit(VideoCodec::hevc))))
            || ((flags & h264Roi) && (path != HardwarePath::amf || !(flags & codecBit(VideoCodec::h264))))
            || ((flags & hevcRoi) && (path != HardwarePath::amf || !(flags & codecBit(VideoCodec::hevc)))))
            return false;
        activeKey_ = key;
        activeFlags_ = flags;
        partial_ = false;
        qInfo("Video encoder cache loaded");
        return true;
    }

    void store(const QString& key, const VideoCapabilities& caps, bool complete)
    {
        activeKey_ = key;
        activeFlags_ = caps.hardwareCodecs | (caps.nativeHevc444 ? native444 : 0)
            | (caps.canUseH264Roi ? h264Roi : 0) | (caps.canUseHevcRoi ? hevcRoi : 0);
        // Let the first connection use the successful checks without repeating a timeout.
        partial_ = !complete;
        if (partial_) return;
        QSaveFile data(file_);
        const auto contents = key.toUtf8() + '\n' + QByteArray::number(activeFlags_);
        if (!data.open(QIODevice::WriteOnly) || data.write(contents) != contents.size() || !data.commit())
            qWarning("Cannot save video encoder cache: %s", qPrintable(data.errorString()));
    }

public:
    void configure(const std::wstring& directory)
    {
        std::scoped_lock lock(mutex_);
        activeKey_.clear();
        file_.clear();
        if (directory.empty()) return;
        QDir dir(QString::fromStdWString(directory));
        if (dir.mkpath(".")) file_ = dir.filePath("video-encoders.cache");
        else qWarning("Cannot create video encoder cache directory");
    }

    template<class Check>
    void resolve(VideoCapabilities& caps, std::optional<HardwarePath> capturePath, Check check, std::stop_token stop = {})
    {
        // A connection arriving during warm-up shares the in-flight work.
        std::scoped_lock lock(mutex_);
        HardwarePath path{};
        const auto key = file_.isEmpty() ? QString{} : adapterKey(path);
        if (key.isEmpty() || (capturePath && *capturePath != path)) {
            if (capturePath) check(caps, *capturePath, stop);
            return;
        }
        if (load(key, path)) {
            apply(caps, activeFlags_);
            if (partial_ && capturePath) activeKey_.clear();
            return;
        }
        const bool complete = check(caps, path, stop);
        if ((complete || !capturePath) && caps.hardwareCodecs && !stop.stop_requested() && adapterKey(path) == key)
            store(key, caps, complete);
    }

    void invalidate()
    {
        std::scoped_lock lock(mutex_);
        if (activeKey_.isEmpty()) return;
        activeKey_.clear();
        if (QFile::exists(file_) && !QFile::remove(file_))
            qWarning("Cannot clear video encoder cache");
    }
};

EncoderCache& encoderCache()
{
    static EncoderCache cache;
    return cache;
}
}
