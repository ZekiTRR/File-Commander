#pragma once

#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QVector>

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>

namespace fc::win {

struct FileOpError
{
    unsigned long code = 0;
    QString message;
};

// Reports progress of one low-level call: bytes done so far and (when known)
// the total for the call. Returning false requests cancellation.
using ProgressFunction = std::function<bool(std::uint64_t doneBytes, std::uint64_t totalBytes)>;

// Copies one file through CopyFile2: long-path aware, preserves attributes and
// timestamps, and reports progress through the callback.
std::expected<void, FileOpError> copyFile(const QString& source, const QString& target, const ProgressFunction& progress);

struct StreamedCopyOptions
{
    std::uint64_t bytesPerSecond = 0; // 0 = unlimited (process-wide shared bucket)
    bool resume = true;               // resume from a <target>.fcpartial + journal after interruption
    bool copyAcl = false;             // apply the source security descriptor (owner/group/DACL) to the target, best effort
};

// Copies one file in chunks to "<target>.fcpartial" (rate-limited when
// bytesPerSecond > 0, resumable via a "<target>.fcjournal" sidecar naming the
// source identity (volume serial + file id), size/mtime, bytes done and a
// prefix sample hash), then atomically renames it over the target and copies
// attributes/timestamps. The partial file and journal are kept when the copy
// is cancelled or fails.
std::expected<void, FileOpError> copyFileStreamed(const QString& source, const QString& target,
                                                  const ProgressFunction& progress,
                                                  const StreamedCopyOptions& options = {});

// Moves one file or directory through MoveFileWithProgressW (cross-volume
// moves are allowed and internally copy).
std::expected<void, FileOpError> moveFile(const QString& source, const QString& target, const ProgressFunction& progress);

// Recursively deletes a file or directory (permanent, clears read-only).
// Reparse points (junctions/directory symlinks) are removed as links only:
// the target tree is never entered or modified. The progress callback is
// consulted after every removed entry; returning false aborts the walk and
// propagates as ERROR_REQUEST_ABORTED (entries already removed stay removed).
std::expected<void, FileOpError> deletePath(const QString& path, const ProgressFunction& progress);

// Sends the paths to the Recycle Bin through IFileOperation (STA thread).
std::expected<void, FileOpError> recyclePaths(const QStringList& paths);

struct FileTimesSpec
{
    std::optional<QDateTime> created;
    std::optional<QDateTime> modified;
    std::optional<QDateTime> accessed;
};

struct PathAttributes
{
    std::uint32_t attributes = 0;
    FileTimesSpec times;
};

// Reads Win32 attributes (GetFileAttributesExW) and creation/modification/
// access times (GetFileTime on a FILE_FLAG_BACKUP_SEMANTICS handle, so
// directories work as well as files).
std::expected<PathAttributes, FileOpError> getPathAttributes(const QString& path);

// Applies (current | setMask) & ~clearMask through SetFileAttributesW, but
// always preserves FILE_ATTRIBUTE_DIRECTORY and FILE_ATTRIBUTE_REPARSE_POINT
// from the current value regardless of the masks.
std::expected<void, FileOpError> setFileAttributes(const QString& path, std::uint32_t setMask, std::uint32_t clearMask);

// Replaces only the timestamps present in `times`; untouched fields keep
// their exact current FILETIME ticks.
std::expected<void, FileOpError> setFileTimes(const QString& path, const FileTimesSpec& times);

struct RecycledItem
{
    QString originalPath;
    QString parsingName;
    QDateTime dateDeleted;
    bool isDirectory = false;
    std::uint64_t size = 0;
};

// Lists Recycle Bin items (shell property store; see FileOps.cpp). When the
// shell cannot report an item's original path, a strictly validated $I*
// sidecar fallback is tried; if the original path still cannot be determined
// the whole listing fails with an explicit error instead of returning an
// item with a fabricated path.
std::expected<QVector<RecycledItem>, FileOpError> listRecycleBinItems();

// Restores the given Recycle Bin items (identified by parsingName) to the
// parent directory of their original location via IFileOperation. All
// requested items are attempted; the first failure encountered is returned.
std::expected<void, FileOpError> restoreRecycledItems(const QStringList& parsingNames);

// Permanently empties the Recycle Bin without showing a system confirmation
// or progress UI (callers confirm in their own dialog first).
std::expected<void, FileOpError> emptyRecycleBin();

// True for Win32 errors that are likely to clear on a short retry (sharing/
// lock violations and transient network errors). Conservative by design:
// ERROR_ACCESS_DENIED (5) and ERROR_DISK_FULL (112) are not transient here.
bool isTransientError(unsigned long code);

struct DataStream
{
    QString name; // e.g. ":$DATA" or ":zone.identifier:$DATA"
    std::uint64_t size = 0;
};

// Lists NTFS alternate data streams (metadata query).
std::expected<std::vector<DataStream>, FileOpError> listAlternateStreams(const QString& path);

// Overwrites the file with zeros, flushes and deletes it (one pass; not a DoD
// multi-pass wipe yet).
std::expected<void, FileOpError> wipeFile(const QString& path, const ProgressFunction& progress);

} // namespace fc::win
