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
    std::uint64_t dataOffset = 0;  // TAR: offset of the payload in the archive file
    std::uint64_t size = 0;        // TAR: stored payload size
    std::uint32_t zipIndex = 0;    // ZIP: index in the central directory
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

}  // namespace fc::detail
