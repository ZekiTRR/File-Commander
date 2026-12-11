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
    std::optional<std::int64_t> mtime;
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

// Minimal PAX extended header parser: only "path" and "mtime" are honoured.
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
                } else if (key == "mtime") {
                    overrides.mtime = parsePaxSeconds(value);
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

    std::expected<void, QString> scan(std::vector<BackendEntry>& entries)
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
        std::optional<QString> pendingLongName;
        PaxOverrides pendingPax;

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

            const std::uint64_t size = parseTarNumber(reinterpret_cast<const unsigned char*>(header.data()) + 124, 12);
            const char typeflag = header[156];
            const qint64 dataOffset = offset + tarBlockSize;
            if (size > static_cast<std::uint64_t>(std::numeric_limits<qint64>::max())) {
                return std::unexpected(QStringLiteral("TAR entry too large at offset %1").arg(offset));
            }
            const std::uint64_t paddedSize = ((size + tarBlockSize - 1) / tarBlockSize) * tarBlockSize;
            if (paddedSize > static_cast<std::uint64_t>(fileSize - dataOffset)) {
                return std::unexpected(QStringLiteral("Truncated TAR archive at offset %1: %2")
                                           .arg(offset)
                                           .arg(m_source->description()));
            }

            if (typeflag == 'L') {
                pendingLongName.reset();
                if (size <= tarMetadataLimit) {
                    std::expected<QByteArray, QString> data = readData(size);
                    if (!data) {
                        return std::unexpected(data.error());
                    }
                    const qsizetype terminator = data->indexOf('\0');
                    const QByteArray name = terminator < 0 ? *data : data->left(terminator);
                    pendingLongName = decodeArchiveName(name);
                }
                offset = dataOffset + static_cast<qint64>(paddedSize);
                continue;
            }
            if (typeflag == 'x') {
                if (size <= tarMetadataLimit) {
                    std::expected<QByteArray, QString> data = readData(size);
                    if (!data) {
                        return std::unexpected(data.error());
                    }
                    parsePax(*data, pendingPax);
                }
                offset = dataOffset + static_cast<qint64>(paddedSize);
                continue;
            }
            if (typeflag == 'g' || typeflag == 'K') {
                offset = dataOffset + static_cast<qint64>(paddedSize);
                continue;  // global PAX headers and GNU long link names are ignored
            }

            std::int64_t mtimeSeconds = 0;
            const std::uint64_t rawMtime =
                parseTarNumber(reinterpret_cast<const unsigned char*>(header.data()) + 136, 12);
            if (rawMtime <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
                mtimeSeconds = static_cast<std::int64_t>(rawMtime);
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
            pendingLongName.reset();
            pendingPax = {};

            const bool isDirectory = typeflag == '5' || name.endsWith(u'/');
            const bool isRegularFile = typeflag == '0' || typeflag == '\0' || typeflag == '7';
            if (isRegularFile || typeflag == '5') {
                const std::optional<QString> normalized = normalizeArchivePath(name);
                if (normalized && !normalized->isEmpty()) {
                    BackendEntry item;
                    item.entry.path = *normalized;
                    item.entry.isDirectory = isDirectory;
                    item.entry.size = isDirectory ? 0 : size;
                    item.entry.modifiedTicks = filetimeTicksFromUnixSeconds(mtimeSeconds);
                    item.location.dataOffset = static_cast<std::uint64_t>(dataOffset);
                    item.location.size = size;
                    entries.push_back(std::move(item));
                }
            }
            offset = dataOffset + static_cast<qint64>(paddedSize);
        }
        return {};
    }

    std::expected<QByteArray, QString> read(const EntryLocation& location) const override
    {
        if (location.size > static_cast<std::uint64_t>(std::numeric_limits<qsizetype>::max())) {
            return std::unexpected(QStringLiteral("TAR entry is too large: %1").arg(m_source->description()));
        }
        return m_source->read(static_cast<qint64>(location.dataOffset), static_cast<qint64>(location.size));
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
    const std::expected<void, QString> result = backend->scan(opened.entries);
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
    const std::expected<void, QString> result = backend->scan(opened.entries);
    if (!result) {
        return std::unexpected(result.error());
    }
    opened.backend = std::move(backend);
    return opened;
}

}  // namespace fc::detail
