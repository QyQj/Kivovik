#include <windows.h>
#include <QGuiApplication>
#include <QIcon>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QQuickStyle>
#include <QFontDatabase>
#include <QFont>

import std;
import kivovik.session;
import kivovik.startup;
import kivovik.app;
import kivovik.display_refresh;
import kivovik.video;

using kivovik::DesktopVideo;

int main(int argc, char** argv)
{
    if (argc >= 2 && std::string_view(argv[1]) == "--probe-video-hardware")
        return DesktopVideo::probeHardware(argc == 3 ? argv[2] : "wgc");

    if (argc >= 2 && std::string_view(argv[1]) == "--host-settings") {
        QCoreApplication app(argc, argv);
        QCoreApplication::setLibraryPaths({QCoreApplication::applicationDirPath()});
        try {
            kivovik::applyHostSettings(std::span(argv + 2, argc - 2));
            return 0;
        } catch (const std::exception& error) {
            const auto reason = QString::fromUtf8(error.what()).toStdWString();
            MessageBoxW(nullptr, reason.c_str(), L"Kivovik · 系统设置", MB_ICONERROR);
            return 1;
        }
    }

    const bool signIn = argc == 2 && std::string_view(argv[1]) == "--after-sign-in";
    const bool upgrade = argc >= 2 && std::string_view(argv[1]) == "--after-upgrade";
    if (signIn && !kivovik::startup::trayStartupEnabled()) return 0;
    if (upgrade) {
        try {
            if (argc != 3 || !kivovik::startup::canResumeTray(argv[2])) return 1;
        } catch (const std::exception& error) {
            qWarning("Cannot verify the original tray account: %s", error.what());
            return 1;
        }
    }
    const bool background = signIn || upgrade;

    const auto instance = CreateMutexW(nullptr, FALSE, L"Global\\Kivovik.Application");
    const auto instanceError = GetLastError();
    if (!instance) {
        const auto message = std::format(L"无法创建单实例锁（Windows 错误 {}）。", instanceError);
        MessageBoxW(nullptr, message.c_str(), L"Kivovik · 回映", MB_ICONERROR);
        return 1;
    }
    const auto closeInstance = qScopeGuard([instance] { CloseHandle(instance); });
    if (instanceError == ERROR_ALREADY_EXISTS) {
        if (!background) restoreExistingInstance();
        return 0;
    }

    const auto refresh = kivovik::configureDisplayRefresh();
    QGuiApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    QGuiApplication::setWindowIcon(QIcon(QStringLiteral(":/assets/Kivovik.svg")));
    QQuickStyle::setStyle(QStringLiteral("FluentWinUI3"));
    QFont::insertSubstitution(QStringLiteral("Segoe Fluent Icons"), QStringLiteral("Segoe MDL2 Assets"));
    QFontDatabase::setApplicationFallbackFontFamilies(QChar::Script_Han, {QStringLiteral("Microsoft YaHei UI")});
    QCoreApplication::setOrganizationName(QStringLiteral("Kivovik"));
    QCoreApplication::setApplicationName(QStringLiteral("Kivovik"));
    QCoreApplication::setApplicationVersion(QStringLiteral(KIVOVIK_VERSION));
    QGuiApplication::setApplicationDisplayName(QStringLiteral("Kivovik · 回映"));
    try {
        const kivovik::SessionRuntime runtime(refresh);
        auto encoders = DesktopVideo::prepareEncoders(
            QStandardPaths::writableLocation(QStandardPaths::CacheLocation).toStdWString());
        return runInterface(background);
    } catch (const std::exception& error) {
        const auto message = QString::fromUtf8(error.what()).toStdWString();
        MessageBoxW(nullptr, message.c_str(), L"Kivovik · 回映", MB_ICONERROR);
        return 1;
    }
}
