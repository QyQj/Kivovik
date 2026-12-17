#include <windows.h>
#include <QGuiApplication>
#include <QIcon>
#include <QQuickStyle>
#include <QFontDatabase>
#include <QFont>

import std;
import kivovik.app;
import kivovik.video;

using kivovik::DesktopVideo;

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--probe-video-hardware") return DesktopVideo::probeHardware();
    QGuiApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    QGuiApplication::setWindowIcon(QIcon(QStringLiteral(":/assets/Kivovik.svg")));
    QQuickStyle::setStyle(QStringLiteral("FluentWinUI3"));
    QFont::insertSubstitution(QStringLiteral("Segoe Fluent Icons"), QStringLiteral("Segoe MDL2 Assets"));
    QFontDatabase::setApplicationFallbackFontFamilies(QChar::Script_Han, {QStringLiteral("Microsoft YaHei UI")});
    QCoreApplication::setOrganizationName(QStringLiteral("Kivovik"));
    QCoreApplication::setApplicationName(QStringLiteral("Kivovik"));
    QGuiApplication::setApplicationDisplayName(QStringLiteral("Kivovik · 回映"));
    try {
        return runInterface();
    } catch (const std::exception& error) {
        const auto message = QString::fromUtf8(error.what()).toStdWString();
        MessageBoxW(nullptr, message.c_str(), L"Kivovik · 回映", MB_ICONERROR);
        return 1;
    }
}
