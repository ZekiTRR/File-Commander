#pragma once

#include "ExternalArchiverBackend.h"

#include "fpfs/ArchiveProvider.h"

#include <QByteArray>
#include <QString>

#include <cstdint>
#include <expected>
#include <memory>
#include <utility>
#include <vector>

namespace fc::detail {

// Identifies where an entry's payload lives inside its archive.
struct EntryLocation
{
    std::uint64_t dataOffset = 0;  // TAR/ISO/GZ: offset of the payload in the archive data
    std::uint64_t size = 0;        // TAR/ISO/GZ: stored payload size
    std::uint32_t entryIndex = 0;  // ZIP/RAR/CAB: 0-based index in the archive's entry sequence
    // ISO9660 multi-extent files: concatenated (offset, length) extents in
    // order. When non-empty, dataOffset/size describe the first extent/total
    // and read() must concatenate the extents.
    std::vector<std::pair<std::uint64_t, std::uint64_t>> extents;
    // ISO9660 Rock Ridge symbolic links: the payload is not stored in the
    // image; read() returns symlinkTarget (the link target, UTF-8) instead
    // and size holds the target's byte length. False for other backends.
    bool isSymlink = false;
    QByteArray symlinkTarget;
};

struct BackendEntry
{
    ArchiveEntry entry;
    EntryLocation location;
};

// Archive-format specific reader; one instance per open archive.
class ArchiveBackend
{
public:
    ArchiveBackend() = default;
    virtual ~ArchiveBackend() = default;
    ArchiveBackend(const ArchiveBackend&) = delete;
    ArchiveBackend& operator=(const ArchiveBackend&) = delete;
    ArchiveBackend(ArchiveBackend&&) = delete;
    ArchiveBackend& operator=(ArchiveBackend&&) = delete;

    // Reads the payload of a regular-file entry.
    [[nodiscard]] virtual std::expected<QByteArray, QString> read(const EntryLocation& location) const = 0;
};

struct OpenedArchive
{
    std::unique_ptr<ArchiveBackend> backend;
    std::vector<BackendEntry> entries;
};

[[nodiscard]] std::expected<OpenedArchive, QString> openZipArchive(const QString& archivePath);
[[nodiscard]] std::expected<OpenedArchive, QString> openTarArchive(const QString& archivePath);
// Scans a TAR image already held in memory (used for TAR chained inside GZIP).
[[nodiscard]] std::expected<OpenedArchive, QString> openTarArchive(const QByteArray& data, const QString& displayName);
[[nodiscard]] std::expected<OpenedArchive, QString> openGzArchive(const QString& archivePath);
[[nodiscard]] std::expected<OpenedArchive, QString> openIsoArchive(const QString& archivePath);
[[nodiscard]] std::expected<OpenedArchive, QString> openCabArchive(const QString& archivePath);
[[nodiscard]] std::expected<OpenedArchive, QString> openRarArchive(const QString& archivePath, const QString& password);
// 7Z/XZ/BZIP2/LZMA reading and encrypted-ZIP reading via vendored libarchive.
// External 7-Zip (7z.exe) backend: needed for AES-encrypted 7z content,
// which libarchive cannot decrypt. Empty when no executable is found.
[[nodiscard]] QString findSevenZipExecutable();
[[nodiscard]] std::expected<OpenedArchive, QString> openSevenZipArchive(const QString& archivePath,
                                                                        const QString& password);
// 7Z creation through 7z.exe: for encrypted archives (-p/-mhe=on only when
// options.password is non-empty) and/or multi-volume archives
// (-v<volumeSizeBytes> when options.volumeSizeBytes > 0).
[[nodiscard]] std::expected<void, QString> createSevenZipArchive(const QString& archivePath,
                                                                 const QStringList& sourcePaths,
                                                                 const CreateArchiveOptions& options);

[[nodiscard]] std::expected<OpenedArchive, QString> openLibarchiveArchive(const QString& archivePath,
                                                                          const QString& password);

// MultiArc-style external archiver (see ExternalArchiverBackend.h for the
// Settings format, command placeholders and listing protocol). Fails when
// the definition's extensions do not match the file's last suffix, when the
// definition has no list/extract command, or when the list command fails;
// an empty listing with exit code 0 is a valid empty archive.
[[nodiscard]] std::expected<OpenedArchive, QString> openExternalArchiverArchive(
    const QString& archivePath, const ExternalArchiverDefinition& definition);

// ZIP creation honoring a compression level (-1 = default, 0 = store,
// 1..9). Implemented in ZipWriter.cpp next to createZip/addToZip.
[[nodiscard]] std::expected<void, QString> createZipArchive(const QString& archivePath,
                                                            const QStringList& sourcePaths, int compressionLevel,
                                                            bool recursive);
// TAR / TAR.GZ creation (options.password ignored for tar formats).
[[nodiscard]] std::expected<void, QString> createTarArchive(const QString& archivePath,
                                                            const QStringList& sourcePaths, bool gzip,
                                                            int compressionLevel, bool recursive);
// libarchive-backed creation: encrypted ZIP (AES-256 or ZipCrypto) and 7Z
// (stored). Used when a password is set or the format is SevenZip.
[[nodiscard]] std::expected<void, QString> createLibarchiveArchive(const QString& archivePath,
                                                                   const QStringList& sourcePaths,
                                                                   const CreateArchiveOptions& options);

}  // namespace fc::detail
