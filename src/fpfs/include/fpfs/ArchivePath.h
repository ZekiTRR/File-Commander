#pragma once

#include <QString>

namespace fc {

// A virtual path inside an archive, encoded as
// "archive://<local archive file>/<inner path>".
//
// The scheme is kept intact through navigation; QDir::cleanPath must never see
// it because it would collapse the "//".
struct ArchiveLocation
{
    bool isArchive = false;
    QString archiveFile;
    QString inner;
};

// Parses an "archive://" path. The first path component whose extension names a
// supported archive format terminates the archive file name; everything after
// it is the inner path. Returns isArchive == false when the scheme is missing
// or no component names a supported archive.
[[nodiscard]] ArchiveLocation parseArchivePath(const QString& path);

// Builds "archive://<archiveFile>" or "archive://<archiveFile>/<inner>".
[[nodiscard]] QString makeArchivePath(const QString& archiveFile, const QString& inner);

}  // namespace fc
