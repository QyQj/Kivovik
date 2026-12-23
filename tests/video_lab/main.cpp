#include <QCommandLineParser>
#include <QGuiApplication>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSettings>
#include <QTemporaryDir>

import std;
import kivovik.session;
import kivovik.display_refresh;
import video_lab.options;

int main(int argc, char** argv)
{
    std::optional<kivovik::DisplayRefresh> refresh;
    if (qEnvironmentVariableIsSet("KIVOVIK_CURSOR_DXGI")) refresh = kivovik::configureDisplayRefresh();
    QGuiApplication app(argc, argv);
    app.setApplicationName("Kivovik.VideoTest");
    QQuickStyle::setStyle("FluentWinUI3");
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D11);
    QCommandLineParser cli;
    cli.addHelpOption();
    cli.addOptions({
        {"loopback", "按参数启动本机双进程回环"},
        {"host", "只启动发送端，等待手动配对"},
        {"client", "只启动接收端，连接本机"},
        {"gpu", "当前端显卡，可用 intel、nvidia、amd 或列表编号", "id", "0"},
        {"encoder", "回环编码显卡", "id"},
        {"decoder", "回环解码显卡", "id"},
        {"codec", "h264 / hevc / av1", "codec", "h264"},
        {"size", "模拟画面尺寸", "WxH", "1280x720"},
        {"fps", "帧率上限", "fps", "60"},
        {"mbps", "码率上限", "Mbps", "12"},
        {"swap-timing", "输出接收端换帧序号和单调时钟微秒数"},
        {"gpu-pattern", "在编码显卡上直接绘制测试画面"},
        {"fixed-bitrate", "发送端始终使用 --mbps 指定的编码目标码率"},
        {"444", "启用双子帧 4:4:4"},
        {"port", "本机控制端口", "port", "49761"},
        {"seconds", "首帧后自动结束，0 表示持续运行", "seconds", "0"},
        {"peer", "回环发送端设备标识", "id"}
    });
    cli.process(app);
    try {
        const kivovik::SessionRuntime runtime(refresh);
        QTemporaryDir profile;
        if (!profile.isValid()) throw std::runtime_error("无法创建临时配对目录");
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, profile.path());
        lab::Options options;
        options.swapTiming = cli.isSet("swap-timing");
        options.client = cli.isSet("client");
        options.hostOnly = cli.isSet("host");
        options.autoStart = options.hostOnly || cli.isSet("loopback");
        if (int(options.client) + options.hostOnly + cli.isSet("loopback") > 1)
            throw std::invalid_argument("启动模式冲突");
        options.port = cli.value("port").toInt();
        bool ok = false;
        options.seconds = cli.value("seconds").toInt(&ok);
        if (!ok || options.seconds < 0 || options.seconds > 86400 || options.port < 1 || options.port > 65535)
            throw std::invalid_argument("端口或测试时长无效");
        options.peer = cli.value("peer").toStdString();
        if (options.client || options.autoStart) {
            const auto enc = options.index(cli.value(cli.isSet("encoder") ? "encoder" : "gpu"));
            const auto dec = options.index(cli.value(cli.isSet("decoder") ? "decoder" : "gpu"));
            options.configure(enc, dec, cli.value("codec"), cli.value("size"), cli.value("fps").toInt(),
                cli.value("mbps").toInt(), cli.isSet("444"), cli.isSet("fixed-bitrate"), cli.isSet("gpu-pattern"));
        }
        return options.client ? runClient(options) : runHost(std::move(options));
    } catch (const std::exception& e) {
        std::cerr << e.what() << std::endl;
        return 1;
    }
}
