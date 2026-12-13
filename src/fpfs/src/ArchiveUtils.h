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

// Decodes a raw archive name using the CP437 code page: bytes 0x80-0xFF map
// through the CP437 -> Unicode table, plain ASCII passes through unchanged.
// This is the ZIP interpretation for names without the UTF-8 flag
// (general-purpose bit 11); it does not depend on the system locale.
[[nodiscard]] QString decodeCp437Name(QByteArrayView raw);

// Decodes a raw archive name when the container carries no explicit UTF-8
// flag (TAR, RAR, ISO, CAB and legacy ZIP entries): valid UTF-8 is decoded
// as UTF-8 (TAR/Rock Ridge writers emit UTF-8), anything else falls back
// to CP437 instead of the system locale (QString::fromLocal8Bit).
[[nodiscard]] QString decodeArchiveName(QByteArrayView raw);

// Flag-aware decoding: with the UTF-8 flag set the name is UTF-8 (as
// before); without it the name is CP437, per the ZIP specification.
[[nodiscard]] QString decodeArchiveName(QByteArrayView raw, bool utf8NameFlag);

// Converts Unix epoch seconds to FILETIME ticks; 0 when out of range.
[[nodiscard]] std::int64_t filetimeTicksFromUnixSeconds(std::int64_t seconds) noexcept;

// Deterministic archive entry order: natural path order, exact path as tie-break.
[[nodiscard]] bool archiveEntryLess(const ArchiveEntry& lhs, const ArchiveEntry& rhs) noexcept;

// Validates a relative path before writing it below a target directory:
// no empty/"."/".." components, no ':' (drive or stream), no reserved device
// names and no trailing spaces or dots.
[[nodiscard]] bool isSafeRelativePath(const QString& path);

}  // namespace fc::detail
