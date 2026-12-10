#pragma once

#include <QByteArray>
#include <QString>

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <vector>

namespace fc {

// One entry (file or directory) inside an archive.
struct ArchiveEntry
{
    QString path;  // relative to archive root, '/' separators
    bool isDirectory = false;
    std::uint64_t size = 0;
    std::int64_t modifiedTicks = 0;  // FILETIME ticks when available, else 0
};

// Read-only archive browser for ZIP and TAR archives.
//
// Thread safety: an ArchiveProvider instance is not thread-safe; use it from
// one thread at a time. Separate instances may be used in parallel from
// different threads.
//
// Paths are always archive-relative with '/' separators. extract() writes a
// file to targetDirectory/<file name> and a directory subtree to
// targetDirectory/<archive-relative path>, and never writes outside
// targetDirectory.
class ArchiveProvider final
{
public:
    ~ArchiveProvider();
    ArchiveProvider(const ArchiveProvider&) = delete;
    ArchiveProvider& operator=(const ArchiveProvider&) = delete;

    static bool isSupportedArchive(const QString& filePath);  // ".zip", ".tar" (case-insensitive)
    static std::expected<std::shared_ptr<ArchiveProvider>, QString> open(const QString& archivePath);
    [[nodiscard]] QString archivePath() const;
    [[nodiscard]] std::span<const ArchiveEntry> entries() const;
    // Immediate children of innerDirectory ("" = root), sorted with the
    // project natural order; implicit directories are synthesized.
    [[nodiscard]] std::vector<ArchiveEntry> list(const QString& innerDirectory) const;
    [[nodiscard]] std::expected<QByteArray, QString> readFile(const QString& innerPath) const;
    // Extracts a file, or a whole subtree for a directory, preserving relative structure.
    std::expected<void, QString> extract(const QString& innerPath, const QString& targetDirectory) const;

private:
    class Impl;
    explicit ArchiveProvider(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> m_impl;
};

}  // namespace fc
