module;
#include <QDir>
#include <QFile>
#include <QSettings>

export module kivovik.settings;

import std;

namespace kivovik {

export QSettings openClientPreferences(const QString& directory, const QString& userDirectory = {})
{
    const QDir original(directory);
    const QDir folder(userDirectory.isEmpty() ? directory : userDirectory);
    const auto current = folder.filePath(QStringLiteral("Kivovik.ini"));
    if (!QFile::exists(current)) {
        const auto previous = original.filePath(original.exists("Kivovik.ini") ? "Kivovik.ini" : "EjyRDP.ini");
        if (QFile::exists(previous) && (!folder.mkpath(".") || !QFile::copy(previous, current)))
            throw std::runtime_error("无法导入旧版设置，请检查 Kivovik.ini 的写入权限。");
    }
    return QSettings(current, QSettings::IniFormat);
}

export QString bootProfilePath()
{
    return QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\KivovikService");
}

export QSettings openDeviceProfile(const QString& profile)
{
    const auto exists = [&](const QString& organization) {
        const QSettings settings(QSettings::IniFormat, QSettings::UserScope, organization, profile);
        return QFile::exists(settings.fileName());
    };
    // 已配对的设备沿用同一份密钥和授权，避免撤销权限后另一份副本仍允许访问。
    const auto current = QStringLiteral("Kivovik");
    const auto previous = QStringLiteral("EjyRDP");
    const bool usePrevious = !exists(current) && exists(previous);
    return QSettings(QSettings::IniFormat, QSettings::UserScope, usePrevious ? previous : current, profile);
}
}
