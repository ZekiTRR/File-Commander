#pragma once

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

} // namespace fc::win
