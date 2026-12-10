#pragma once

#include <QString>
#include <QStringList>

#include <cstdint>
#include <expected>
#include <functional>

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

// Moves one file or directory through MoveFileWithProgressW (cross-volume
// moves are allowed and internally copy).
std::expected<void, FileOpError> moveFile(const QString& source, const QString& target, const ProgressFunction& progress);

// Recursively deletes a file or directory (permanent, clears read-only).
std::expected<void, FileOpError> deletePath(const QString& path, const ProgressFunction& progress);

// Sends the paths to the Recycle Bin through IFileOperation (STA thread).
std::expected<void, FileOpError> recyclePaths(const QStringList& paths);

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
