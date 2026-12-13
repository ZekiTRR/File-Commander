#pragma once

#include "ExternalArchiverBackend.h"

#include "fpfs/ArchiveProvider.h"

#include "fccore/CancelToken.h"

#include <QByteArray>
#include <QString>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <functional>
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
    // Symbolic-link entries: the payload is the link target (TAR linkname,
    // ISO Rock Ridge SL, libarchive symlink). read() returns symlinkTarget
    // (UTF-8) instead of archive bytes and size holds the target's byte
    // length. For ZIP symlinks the target is the entry payload itself, so
    // isSymlink is set on the ArchiveEntry only (symlinkTarget stays empty
    // and the backend reads the payload). False for other backends.
    bool isSymlink = false;
    QByteArray symlinkTarget;
};

// Receives streamed entry chunks. Returning an error aborts the stream.
using ChunkSink = std::function<std::expected<void, QString>(const QByteArray&)>;

// Applies an [offset, offset+length) window (length < 0 = to end of entry)
// plus chunk-size slicing to a raw sequential byte stream, forwarding the
// selected pieces to a sink. Shared by every backend's readChunked().
struct ChunkRangeFilter
{
    std::uint64_t offset = 0;
    std::int64_t length = -1;
    std::uint64_t seen = 0;    // raw bytes consumed so far
    std::uint64_t emitted = 0; // bytes forwarded to the sink

    [[nodiscard]] bool satisfied() const
    {
        return length >= 0 && emitted >= static_cast<std::uint64_t>(length);
    }

    std::expected<void, QString> push(const QByteArray& raw, const ChunkSink& sink, const CancelToken& cancel)
    {
        if (cancel.isCancelled()) {
            return std::unexpected(QStringLiteral("Reading cancelled"));
        }
        if (raw.isEmpty() || satisfied()) {
            seen += static_cast<std::uint64_t>(raw.size());
            return {};
        }
        const std::uint64_t end = seen + static_cast<std::uint64_t>(raw.size());
        const std::uint64_t start = std::min<std::uint64_t>(end, offset);
        std::uint64_t wantedEnd = end;
        if (length >= 0) {
            wantedEnd = std::min<std::uint64_t>(end, offset + static_cast<std::uint64_t>(length));
        }
        const std::uint64_t localStart = start > seen ? start - seen : 0;
        const std::uint64_t localEnd = wantedEnd > seen ? wantedEnd - seen : 0;
        if (localEnd > localStart) {
            QByteArray piece(raw.constData() + static_cast<qsizetype>(localStart),
                             static_cast<qsizetype>(localEnd - localStart));
            if (auto result = sink(piece); !result) {
                return result;
            }
            emitted += static_cast<std::uint64_t>(piece.size());
        }
        seen = end;
        return {};
    }
};

inline std::size_t sanitizeChunkSize(std::size_t chunkSize)
{
    if (chunkSize == 0) {
        return 64 * 1024;
    }
    return std::clamp(chunkSize, std::size_t{4096}, std::size_t{1024 * 1024});
}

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

    // Streams the [offset, offset+length) window of an entry (length < 0 =
    // to the end) to sink in roughly chunkSize pieces, honouring cancel
    // between chunks. The default implementation reads the whole entry via
    // read() and slices it — correct for every backend, but backends with a
    // native streaming path (ZIP iterator, TAR file, ISO extents,
    // libarchive, ...) override it so extraction/verify never hold an
    // entry in memory whole. A sink error aborts and is propagated.
    [[nodiscard]] virtual std::expected<void, QString> readChunked(const EntryLocation& location,
                                                                   std::uint64_t offset, std::int64_t length,
                                                                   std::size_t chunkSize, const ChunkSink& sink,
                                                                   const CancelToken& cancel) const
    {
        if (!sink) {
            return std::unexpected(QStringLiteral("Chunk sink is required"));
        }
        std::expected<QByteArray, QString> data = read(location);
        if (!data) {
            return std::unexpected(data.error());
        }
        if (offset > static_cast<std::uint64_t>(data->size())) {
            return std::unexpected(QStringLiteral("Range offset %1 is past the end of the entry (%2 bytes)")
                                       .arg(offset)
                                       .arg(data->size()));
        }
        ChunkRangeFilter filter;
        filter.offset = offset;
        filter.length = length;
        const std::size_t step = sanitizeChunkSize(chunkSize);
        for (std::size_t pos = 0; pos < static_cast<std::size_t>(data->size()); pos += step) {
            if (filter.satisfied()) {
                break;
            }
            const std::size_t end = std::min<std::size_t>(static_cast<std::size_t>(data->size()), pos + step);
            if (auto result = filter.push(data->mid(static_cast<qsizetype>(pos),
                                                    static_cast<qsizetype>(end - pos)),
                                          sink, cancel);
                !result) {
                return result;
            }
        }
        return {};
    }
};

struct OpenedArchive
{
    std::unique_ptr<ArchiveBackend> backend;
    std::vector<BackendEntry> entries;
    // Non-fatal problems while listing (unsafe/unreadable entries skipped).
    // The provider exposes these via ArchiveProvider::warnings() and seeds
    // ExtractReport::warnings with them; nothing is dropped silently.
    std::vector<ArchiveWarning> warnings;
};

[[nodiscard]] std::expected<OpenedArchive, QString> openZipArchive(const QString& archivePath);
// Ordered volume files of a split ZIP set (".z01"…".zip", or ".zip.001"…),
// empty when archivePath is not part of a recognized multi-volume set.
// Implemented next to the ZIP backend (ZipBackend.cpp).
[[nodiscard]] std::vector<QString> resolveZipVolumePaths(const QString& archivePath);
// Scans a TAR image already held in memory (used for TAR chained inside GZIP).
[[nodiscard]] std::expected<OpenedArchive, QString> openTarArchive(const QByteArray& data, const QString& displayName);
[[nodiscard]] std::expected<OpenedArchive, QString> openTarArchive(const QString& archivePath);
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
