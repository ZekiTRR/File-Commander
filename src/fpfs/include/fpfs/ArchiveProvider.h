#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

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

// Archive browser for ZIP, TAR, GZIP, ISO9660, CAB and RAR archives.
//
// ZIP and TAR (including the TAR chained inside a .gz) are handled by the
// library itself; GZIP is inflated with miniz; ISO9660 is parsed directly; CAB
// uses the Windows FDI API; RAR requires unrar.dll next to the executable or on
// PATH. Only ZIP can be written; all other formats are read-only.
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

    // ".zip", ".tar", ".gz", ".iso", ".cab", ".rar" (case-insensitive).
    static bool isSupportedArchive(const QString& filePath);
    static std::expected<std::shared_ptr<ArchiveProvider>, QString> open(const QString& archivePath);

    // Creates a new ZIP archive containing sourcePaths, stored relative to each
    // source's parent directory. Directories are recursed into when recursive
    // is true (reparse points are never followed); directory entries end with
    // '/'. File modification times are preserved.
    static std::expected<void, QString> createZip(const QString& archivePath, const QStringList& sourcePaths,
                                                 bool recursive = true);

    // Appends sourcePaths to an existing ZIP archive; creates the archive when
    // it does not exist yet. Same naming rules as createZip().
    static std::expected<void, QString> addToZip(const QString& archivePath, const QStringList& sourcePaths,
                                                bool recursive = true);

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
