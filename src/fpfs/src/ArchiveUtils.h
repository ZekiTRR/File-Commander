#pragma once

#include "fpfs/ArchiveProvider.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QString>

#include <cstdint>
#include <optional>

namespace fc::detail {

// Normalizes an archive-relative path: '\' becomes '/', leading "./" and '/'
// are stripped and "." components are dropped. Returns std::nullopt when the
// path is absolute (drive letter) or contains a ".." component. Empty input
// yields an empty string when allowEmpty is set (archive root), else nullopt.
[[nodiscard]] std::optional<QString> normalizeArchivePath(const QString& rawPath, bool allowEmpty = false);

// Decodes a raw archive name: UTF-8 when valid, otherwise the local 8-bit code
// page used by legacy ZIP/TAR tools.
[[nodiscard]] QString decodeArchiveName(QByteArrayView raw);

// Converts Unix epoch seconds to FILETIME ticks; 0 when out of range.
[[nodiscard]] std::int64_t filetimeTicksFromUnixSeconds(std::int64_t seconds) noexcept;

// Deterministic archive entry order: natural path order, exact path as tie-break.
[[nodiscard]] bool archiveEntryLess(const ArchiveEntry& lhs, const ArchiveEntry& rhs) noexcept;

// Validates a relative path before writing it below a target directory:
// no empty/"."/".." components, no ':' (drive or stream), no reserved device
// names and no trailing spaces or dots.
[[nodiscard]] bool isSafeRelativePath(const QString& path);

}  // namespace fc::detail
