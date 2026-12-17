#pragma once

#include "fccore/CancelToken.h"
#include "fccore/DirectorySnapshot.h"

#include <QString>

#include <cstddef>
#include <cstdint>
#include <expected>

namespace fc::win {

struct WinError
{
    unsigned long code = 0;
    QString message;
};

// Reads one directory synchronously into an immutable snapshot.
// Callers on the UI thread must run it through the task scheduler / worker pool.
[[nodiscard]] std::expected<DirectorySnapshotPtr, WinError> readDirectory(const QString& directory);

// Same as readDirectory(), but polls `cancel` while enumerating (at least
// every 256 FindNextFile records), so a superseded navigation abandons the
// loop within a few hundred entries instead of finishing the whole listing.
// A separate entry point rather than a defaulted parameter: existing callers
// take the ADDRESS of readDirectory (QtConcurrent::run(&win::readDirectory,
// path)), and any readDirectory overload set would make that ill-formed.
[[nodiscard]] std::expected<DirectorySnapshotPtr, WinError> readDirectoryWithCancel(
    const QString& directory, const CancelToken& cancel);

// Explicit policy for readDirectoryRecursiveDetailed(). The defaults preserve
// the historical behaviour of readDirectoryRecursive().
struct RecursiveReadOptions
{
    // Hard cap on collected entries so a pathological tree cannot grow the
    // snapshot without limit. 0 means "no explicit cap" (unbounded).
    std::size_t maxTotalEntries = 250000;

    // False (default): junction/symlink directories are listed but never
    // descended into. True: they are descended into, guarded by a visited
    // set of directory identities (FILE_ID, canonical path as fallback) so
    // a reparse loop contributes each target directory at most once.
    bool followReparsePoints = false;
};

struct RecursiveReadResult
{
    DirectorySnapshotPtr snapshot;
    // True when collection stopped early because maxTotalEntries was hit
    // while entries or subdirectories still remained unread. The snapshot
    // then holds a prefix of the tree, not the whole tree.
    bool truncated = false;
};

// Reads a directory tree recursively (for Flat/Branch listings). Entry names
// are paths relative to `directory` with '/' separators (e.g. "sub/file.txt");
// subdirectory entries themselves are included. Unreadable subdirectories are
// skipped; a failure to read the root directory itself is propagated as an
// error. Reparse-point directories and the entry cap follow `options`;
// truncation is reported in the result instead of being silently dropped.
[[nodiscard]] std::expected<RecursiveReadResult, WinError> readDirectoryRecursiveDetailed(
    const QString& directory, const CancelToken& cancel = {}, const RecursiveReadOptions& options = {});

// Compatibility wrapper with the historical signature and defaults. It
// discards the truncation flag (a warning is logged instead); callers that
// must distinguish a partial snapshot from a complete one should use
// readDirectoryRecursiveDetailed().
[[nodiscard]] std::expected<DirectorySnapshotPtr, WinError> readDirectoryRecursive(
    const QString& directory, const CancelToken& cancel = {});

// Cheap change stamp for a local directory (its last-write FILETIME ticks,
// obtained with a single GetFileAttributesExW call). Directory last-write time
// changes when direct children are created, renamed or deleted, so comparing
// stamps detects external structural changes without enumerating the folder.
// Returns 0 when the directory does not exist or cannot be queried.
[[nodiscard]] std::uint64_t directoryChangeStamp(const QString& directory);

} // namespace fc::win
