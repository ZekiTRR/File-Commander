#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

namespace fc::detail {
namespace {

constexpr qint64 tarBlockSize = 512;
constexpr std::uint64_t tarMetadataLimit = 1024 * 1024;  // cap for GNU long names and PAX records

using TarHeader = std::array<char, 512>;

struct PaxOverrides
{
    std::optional<QString> path;
    std::optional<QString> linkpath;
    std::optional<std::int64_t> mtime;
    std::optional<std::uint64_t> size;
};

// Random-access view over the bytes of a TAR image: a file on disk or an
// already inflated GZIP payload.
class TarDataSource
{
public:
    TarDataSource() = default;
    virtual ~TarDataSource() = default;
    TarDataSource(const TarDataSource&) = delete;
    TarDataSource& operator=(const TarDataSource&) = delete;

    [[nodiscard]] virtual qint64 size() const = 0;
    [[nodiscard]] virtual std::expected<QByteArray, QString> read(qint64 offset, qint64 size) const = 0;
    // Streams [offset, offset+length) in chunkSize pieces to sink.
    [[nodiscard]] virtual std::expected<void, QString> streamRange(std::uint64_t offset, std::uint64_t length,
                                                                   std::size_t chunkSize, const ChunkSink& sink,
                                                                   const CancelToken& cancel) const
    {
        const std::size_t step = sanitizeChunkSize(chunkSize);
        std::uint64_t done = 0;
        while (done < length) {
            if (cancel.isCancelled()) {
                return std::unexpected(QStringLiteral("Reading cancelled"));
            }
            const std::uint64_t piece = std::min<std::uint64_t>(length - done, step);
            auto data = read(static_cast<qint64>(offset + done), static_cast<qint64>(piece));
            if (!data) {
                return std::unexpected(data.error());
            }
            if (auto result = sink(*data); !result) {
                return result;
            }
            done += piece;
        }
        return {};
    }
    [[nodiscard]] virtual QString description() const = 0;
};

class FileTarDataSource final : public TarDataSource
{
public:
    explicit FileTarDataSource(QString path) : m_path(std::move(path))
    {
        // Validate once, but do not hold the file open: panels cache the
        // provider while browsing, and a held handle would block deleting
        // or renaming the archive from elsewhere.
        QFile probe(m_path);
        if (!probe.open(QIODevice::ReadOnly)) {
            m_openError = probe.errorString();
        }
    }

    [[nodiscard]] qint64 size() const override
    {
        return m_openError.isEmpty() ? QFileInfo(m_path).size() : -1;
    }

    [[nodiscard]] std::expected<QByteArray, QString> read(qint64 offset, qint64 size) const override
    {
        QFile file(m_path);
        if (!file.open(QIODevice::ReadOnly)) {
            return std::unexpected(QStringLiteral("Cannot open archive file %1: %2").arg(m_path, file.errorString()));
        }
        if (!file.seek(offset)) {
            return std::unexpected(QStringLiteral("Cannot seek in archive file: %1").arg(m_path));
        }
        QByteArray data(static_cast<qsizetype>(size), Qt::Uninitialized);
        if (!data.isEmpty() && file.read(data.data(), size) != size) {
            return std::unexpected(QStringLiteral("Failed to read TAR data: %1").arg(m_path));
        }
        return data;
    }

    // Opens the file once and streams sequentially (extraction of one entry
    // does not reopen per chunk).
    [[nodiscard]] std::expected<void, QString> streamRange(std::uint64_t offset, std::uint64_t length,
                                                           std::size_t chunkSize, const ChunkSink& sink,
                                                           const CancelToken& cancel) const override
    {
        QFile file(m_path);
        if (!file.open(QIODevice::ReadOnly)) {
            return std::unexpected(QStringLiteral("Cannot open archive file %1: %2").arg(m_path, file.errorString()));
        }
        if (!file.seek(static_cast<qint64>(offset))) {
            return std::unexpected(QStringLiteral("Cannot seek in archive file: %1").arg(m_path));
        }
        QByteArray buffer(static_cast<qsizetype>(sanitizeChunkSize(chunkSize)), Qt::Uninitialized);
        std::uint64_t done = 0;
        while (done < length) {
            if (cancel.isCancelled()) {
                return std::unexpected(QStringLiteral("Reading cancelled"));
            }
            const qint64 piece = static_cast<qint64>(std::min<std::uint64_t>(length - done, buffer.size()));
            const qint64 got = file.read(buffer.data(), piece);
            if (got != piece) {
                return std::unexpected(QStringLiteral("Failed to read TAR data: %1").arg(m_path));
            }
            if (auto result = sink(QByteArray(buffer.constData(), got)); !result) {
                return result;
            }
            done += static_cast<std::uint64_t>(piece);
        }
        return {};
    }

    [[nodiscard]] QString description() const override { return m_path; }

private:
    QString m_path;
    QString m_openError;
};

class MemoryTarDataSource final : public TarDataSource
{
public:
    MemoryTarDataSource(QString displayName, QByteArray data) : m_displayName(std::move(displayName)), m_data(std::move(data))
    {
    }

    [[nodiscard]] qint64 size() const override { return m_data.size(); }

    [[nodiscard]] std::expected<QByteArray, QString> read(qint64 offset, qint64 size) const override
    {
        if (offset < 0 || size < 0 || offset > m_data.size() || size > m_data.size() - offset) {
            return std::unexpected(QStringLiteral("Truncated TAR data: %1").arg(m_displayName));
        }
        return m_data.mid(static_cast<qsizetype>(offset), static_cast<qsizetype>(size));
    }

    [[nodiscard]] std::expected<void, QString> streamRange(std::uint64_t offset, std::uint64_t length,
                                                           std::size_t chunkSize, const ChunkSink& sink,
                                                           const CancelToken& cancel) const override
    {
        if (offset > static_cast<std::uint64_t>(m_data.size()) ||
            length > static_cast<std::uint64_t>(m_data.size()) - offset) {
            return std::unexpected(QStringLiteral("Truncated TAR data: %1").arg(m_displayName));
        }
        const std::size_t step = sanitizeChunkSize(chunkSize);
        for (std::uint64_t done = 0; done < length; done += step) {
            if (cancel.isCancelled()) {
                return std::unexpected(QStringLiteral("Reading cancelled"));
            }
            const std::uint64_t piece = std::min<std::uint64_t>(length - done, step);
            if (auto result = sink(m_data.mid(static_cast<qsizetype>(offset + done), static_cast<qsizetype>(piece)));
                !result) {
                return result;
            }
        }
        return {};
    }

    [[nodiscard]] QString description() const override { return m_displayName; }

private:
    QString m_displayName;
    QByteArray m_data;
};

QByteArray tarField(const TarHeader& header, std::size_t offset, std::size_t length)
{
    std::size_t actual = 0;
    while (actual < length && header[offset + actual] != '\0') {
        ++actual;
    }
    return QByteArray(header.data() + offset, static_cast<qsizetype>(actual));
}

// Octal field as used by ustar; also accepts the GNU base-256 extension.
std::uint64_t parseTarNumber(const unsigned char* field, std::size_t size)
{
    if ((field[0] & 0x80U) != 0) {
        std::uint64_t value = field[0] & 0x7FU;
        for (std::size_t i = 1; i < size; ++i) {
            if (value > (std::numeric_limits<std::uint64_t>::max() >> 8U)) {
                return std::numeric_limits<std::uint64_t>::max();
            }
            value = (value << 8U) | field[i];
        }
        return value;
    }

    std::uint64_t value = 0;
    bool seenDigit = false;
    for (std::size_t i = 0; i < size; ++i) {
        const char c = static_cast<char>(field[i]);
        if (c == '\0') {
            break;
        }
        if (c == ' ') {
            if (seenDigit) {
                break;
            }
            continue;
        }
        if (c < '0' || c > '7') {
            break;
        }
        seenDigit = true;
        value = value * 8U + static_cast<std::uint64_t>(c - '0');
    }
    return value;
}

bool tarChecksumMatches(const TarHeader& header)
{
    const std::uint64_t stored = parseTarNumber(reinterpret_cast<const unsigned char*>(header.data()) + 148, 8);
    std::uint64_t unsignedSum = 0;
    std::int64_t signedSum = 0;
    for (std::size_t i = 0; i < header.size(); ++i) {
        const auto byte = static_cast<unsigned char>(header[i]);
        const unsigned char value = (i >= 148 && i < 156) ? static_cast<unsigned char>(' ') : byte;
        unsignedSum += value;
        signedSum += static_cast<signed char>(value);
    }
    return stored == unsignedSum || (signedSum >= 0 && stored == static_cast<std::uint64_t>(signedSum));
}

std::int64_t parsePaxSeconds(QByteArrayView value)
{
    const qsizetype dot = value.indexOf('.');
    const QByteArray integerPart(value.data(), dot < 0 ? value.size() : dot);
    bool ok = false;
    const qint64 seconds = integerPart.toLongLong(&ok);
    return ok ? static_cast<std::int64_t>(seconds) : 0;
}

// Minimal PAX extended header parser: "path", "linkpath", "mtime" and
// "size" are honoured; everything else is skipped record by record.
void parsePax(const QByteArray& data, PaxOverrides& overrides)
{
    qsizetype position = 0;
    while (position < data.size()) {
        const qsizetype space = data.indexOf(' ', position);
        if (space < 0) {
            break;
        }
        bool ok = false;
        const qint64 length = data.mid(position, space - position).toLongLong(&ok);
        if (!ok || length <= 0 || position + length > data.size()) {
            break;
        }
        const qsizetype recordStart = space + 1;
        const qsizetype recordEnd = position + length - 1;  // excludes the trailing '\n'
        if (recordEnd > recordStart) {
            const QByteArrayView record(data.constData() + recordStart, recordEnd - recordStart);
            const qsizetype equals = record.indexOf('=');
            if (equals > 0) {
                const QByteArray key(record.data(), equals);
                const QByteArrayView value(record.data() + equals + 1, record.size() - equals - 1);
                if (key == "path") {
                    overrides.path = decodeArchiveName(value);
                } else if (key == "linkpath") {
                    overrides.linkpath = decodeArchiveName(value);
                } else if (key == "mtime") {
                    overrides.mtime = parsePaxSeconds(value);
                } else if (key == "size") {
                    bool sizeOk = false;
                    const qint64 parsed = QByteArray(value.data(), value.size()).toLongLong(&sizeOk);
                    if (sizeOk && parsed >= 0) {
                        overrides.size = static_cast<std::uint64_t>(parsed);
                    }
                }
            }
        }
        position += length;
    }
}

class TarBackend final : public ArchiveBackend
{
public:
    explicit TarBackend(std::shared_ptr<TarDataSource> source) : m_source(std::move(source)) {}

    std::expected<void, QString> scan(std::vector<BackendEntry>& entries,
                                      std::vector<ArchiveWarning>* warnings = nullptr)
    {
        const qint64 fileSize = m_source->size();
        if (fileSize < 0) {
            return std::unexpected(QStringLiteral("Cannot open archive file: %1").arg(m_source->description()));
        }
        if (fileSize < 2 * tarBlockSize) {
            return std::unexpected(
                QStringLiteral("Not a TAR archive (file is too small): %1").arg(m_source->description()));
        }

        TarHeader header{};
        qint64 offset = 0;
        std::optional<QString> pendingLongName;   // GNU 'L'
        std::optional<QString> pendingLongLink;   // GNU 'K'
        PaxOverrides pendingPax;                  // per-file PAX 'x'
        PaxOverrides globalPax;                   // global PAX 'g' defaults (path/linkpath/size are file-local by definition)

        auto readData = [&](std::uint64_t size) -> std::expected<QByteArray, QString> {
            const qint64 dataOffset = offset + tarBlockSize;
            if (size > static_cast<std::uint64_t>(fileSize - dataOffset)) {
                return std::unexpected(QStringLiteral("Truncated TAR archive: %1").arg(m_source->description()));
            }
            return m_source->read(dataOffset, static_cast<qint64>(size));
        };

        for (;;) {
            if (offset + tarBlockSize > fileSize) {
                break;  // tolerate archives without the trailing zero blocks
            }
            std::expected<QByteArray, QString> headerData = m_source->read(offset, tarBlockSize);
            if (!headerData || headerData->size() != tarBlockSize) {
                return std::unexpected(QStringLiteral("Failed to read TAR header at offset %1: %2")
                                           .arg(offset)
                                           .arg(m_source->description()));
            }
            std::memcpy(header.data(), headerData->constData(), tarBlockSize);
            if (std::all_of(header.begin(), header.end(), [](char c) { return c == '\0'; })) {
                break;  // end-of-archive marker
            }
            if (!tarChecksumMatches(header)) {
                return std::unexpected(
                    QStringLiteral("Corrupt TAR header at offset %1: %2").arg(offset).arg(m_source->description()));
            }

            const std::uint64_t headerSize =
                parseTarNumber(reinterpret_cast<const unsigned char*>(header.data()) + 124, 12);
            const char typeflag = header[156];
            const qint64 dataOffset = offset + tarBlockSize;
            if (headerSize > static_cast<std::uint64_t>(std::numeric_limits<qint64>::max())) {
                return std::unexpected(QStringLiteral("TAR entry too large at offset %1").arg(offset));
            }
            const auto paddedFor = [](std::uint64_t size) {
                return static_cast<std::uint64_t>(((size + tarBlockSize - 1) / tarBlockSize) * tarBlockSize);
            };

            if (typeflag == 'L' || typeflag == 'K') {
                std::optional<QString> text;
                if (headerSize <= tarMetadataLimit) {
                    std::expected<QByteArray, QString> data = readData(headerSize);
                    if (!data) {
                        return std::unexpected(data.error());
                    }
                    const qsizetype terminator = data->indexOf('\0');
                    const QByteArray name = terminator < 0 ? *data : data->left(terminator);
                    text = decodeArchiveName(name);
                }
                if (typeflag == 'L') {
                    pendingLongName = text;
                } else {
                    pendingLongLink = text;
                }
                const std::uint64_t paddedSize = paddedFor(headerSize);
                if (paddedSize > static_cast<std::uint64_t>(fileSize - dataOffset)) {
                    return std::unexpected(QStringLiteral("Truncated TAR archive at offset %1: %2")
                                               .arg(offset)
                                               .arg(m_source->description()));
                }
                offset = dataOffset + static_cast<qint64>(paddedSize);
                continue;
            }
            if (typeflag == 'x') {
                if (headerSize <= tarMetadataLimit) {
                    std::expected<QByteArray, QString> data = readData(headerSize);
                    if (!data) {
                        return std::unexpected(data.error());
                    }
                    parsePax(*data, pendingPax);
                }
                const std::uint64_t paddedSize = paddedFor(headerSize);
                if (paddedSize > static_cast<std::uint64_t>(fileSize - dataOffset)) {
                    return std::unexpected(QStringLiteral("Truncated TAR archive at offset %1: %2")
                                               .arg(offset)
                                               .arg(m_source->description()));
                }
                offset = dataOffset + static_cast<qint64>(paddedSize);
                continue;
            }
            if (typeflag == 'g') {
                // Global PAX header: variables apply to every following
                // file. Only mtime is meaningful as a global default here;
                // a global path/linkpath/size would be file-local by
                // definition and is intentionally not applied.
                if (headerSize <= tarMetadataLimit) {
                    std::expected<QByteArray, QString> data = readData(headerSize);
                    if (!data) {
                        return std::unexpected(data.error());
                    }
                    PaxOverrides parsed;
                    parsePax(*data, parsed);
                    if (parsed.mtime) {
                        globalPax.mtime = parsed.mtime;
                    }
                }
                const std::uint64_t paddedSize = paddedFor(headerSize);
                if (paddedSize > static_cast<std::uint64_t>(fileSize - dataOffset)) {
                    return std::unexpected(QStringLiteral("Truncated TAR archive at offset %1: %2")
                                               .arg(offset)
                                               .arg(m_source->description()));
                }
                offset = dataOffset + static_cast<qint64>(paddedSize);
                continue;
            }

            // Regular metadata: a PAX "size" override (from the preceding
            // 'x' header) is authoritative for the stored data length.
            const std::uint64_t size = pendingPax.size.value_or(headerSize);
            const std::uint64_t paddedSize = paddedFor(size);
            if (paddedSize > static_cast<std::uint64_t>(fileSize - dataOffset)) {
                return std::unexpected(QStringLiteral("Truncated TAR archive at offset %1: %2")
                                           .arg(offset)
                                           .arg(m_source->description()));
            }

            std::int64_t mtimeSeconds = 0;
            const std::uint64_t rawMtime =
                parseTarNumber(reinterpret_cast<const unsigned char*>(header.data()) + 136, 12);
            if (rawMtime <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
                mtimeSeconds = static_cast<std::int64_t>(rawMtime);
            }
            if (globalPax.mtime) {
                mtimeSeconds = *globalPax.mtime;
            }
            if (pendingPax.mtime) {
                mtimeSeconds = *pendingPax.mtime;
            }

            QString name;
            if (pendingPax.path) {
                name = *pendingPax.path;
            } else if (pendingLongName) {
                name = *pendingLongName;
            } else {
                name = decodeArchiveName(tarField(header, 0, 100));
                const bool isUstar = std::memcmp(header.data() + 257, "ustar", 5) == 0;
                if (isUstar) {
                    const QByteArray prefix = tarField(header, 345, 155);
                    if (!prefix.isEmpty()) {
                        name = decodeArchiveName(prefix) + u'/' + name;
                    }
                }
            }

            QString linkName;
            if (pendingPax.linkpath) {
                linkName = *pendingPax.linkpath;
            } else if (pendingLongLink) {
                linkName = *pendingLongLink;
            } else {
                linkName = decodeArchiveName(tarField(header, 157, 100));
            }

            pendingLongName.reset();
            pendingLongLink.reset();
            pendingPax = {};

            const bool isDirectory = typeflag == '5' || name.endsWith(u'/');
            const bool isRegularFile = typeflag == '0' || typeflag == '\0' || typeflag == '7';
            const bool isSymlink = typeflag == '2';
            const bool isHardlink = typeflag == '1';
            const std::uint32_t unixMode = static_cast<std::uint32_t>(
                parseTarNumber(reinterpret_cast<const unsigned char*>(header.data()) + 100, 8));
            if (isRegularFile || typeflag == '5' || isSymlink || isHardlink) {
                const std::optional<QString> normalized = normalizeArchivePath(name);
                if (normalized && !normalized->isEmpty()) {
                    BackendEntry item;
                    item.entry.path = *normalized;
                    item.entry.isDirectory = isDirectory && !isSymlink && !isHardlink;
                    item.entry.unixMode = unixMode;
                    item.entry.modifiedTicks = filetimeTicksFromUnixSeconds(mtimeSeconds);
                    if (isSymlink || isHardlink) {
                        const QByteArray targetBytes = linkName.toUtf8();
                        item.entry.isSymlink = isSymlink;
                        item.entry.isHardlink = isHardlink;
                        item.entry.symlinkTarget = linkName;
                        item.entry.size = static_cast<std::uint64_t>(targetBytes.size());
                        item.location.dataOffset = static_cast<std::uint64_t>(dataOffset);
                        item.location.size = static_cast<std::uint64_t>(targetBytes.size());
                        item.location.isSymlink = isSymlink;
                        item.location.symlinkTarget = targetBytes;
                    } else {
                        item.entry.size = item.entry.isDirectory ? 0 : size;
                        item.location.dataOffset = static_cast<std::uint64_t>(dataOffset);
                        item.location.size = size;
                    }
                    entries.push_back(std::move(item));
                } else if (warnings != nullptr) {
                    warnings->push_back({name, QStringLiteral("Unsafe or empty TAR entry name skipped")});
                }
            }
            offset = dataOffset + static_cast<qint64>(paddedSize);
        }
        return {};
    }

    std::expected<QByteArray, QString> read(const EntryLocation& location) const override
    {
        if (location.isSymlink) {
            return location.symlinkTarget;
        }
        if (location.size > static_cast<std::uint64_t>(std::numeric_limits<qsizetype>::max())) {
            return std::unexpected(QStringLiteral("TAR entry is too large: %1").arg(m_source->description()));
        }
        return m_source->read(static_cast<qint64>(location.dataOffset), static_cast<qint64>(location.size));
    }

    std::expected<void, QString> readChunked(const EntryLocation& location, std::uint64_t offset,
                                             std::int64_t length, std::size_t chunkSize, const ChunkSink& sink,
                                             const CancelToken& cancel) const override
    {
        if (location.isSymlink) {
            return ArchiveBackend::readChunked(location, offset, length, chunkSize, sink, cancel);
        }
        if (offset > location.size) {
            return std::unexpected(QStringLiteral("Range offset %1 is past the end of the TAR entry (%2 bytes)")
                                       .arg(offset)
                                       .arg(location.size));
        }
        const std::uint64_t available = location.size - offset;
        const std::uint64_t wanted =
            length < 0 ? available : std::min<std::uint64_t>(available, static_cast<std::uint64_t>(length));
        return m_source->streamRange(location.dataOffset + offset, wanted, chunkSize, sink, cancel);
    }

private:
    std::shared_ptr<TarDataSource> m_source;
};

}  // namespace

std::expected<OpenedArchive, QString> openTarArchive(const QString& archivePath)
{
    auto source = std::make_shared<FileTarDataSource>(archivePath);
    auto backend = std::make_unique<TarBackend>(std::move(source));
    OpenedArchive opened;
    const std::expected<void, QString> result = backend->scan(opened.entries, &opened.warnings);
    if (!result) {
        return std::unexpected(result.error());
    }
    opened.backend = std::move(backend);
    return opened;
}

std::expected<OpenedArchive, QString> openTarArchive(const QByteArray& data, const QString& displayName)
{
    auto source = std::make_shared<MemoryTarDataSource>(displayName, data);
    auto backend = std::make_unique<TarBackend>(std::move(source));
    OpenedArchive opened;
    const std::expected<void, QString> result = backend->scan(opened.entries, &opened.warnings);
    if (!result) {
        return std::unexpected(result.error());
    }
    opened.backend = std::move(backend);
    return opened;
}

}  // namespace fc::detail
