#pragma once

#include "fccore/CancelToken.h"
#include "fccore/DirectorySnapshot.h"

#include <QString>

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

// Reads a directory tree recursively (for Flat/Branch listings). Entry names
// are paths relative to `directory` with '/' separators (e.g. "sub/file.txt");
// subdirectory entries themselves are included. Symlinked directories are
// listed but not descended into. Unreadable subdirectories are skipped; a
// failure to read the root directory itself is propagated as an error.
[[nodiscard]] std::expected<DirectorySnapshotPtr, WinError> readDirectoryRecursive(
    const QString& directory, const CancelToken& cancel = {});

} // namespace fc::win
