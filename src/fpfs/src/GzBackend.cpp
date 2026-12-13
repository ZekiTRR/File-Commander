#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fccore/PathUtils.h"

#include "miniz.h"

#include <QFile>
#include <QFileInfo>

#include <cstdint>
#include <cstring>
#include <limits>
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

// A gzip file may hold several concatenated members (RFC 1952: pigz /
// parallel gzip, BGZF, appended logs); their payloads concatenate into the
// single logical file exposed here. The total payload is capped as a
// zip-bomb guard.
constexpr std::uint64_t maxDecompressedSize = std::uint64_t{1} << 30;  // 1 GiB
constexpr qsizetype inflateChunkSize = 256 * 1024;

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

bool remainingIsAllZero(const QByteArray& data, qsizetype offset)
{
    for (qsizetype i = offset; i < data.size(); ++i) {
        if (data[i] != '\0') {
            return false;
        }
    }
    return true;
}

bool looksLikeTar(const QByteArray& payload)
{
    if (payload.size() < 512) {
        return false;
    }
    return std::memcmp(payload.constData() + 257, "ustar", 5) == 0;
}

struct GzipHeader
{
    qsizetype deflateStart = 0;
    std::uint32_t mtime = 0;
};

// Parses the header of the gzip member starting at memberStart.
std::expected<GzipHeader, QString> parseGzipHeader(const QByteArray& data, qsizetype memberStart,
                                                   const QString& archivePath)
{
    if (memberStart < 0 || memberStart + 10 > data.size()) {
        return std::unexpected(QStringLiteral("Truncated GZIP header: %1").arg(archivePath));
    }
    if (data[memberStart] != gzipMagic0 || data[memberStart + 1] != gzipMagic1) {
        return std::unexpected(QStringLiteral("Not a valid GZIP file: %1").arg(archivePath));
    }
    if (static_cast<unsigned char>(data[memberStart + 2]) != gzipMethodDeflate) {
        return std::unexpected(QStringLiteral("Unsupported GZIP compression method: %1").arg(archivePath));
    }

    const int flags = static_cast<unsigned char>(data[memberStart + 3]);
    const std::uint32_t mtime = readLe32(data, memberStart + 4);
    qsizetype position = memberStart + 10;
    if ((flags & gzipFlagExtra) != 0) {
        if (position + 2 > data.size()) {
            return std::unexpected(QStringLiteral("Truncated GZIP header: %1").arg(archivePath));
        }
        const auto extraLength = static_cast<qsizetype>(static_cast<unsigned char>(data[position]) |
                                                        (static_cast<unsigned char>(data[position + 1]) << 8));
        position += 2 + extraLength;
        if (position > data.size()) {
            return std::unexpected(QStringLiteral("Truncated GZIP header: %1").arg(archivePath));
        }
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
        if (position + 2 > data.size()) {
            return std::unexpected(QStringLiteral("Truncated GZIP header: %1").arg(archivePath));
        }
        position += 2;  // Header CRC16 value is skipped (not verified), as before.
    }
    return GzipHeader{position, mtime};
}

struct InflatedGzipMember
{
    qsizetype consumedInput = 0;  // Deflate bytes consumed by this member.
    std::uint64_t size = 0;       // Payload bytes produced by this member.
    std::uint32_t crc32 = 0;      // CRC32 of this member's payload.
};

// Owns an mz_stream so mz_inflateEnd runs on every exit path.
struct InflateStreamGuard
{
    mz_stream stream{};

    ~InflateStreamGuard()
    {
        if (stream.state != nullptr) {
            mz_inflateEnd(&stream);
        }
    }

    InflateStreamGuard() = default;
    InflateStreamGuard(const InflateStreamGuard&) = delete;
    InflateStreamGuard& operator=(const InflateStreamGuard&) = delete;
};

// Inflates one member's raw deflate stream starting at deflateStart, appending
// its payload to the accumulated payload in the caller.
std::expected<InflatedGzipMember, QString> inflateGzipMember(const QByteArray& data, qsizetype deflateStart,
                                                             QByteArray& payload, const QString& archivePath)
{
    InflateStreamGuard guard;
    mz_stream& stream = guard.stream;
    if (mz_inflateInit2(&stream, -MZ_DEFAULT_WINDOW_BITS) != MZ_OK) {
        return std::unexpected(QStringLiteral("Failed to initialize GZIP decompressor: %1").arg(archivePath));
    }

    InflatedGzipMember member;
    QByteArray chunk(inflateChunkSize, Qt::Uninitialized);
    qsizetype nextInputOffset = deflateStart;  // First byte not yet handed to mz_inflate.
    stream.next_in = nullptr;
    stream.avail_in = 0;

    while (true) {
        if (stream.avail_in == 0) {
            if (nextInputOffset >= data.size()) {
                return std::unexpected(QStringLiteral("Truncated GZIP data: %1").arg(archivePath));
            }
            // avail_in is unsigned int: hand over at most UINT_MAX bytes at a time.
            const qsizetype remainingInput = data.size() - nextInputOffset;
            const qsizetype maxSingleWindow = static_cast<qsizetype>(std::numeric_limits<int>::max());
            const unsigned int windowSize = remainingInput > maxSingleWindow
                                                ? std::numeric_limits<unsigned int>::max()
                                                : static_cast<unsigned int>(remainingInput);
            stream.next_in = reinterpret_cast<const mz_uint8*>(data.constData() + nextInputOffset);
            stream.avail_in = windowSize;
            nextInputOffset += static_cast<qsizetype>(windowSize);
        }

        stream.next_out = reinterpret_cast<mz_uint8*>(chunk.data());
        stream.avail_out = static_cast<unsigned int>(chunk.size());
        const unsigned int availInBefore = stream.avail_in;

        // MZ_NO_FLUSH streams through miniz's internal dictionary in 256KB
        // output chunks. MZ_FINISH must not be used here: on the first call
        // miniz assumes single-shot buffers large enough for the whole member
        // and fails (MZ_BUF_ERROR, stream poisoned) when this chunk fills.
        const int status = mz_inflate(&stream, MZ_NO_FLUSH);
        const qsizetype produced = chunk.size() - static_cast<qsizetype>(stream.avail_out);

        if (produced > 0) {
            if (static_cast<std::uint64_t>(payload.size()) + static_cast<std::uint64_t>(produced) >
                maxDecompressedSize) {
                return std::unexpected(
                    QStringLiteral("GZIP decompressed size exceeds 1 GiB limit: %1").arg(archivePath));
            }
            member.crc32 = static_cast<std::uint32_t>(mz_crc32(
                member.crc32, reinterpret_cast<const mz_uint8*>(chunk.constData()), static_cast<size_t>(produced)));
            member.size += static_cast<std::uint64_t>(produced);
            payload.append(chunk.constData(), produced);
        }

        if (status == MZ_STREAM_END) {
            break;
        }
        if (status == MZ_BUF_ERROR) {
            // No forward progress possible with the current buffers. Retry
            // only after progress (output produced or input consumed); with
            // avail_in == 0 the loop head feeds the next window or reports
            // truncation. Anything else would spin forever on corrupt data.
            if (produced == 0 && stream.avail_in == availInBefore && stream.avail_in != 0) {
                return std::unexpected(QStringLiteral("Failed to decompress GZIP data: %1").arg(archivePath));
            }
            continue;
        }
        if (status != MZ_OK) {
            return std::unexpected(QStringLiteral("Failed to decompress GZIP data: %1").arg(archivePath));
        }
        if (produced == 0 && stream.avail_in == availInBefore && stream.avail_in != 0) {
            return std::unexpected(QStringLiteral("Failed to decompress GZIP data: %1").arg(archivePath));
        }
    }

    // Bytes handed over minus bytes still unconsumed. This equals the
    // member's stream.total_in, but is derived from offsets because mz_ulong
    // is only 32-bit on Windows. miniz puts back look-ahead bytes past the
    // final deflate block, so the count lands exactly on the trailer.
    member.consumedInput = (nextInputOffset - static_cast<qsizetype>(stream.avail_in)) - deflateStart;
    return member;
}

// A .gz holds exactly one file whose name is the archive name without ".gz".
// The payload (all members concatenated) is inflated once at open time.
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

    // The payload is already inflated at open time (single-stream format);
    // streaming still avoids a second whole-entry copy in read().
    std::expected<void, QString> readChunked(const EntryLocation& location, std::uint64_t offset,
                                             std::int64_t length, std::size_t chunkSize, const ChunkSink& sink,
                                             const CancelToken& cancel) const override
    {
        if (location.dataOffset != 0 || location.size != static_cast<std::uint64_t>(m_payload.size())) {
            return std::unexpected(QStringLiteral("Invalid GZIP entry location"));
        }
        if (offset > static_cast<std::uint64_t>(m_payload.size())) {
            return std::unexpected(QStringLiteral("Range offset %1 is past the end of the GZIP entry").arg(offset));
        }
        ChunkRangeFilter filter;
        filter.offset = offset;
        filter.length = length;
        const std::size_t step = sanitizeChunkSize(chunkSize);
        for (std::size_t pos = 0; pos < static_cast<std::size_t>(m_payload.size()); pos += step) {
            if (filter.satisfied()) {
                break;
            }
            const std::size_t end = std::min<std::size_t>(static_cast<std::size_t>(m_payload.size()), pos + step);
            if (auto result = filter.push(m_payload.mid(static_cast<qsizetype>(pos),
                                                        static_cast<qsizetype>(end - pos)),
                                          sink, cancel);
                !result) {
                return result;
            }
        }
        return {};
    }

private:
    QByteArray m_payload;
};

}  // namespace

std::expected<OpenedArchive, QString> openGzArchive(const QString& archivePath)
{
    QFile file(toWin32Path(archivePath));
    if (!file.open(QIODevice::ReadOnly)) {
        return std::unexpected(QStringLiteral("Cannot open archive file %1: %2").arg(archivePath, file.errorString()));
    }
    const QByteArray data = file.readAll();
    file.close();

    if (data.size() < 18 || data[0] != gzipMagic0 || data[1] != gzipMagic1) {
        return std::unexpected(QStringLiteral("Not a valid GZIP file: %1").arg(archivePath));
    }

    QByteArray payload;
    std::uint32_t mtime = 0;
    qsizetype offset = 0;
    bool haveMember = false;

    while (offset < data.size()) {
        const qsizetype remaining = data.size() - offset;
        const bool hasMagic = remaining >= 2 && data[offset] == gzipMagic0 && data[offset + 1] == gzipMagic1;
        if (!hasMagic) {
            if (haveMember && remainingIsAllZero(data, offset)) {
                break;  // Zero padding after the last member.
            }
            if (haveMember) {
                return std::unexpected(QStringLiteral("Trailing garbage after GZIP member: %1").arg(archivePath));
            }
            return std::unexpected(QStringLiteral("Not a valid GZIP file: %1").arg(archivePath));
        }

        const std::expected<GzipHeader, QString> header = parseGzipHeader(data, offset, archivePath);
        if (!header) {
            return std::unexpected(header.error());
        }
        if (!haveMember) {
            mtime = header->mtime;
        }

        const auto member = inflateGzipMember(data, header->deflateStart, payload, archivePath);
        if (!member) {
            return std::unexpected(member.error());
        }

        const qsizetype trailerOffset = header->deflateStart + member->consumedInput;
        if (trailerOffset < header->deflateStart || trailerOffset > data.size() || data.size() - trailerOffset < 8) {
            return std::unexpected(QStringLiteral("Truncated GZIP data: %1").arg(archivePath));
        }
        const std::uint32_t expectedCrc = readLe32(data, trailerOffset);
        const std::uint32_t expectedSize = readLe32(data, trailerOffset + 4);
        // The trailer holds CRC32 and the uncompressed size modulo 2^32;
        // both are verified for every member.
        if (member->crc32 != expectedCrc || static_cast<std::uint32_t>(member->size & 0xFFFFFFFFU) != expectedSize) {
            return std::unexpected(QStringLiteral("Corrupt GZIP data (checksum mismatch): %1").arg(archivePath));
        }

        offset = trailerOffset + 8;
        haveMember = true;
    }

    if (!haveMember) {
        return std::unexpected(QStringLiteral("Not a valid GZIP file: %1").arg(archivePath));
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
