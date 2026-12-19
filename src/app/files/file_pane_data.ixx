module;
#include <QLocale>
#include <QStringList>
#include <QVariant>

export module kivovik.file_pane_data;

import kivovik.files;
import std;

namespace kivovik {
export struct FilePaneData {
    QString path;
    QVariantList entries;
    QVariantMap locations;
    bool loaded = false;

    FilePaneData() = default;

    explicit FilePaneData(const FileListing& listing, QVariantMap previous)
        : path(QString::fromStdWString(listing.path)), locations(std::move(previous)), loaded(true)
    {
        const QLocale locale;
        entries.reserve(listing.entries.size());
        for (const auto& file : listing.entries) {
            entries.append(QVariantMap{{"name", QString::fromStdWString(file.name)}, {"folder", file.directory},
                                       {"size", file.directory ? QString{} : locale.formattedDataSize(file.size)}});
        }
        QStringList drives;
        if (!listing.drives.empty()) {
            for (const auto& root : listing.drives) drives.append(QString::fromStdWString(root));
            locations = {{"drives", drives}, {"desktop", QString::fromStdWString(listing.desktop)},
                         {"home", QString::fromStdWString(listing.home)}, {"downloads", QString::fromStdWString(listing.downloads)},
                         {"documents", QString::fromStdWString(listing.documents)}, {"pictures", QString::fromStdWString(listing.pictures)}};
        } else if (!listing.desktop.empty()) {
            // Older peers disclose the desktop and drives only when those locations are opened.
            locations.insert("desktop", path);
        } else if (path.isEmpty()) {
            for (const auto& drive : listing.entries) drives.append(QString::fromStdWString(drive.name));
            locations.insert("drives", drives);
        }
    }

    bool refreshLocations(const QString& next) const { return !loaded || next.isEmpty() || next == path; }
};
}
