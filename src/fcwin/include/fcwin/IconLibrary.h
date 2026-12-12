#pragma once

#include <QIcon>
#include <QList>
#include <QString>

namespace fc::win {

// Icon sources supported for custom button/file icons:
//  - libraries: ".icl", ".dll", ".exe" (icon resources parsed directly:
//    PE RT_GROUP_ICON/RT_ICON trees and classic NE/16-bit resource
//    tables, addressed by zero-based group index) and ".ico"
//    (multi-image files, index 0 is the whole file);
//  - single images: ".png", ".jpg", ".jpeg", ".bmp", ".svg"
//    (index ignored, always 0).
[[nodiscard]] bool isIconLibraryFile(const QString& path);

// Number of icons in the file (0 when unsupported or unreadable).
// Single-image files report 1 when decodable.
[[nodiscard]] int iconLibraryCount(const QString& path);

// Loads one icon by zero-based index. requestedSize <= 0 asks for the
// system default size. Returns a null QIcon on failure.
[[nodiscard]] QIcon loadLibraryIcon(const QString& path, int index, int requestedSize = 0);

// Up to maxCount icons scaled for picker previews.
[[nodiscard]] QList<QIcon> loadLibraryPreviewIcons(const QString& path, int maxCount, int pixelSize = 32);

} // namespace fc::win
