#pragma once

#include <QImage>
#include <QString>
#include <QStringView>

namespace fc::win {

// Shell icon for a file extension (no disk access) or for a directory.
// Safe to call from worker threads; initializes COM per thread as needed.
[[nodiscard]] QImage shellIconForExtension(QStringView extension, bool directory, int pixelSize);

// Shell icon for a concrete path (used for .exe/.ico/.lnk/.dll where the
// per-file icon differs from the extension default).
[[nodiscard]] QImage shellIconForPath(const QString& path, int pixelSize);

// Shell thumbnail (image preview) for a concrete path, falling back to an
// empty image when no thumbnail provider is available.
[[nodiscard]] QImage shellThumbnailForPath(const QString& path, int pixelSize);

// The shell's stock Recycle Bin icon (Windows 11 artwork on current systems).
[[nodiscard]] QImage recycleBinIcon(int pixelSize);

} // namespace fc::win
