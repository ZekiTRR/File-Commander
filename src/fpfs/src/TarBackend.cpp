#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include <QFile>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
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
    explicit TarBackend(QString archivePath) : m_archivePath(std::move(archivePath)) {}

    std::expected<void, QString> scan(std::vector<BackendEntry>& entries)
    {
        QFile file(m_archivePath);
        if (!file.open(QIODevice::ReadOnly)) {
            return std::unexpected(
                QStringLiteral("Cannot open archive file %1: %2").arg(m_archivePath, file.errorString()));
        }
        const qint64 fileSize = file.size();
        if (fileSize < 2 * tarBlockSize) {
            return std::unexpected(QStringLiteral("Not a TAR archive (file is too small): %1").arg(m_archivePath));
        }

        TarHeader header{};
        qint64 offset = 0;
        std::optional<QString> pendingLongName;
        PaxOverrides pendingPax;

        auto readData = [&](std::uint64_t size) -> std::expected<QByteArray, QString> {
            const qint64 dataOffset = offset + tarBlockSize;
            if (size > static_cast<std::uint64_t>(fileSize - dataOffset)) {
                return std::unexpected(QStringLiteral("Truncated TAR archive: %1").arg(m_archivePath));
            }
            if (!file.seek(dataOffset)) {
                return std::unexpected(QStringLiteral("Cannot seek in archive file: %1").arg(m_archivePath));
            }
            QByteArray data(static_cast<qsizetype>(size), Qt::Uninitialized);
            if (!data.isEmpty() && file.read(data.data(), static_cast<qint64>(size)) != static_cast<qint64>(size)) {
                return std::unexpected(QStringLiteral("Failed to read TAR data: %1").arg(m_archivePath));
            }
            return data;
        };

        for (;;) {
            if (offset + tarBlockSize > fileSize) {
                break;  // tolerate archives without the trailing zero blocks
            }
            if (!file.seek(offset) || file.read(header.data(), tarBlockSize) != tarBlockSize) {
                return std::unexpected(
                    QStringLiteral("Failed to read TAR header at offset %1: %2").arg(offset).arg(m_archivePath));
            }
            if (std::all_of(header.begin(), header.end(), [](char c) { return c == '\0'; })) {
                break;  // end-of-archive marker
            }
            if (!tarChecksumMatches(header)) {
                return std::unexpected(
                    QStringLiteral("Corrupt TAR header at offset %1: %2").arg(offset).arg(m_archivePath));
            }

            const std::uint64_t size = parseTarNumber(reinterpret_cast<const unsigned char*>(header.data()) + 124, 12);
            const char typeflag = header[156];
            const qint64 dataOffset = offset + tarBlockSize;
            if (size > static_cast<std::uint64_t>(std::numeric_limits<qint64>::max())) {
                return std::unexpected(QStringLiteral("TAR entry too large at offset %1").arg(offset));
            }
            const std::uint64_t paddedSize = ((size + tarBlockSize - 1) / tarBlockSize) * tarBlockSize;
            if (paddedSize > static_cast<std::uint64_t>(fileSize - dataOffset)) {
                return std::unexpected(
                    QStringLiteral("Truncated TAR archive at offset %1: %2").arg(offset).arg(m_archivePath));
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
        QFile file(m_archivePath);
        if (!file.open(QIODevice::ReadOnly)) {
            return std::unexpected(
                QStringLiteral("Cannot open archive file %1: %2").arg(m_archivePath, file.errorString()));
        }
        if (!file.seek(static_cast<qint64>(location.dataOffset))) {
            return std::unexpected(QStringLiteral("Cannot seek in archive file: %1").arg(m_archivePath));
        }
        if (location.size > static_cast<std::uint64_t>(std::numeric_limits<qsizetype>::max())) {
            return std::unexpected(QStringLiteral("TAR entry is too large: %1").arg(m_archivePath));
        }
        QByteArray data(static_cast<qsizetype>(location.size), Qt::Uninitialized);
        if (data.isEmpty()) {
            return data;
        }
        const qint64 expected = static_cast<qint64>(data.size());
        if (file.read(data.data(), expected) != expected) {
            return std::unexpected(QStringLiteral("Unexpected end of archive while reading: %1").arg(m_archivePath));
        }
        return data;
    }

private:
    QString m_archivePath;
};

}  // namespace

std::expected<OpenedArchive, QString> openTarArchive(const QString& archivePath)
{
    auto backend = std::make_unique<TarBackend>(archivePath);
    OpenedArchive opened;
    const std::expected<void, QString> result = backend->scan(opened.entries);
    if (!result) {
        return std::unexpected(result.error());
    }
    opened.backend = std::move(backend);
    return opened;
}

}  // namespace fc::detail
