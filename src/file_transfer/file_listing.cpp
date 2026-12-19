module;
#include <QStandardPaths>
#include <QString>
#include <QtLogging>

module kivovik.session:file_listing;

import :file_paths;
import :file_progress;
import kivovik.files;
import std;

namespace kivovik::files {
std::wstring folderLocation(QStandardPaths::StandardLocation location)
{
    const auto path = QStandardPaths::writableLocation(location);
    if (path.isEmpty()) return {};
    try {
        return Directory(path).path.toStdWString();
    } catch (const std::runtime_error& failure) {
        qWarning("Skipping file shortcut %d: %s", int(location), failure.what());
        return {};
    }
}

FileListing browse(const QString& path, bool openDesktop, bool includeLocations, const Progress& progress)
{
    FileListing result;
    if (includeLocations || openDesktop) result.desktop = folderLocation(QStandardPaths::DesktopLocation);
    if (includeLocations) {
        result.home = folderLocation(QStandardPaths::HomeLocation);
        result.downloads = folderLocation(QStandardPaths::DownloadLocation);
        result.documents = folderLocation(QStandardPaths::DocumentsLocation);
        result.pictures = folderLocation(QStandardPaths::PicturesLocation);
        result.entries = fixedDrives();
        for (const auto& drive : result.entries) result.drives.push_back(drive.name);
    }
    if (openDesktop && !result.desktop.empty()) {
        try {
            result.entries = list(Directory(QString::fromStdWString(result.desktop)), progress);
            result.path = result.desktop;
            return result;
        } catch (const std::runtime_error& failure) {
            progress.checkpoint();
            qWarning("Cannot list the desktop, showing drives: %s", failure.what());
            result.desktop.clear();
        }
    }
    if (openDesktop || path.isEmpty()) {
        if (!includeLocations) result.entries = fixedDrives();
    } else {
        const Directory directory(path);
        result.path = directory.path.toStdWString();
        result.entries = list(directory, progress);
    }
    return result;
}
}
