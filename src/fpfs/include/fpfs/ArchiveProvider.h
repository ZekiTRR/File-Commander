#pragma once

#include "fccore/CancelToken.h"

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
    std::uint64_t size = 0; // uncompressed size
    std::int64_t modifiedTicks = 0;  // FILETIME ticks when available, else 0
    std::uint64_t compressedSize = 0; // stored size inside the archive (0 = unknown)
    std::uint32_t crc32 = 0; // CRC-32 of the uncompressed data (0 = unknown)
    bool isEncrypted = false;
    QString compressionMethod; // e.g. "deflate", "store", "lzma2" (empty = unknown)
};

// Summary of one opened archive, for properties dialogs.
struct ArchiveInfo
{
    QString format; // "ZIP", "7Z", "TAR", ... (uppercase suffix/name)
    qsizetype entryCount = 0;
    std::uint64_t totalUncompressed = 0;
    std::uint64_t totalCompressed = 0; // sum of known compressed sizes
    bool anyEncrypted = false;
    bool hasCompressedSizes = false;
};

// Options for archive creation.
struct CreateArchiveOptions
{
    enum class Format { Zip, Tar, TarGz, SevenZip };
    Format format = Format::Zip;
    int compressionLevel = -1; // -1 = default, 0 = store, 1..9 (zip/tar.gz); clamped per format
    QString password; // empty = no encryption (ZIP only for now)
    bool recursive = true;
    // Multi-volume split size in bytes for 7Z (0 = single volume). When > 0
    // with Format::SevenZip, creation is routed through 7z.exe with
    // "-v<bytes>" even without a password, appending ".001", ".002", ... to
    // archivePath (e.g. "vol.7z" -> "vol.7z.001"; archivePath itself is not
    // written). Ignored by other formats (libarchive cannot write split
    // 7z volumes).
    std::uint64_t volumeSizeBytes = 0;
};

// Archive browser for ZIP, TAR, GZIP, ISO9660, CAB, RAR, 7Z, XZ and BZIP2
// archives.
//
// ZIP and TAR (including the TAR chained inside a .gz) are handled by the
// library itself; GZIP is inflated with miniz; ISO9660 is parsed directly; CAB
// uses the Windows FDI API; RAR requires unrar64.dll/unrar.dll next to the
// executable or on PATH (or a configured path); 7Z is read through vendored
// libarchive, except AES-encrypted or multi-volume (".7z.001", ...) content
// which needs 7z.exe (when found on PATH or in the usual install locations);
// XZ/BZIP2 are single-stream decompressors (liblzma/bzip2). ZIP, TAR and
// TAR.GZ can be written (see createArchive); 7Z creation goes through
// libarchive, or 7z.exe when a password is set or volumes are requested
// (CreateArchiveOptions::volumeSizeBytes > 0). Additionally, user-defined
// MultiArc-style external archivers (Settings key
// "archives/externalArchiversV1", command templates with %A/%F/%S/%P
// placeholders) provide browsing for further extensions and, when the
// definition has an "add" command, creation for them (routed by suffix
// before the Format switch, which is then ignored; a definition without
// "add" is read-only); built-in formats keep precedence over external
// definitions.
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

    // ".zip", ".tar", ".gz", ".tgz", ".xz", ".bz2", ".iso", ".cab", ".rar",
    // ".7z" and multi-volume 7z first-volume names ".7z.001" style
    // (case-insensitive); also true when a user-configured external archiver
    // definition ("archives/externalArchiversV1" in Settings) matches the
    // file's last suffix. Settings are re-read on every call.
    static bool isSupportedArchive(const QString& filePath);
    static std::expected<std::shared_ptr<ArchiveProvider>, QString> open(const QString& archivePath);
    // Same, with a password for encrypted archives (ZIP/RAR/7Z). The password
    // is kept only in memory by the provider instance.
    static std::expected<std::shared_ptr<ArchiveProvider>, QString> open(const QString& archivePath,
                                                                          const QString& password);

    // Creates a new archive at archivePath from sourcePaths (stored relative
    // to each source's parent; directories recursed into when
    // options.recursive). Fails when the file already exists. When the
    // suffix is not built-in and matches an external archiver definition,
    // creation goes through its "add" command instead (options.format and
    // options.recursive then have no effect) and fails as read-only when the
    // definition has no "add" command.
    static std::expected<void, QString> createArchive(const QString& archivePath, const QStringList& sourcePaths,
                                                      const CreateArchiveOptions& options = {});

    // Summary (format, totals, encryption) of this archive.
    [[nodiscard]] ArchiveInfo info() const;
    // Reads every file entry fully to validate CRCs/checksums where the
    // format provides them. Returns the first failure encountered.
    [[nodiscard]] std::expected<void, QString> verify(const CancelToken& cancel = {}) const;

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

    // Replaces one file entry inside an existing archive by repacking: the
    // archive is extracted to a temporary directory, the entry is swapped
    // for replacementFilePath's content, and the archive is recreated in
    // its original format (ZIP, TAR, TAR.GZ or 7Z) and moved over the
    // original. Encrypted archives and read-only formats are refused.
    // Other entries keep their content (timestamps come from the
    // extraction, so they are repack-time values, not originals).
    [[nodiscard]] static std::expected<void, QString> repackArchiveEntry(const QString& archivePath,
                                                                         const QString& innerPath,
                                                                         const QString& replacementFilePath,
                                                                         const CancelToken& cancel = {});

    [[nodiscard]] QString archivePath() const;
    [[nodiscard]] std::span<const ArchiveEntry> entries() const;
    // Immediate children of innerDirectory ("" = root), sorted with the
    // project natural order; implicit directories are synthesized.
    [[nodiscard]] std::vector<ArchiveEntry> list(const QString& innerDirectory) const;
    // Reads one entry fully into memory; refused when the uncompressed
    // size exceeds maxBytes (default 512 MiB; pass -1 for unlimited).
    [[nodiscard]] std::expected<QByteArray, QString> readFile(const QString& innerPath,
                                                              qsizetype maxBytes = 512 * 1024 * 1024) const;
    // Extracts a file, or a whole subtree for a directory, preserving relative structure.
    std::expected<void, QString> extract(const QString& innerPath, const QString& targetDirectory,
                                         const CancelToken& cancel = {}) const;

private:
    class Impl;
    explicit ArchiveProvider(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> m_impl;
};

}  // namespace fc
