#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fccore/PathUtils.h"

#include "miniz.h"

#include <QFile>
#include <QFileInfo>

#include <cstring>
#include <optional>
#include <utility>

namespace fc::detail {
namespace {

constexpr char gzipMagic0 = 0x1F;
constexpr char gzipMagic1 = static_cast<char>(0x8B);
constexpr char gzipMethodDeflate = 8;

constexpr int gzipFlagHeaderCrc = 0x02;
constexpr int gzipFlagExtra = 0x04;
constexpr int gzipFlagName = 0x08;
constexpr int gzipFlagComment = 0x10;

std::uint32_t readLe32(const QByteArray& data, qsizetype offset)
{
    return static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset])) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset + 1])) << 8U) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset + 2])) << 16U) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset + 3])) << 24U);
}

// Skips a NUL-terminated gzip header string; returns std::nullopt when the
// header is truncated.
std::optional<qsizetype> skipZeroTerminated(const QByteArray& data, qsizetype position)
{
    while (position < data.size()) {
        if (data[position] == '\0') {
            return position + 1;
        }
        ++position;
    }
    return std::nullopt;
}

bool looksLikeTar(const QByteArray& payload)
{
    if (payload.size() < 512) {
        return false;
    }
    return std::memcmp(payload.constData() + 257, "ustar", 5) == 0;
}

// A .gz holds exactly one file whose name is the archive name without ".gz".
// The payload is inflated once at open time.
class GzBackend final : public ArchiveBackend
{
public:
    explicit GzBackend(QByteArray payload) : m_payload(std::move(payload)) {}

    std::expected<QByteArray, QString> read(const EntryLocation& location) const override
    {
        if (location.dataOffset != 0 || location.size != static_cast<std::uint64_t>(m_payload.size())) {
            return std::unexpected(QStringLiteral("Invalid GZIP entry location"));
        }
        return m_payload;
    }

private:
    QByteArray m_payload;
};

}  // namespace

std::expected<OpenedArchive, QString> openGzArchive(const QString& archivePath)
{
    QFile file(toWin32Path(archivePath));
    if (!file.open(QIODevice::ReadOnly)) {
        return std::unexpected(
            QStringLiteral("Cannot open archive file %1: %2").arg(archivePath, file.errorString()));
    }
    const QByteArray data = file.readAll();
    file.close();

    if (data.size() < 18 || data[0] != gzipMagic0 || data[1] != gzipMagic1) {
        return std::unexpected(QStringLiteral("Not a valid GZIP file: %1").arg(archivePath));
    }
    if (static_cast<unsigned char>(data[2]) != gzipMethodDeflate) {
        return std::unexpected(QStringLiteral("Unsupported GZIP compression method: %1").arg(archivePath));
    }

    const int flags = static_cast<unsigned char>(data[3]);
    const std::uint32_t mtime = readLe32(data, 4);
    qsizetype position = 10;
    if ((flags & gzipFlagExtra) != 0) {
        if (position + 2 > data.size()) {
            return std::unexpected(QStringLiteral("Truncated GZIP header: %1").arg(archivePath));
        }
        const auto extraLength = static_cast<qsizetype>(static_cast<unsigned char>(data[position]) |
                                                        (static_cast<unsigned char>(data[position + 1]) << 8));
        position += 2 + extraLength;
    }
    if ((flags & gzipFlagName) != 0) {
        const std::optional<qsizetype> next = skipZeroTerminated(data, position);
        if (!next) {
            return std::unexpected(QStringLiteral("Truncated GZIP header: %1").arg(archivePath));
        }
        position = *next;
    }
    if ((flags & gzipFlagComment) != 0) {
        const std::optional<qsizetype> next = skipZeroTerminated(data, position);
        if (!next) {
            return std::unexpected(QStringLiteral("Truncated GZIP header: %1").arg(archivePath));
        }
        position = *next;
    }
    if ((flags & gzipFlagHeaderCrc) != 0) {
        position += 2;
    }
    const qsizetype deflateEnd = data.size() - 8;  // CRC32 + ISIZE trailer
    if (position < 0 || position >= deflateEnd) {
        return std::unexpected(QStringLiteral("Truncated GZIP data: %1").arg(archivePath));
    }

    size_t inflatedSize = 0;
    void* inflated = tinfl_decompress_mem_to_heap(data.constData() + position,
                                                 static_cast<size_t>(deflateEnd - position), &inflatedSize, 0);
    const std::uint32_t expectedCrc = readLe32(data, data.size() - 8);
    const std::uint32_t expectedSize = readLe32(data, data.size() - 4);
    QByteArray payload;
    if (inflated == nullptr) {
        // An empty payload decompresses to nothing; anything else is an error.
        if (expectedSize != 0 || expectedCrc != 0) {
            return std::unexpected(QStringLiteral("Failed to decompress GZIP data: %1").arg(archivePath));
        }
    } else {
        payload = QByteArray(static_cast<qsizetype>(inflatedSize), Qt::Uninitialized);
        if (inflatedSize > 0) {
            std::memcpy(payload.data(), inflated, inflatedSize);
        }
        mz_free(inflated);
    }

    // The trailer holds CRC32 and the uncompressed size modulo 2^32.
    if (static_cast<std::uint32_t>(static_cast<std::uint64_t>(payload.size())) != expectedSize ||
        (!payload.isEmpty() && mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const mz_uint8*>(payload.constData()),
                                       static_cast<size_t>(payload.size())) != expectedCrc) ||
        (payload.isEmpty() && expectedCrc != 0)) {
        return std::unexpected(QStringLiteral("Corrupt GZIP data (checksum mismatch): %1").arg(archivePath));
    }

    // A tar.gz holds a TAR image: expose its entries instead of the raw blob.
    if (looksLikeTar(payload)) {
        return openTarArchive(payload, archivePath);
    }

    QString innerName = QFileInfo(archivePath).completeBaseName();
    if (innerName.isEmpty()) {
        innerName = QStringLiteral("data");
    }

    OpenedArchive opened;
    auto backend = std::make_unique<GzBackend>(payload);
    BackendEntry item;
    item.entry.path = innerName;
    item.entry.isDirectory = false;
    item.entry.size = static_cast<std::uint64_t>(payload.size());
    item.entry.modifiedTicks = mtime == 0 ? 0 : filetimeTicksFromUnixSeconds(static_cast<std::int64_t>(mtime));
    item.location.dataOffset = 0;
    item.location.size = static_cast<std::uint64_t>(payload.size());
    opened.entries.push_back(std::move(item));
    opened.backend = std::move(backend);
    return opened;
}

}  // namespace fc::detail
