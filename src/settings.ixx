module;
#include <QSettings>
#include <QStandardPaths>

export module kivovik.settings;

import std;
import kivovik.input;

namespace kivovik {

export void configureUserData()
{
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation));
}

export QSettings openClientPreferences()
{
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("Kivovik"), QStringLiteral("Kivovik"));
}

export GameTurnMode readGameTurnMode(const QSettings& preferences)
{
    const auto value = preferences.value("input/gameTurnMode").toInt();
    return value == std::to_underlying(GameTurnMode::controllerCurve)
        ? GameTurnMode::controllerCurve : defaultGameTurnMode;
}

export QString bootProfilePath()
{
    return QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\KivovikService");
}

export QSettings openDeviceProfile(const QString& profile)
{
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("Kivovik"), profile);
}
}
