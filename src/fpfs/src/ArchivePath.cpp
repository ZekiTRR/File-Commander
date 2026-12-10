#include "fpfs/ArchivePath.h"

#include "fpfs/ArchiveProvider.h"

#include <QStringList>

namespace fc {
namespace {

const QString archiveScheme = QStringLiteral("archive://");

}  // namespace

ArchiveLocation parseArchivePath(const QString& path)
{
    ArchiveLocation location;
    if (!path.startsWith(archiveScheme)) {
        return location;
    }
    const QStringList parts = path.mid(archiveScheme.size()).split(u'/', Qt::SkipEmptyParts);
    QString accumulated;
    for (qsizetype index = 0; index < parts.size(); ++index) {
        accumulated = index == 0 ? parts.at(index) : accumulated + u'/' + parts.at(index);
        if (ArchiveProvider::isSupportedArchive(accumulated)) {
            location.isArchive = true;
            location.archiveFile = accumulated;
            if (index + 1 < parts.size()) {
                location.inner = parts.mid(index + 1).join(u'/');
            }
            return location;
        }
    }
    return location;
}

QString makeArchivePath(const QString& archiveFile, const QString& inner)
{
    if (inner.isEmpty()) {
        return archiveScheme + archiveFile;
    }
    return archiveScheme + archiveFile + u'/' + inner;
}

}  // namespace fc
