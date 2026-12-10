#pragma once

#include "fpfs/ArchiveProvider.h"

#include <QByteArray>
#include <QString>

#include <cstdint>
#include <expected>
#include <memory>
#include <vector>

namespace fc::detail {

// Identifies where an entry's payload lives inside its archive.
struct EntryLocation
{
    std::uint64_t dataOffset = 0;  // TAR/ISO/GZ: offset of the payload in the archive data
    std::uint64_t size = 0;        // TAR/ISO/GZ: stored payload size
    std::uint32_t entryIndex = 0;  // ZIP/RAR/CAB: 0-based index in the archive's entry sequence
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
[[nodiscard]] std::expected<OpenedArchive, QString> openRarArchive(const QString& archivePath);

}  // namespace fc::detail
