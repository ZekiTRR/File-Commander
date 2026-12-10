#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fccore/PathUtils.h"

#include <QDate>
#include <QDateTime>
#include <QFile>
#include <QSet>
#include <QTime>
#include <QTimeZone>

#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

namespace fc::detail {
namespace {

constexpr qint64 isoLogicalBlockSize = 2048;
constexpr qint64 isoFirstDescriptorSector = 16;
constexpr qint64 isoMaxDescriptorSectors = 64;
constexpr int isoMaxDirectoryDepth = 64;

constexpr unsigned char isoFlagDirectory = 0x02;
constexpr unsigned char isoFlagMultiExtent = 0x80;

std::uint32_t readLe32(const QByteArray& data, qsizetype offset)
{
    return static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset])) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset + 1])) << 8U) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset + 2])) << 16U) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(data[offset + 3])) << 24U);
}

std::int64_t isoModifiedTicks(const char* date)
{
    const int year = 1900 + static_cast<unsigned char>(date[0]);
    const int month = static_cast<unsigned char>(date[1]);
    const int day = static_cast<unsigned char>(date[2]);
    const int hour = static_cast<unsigned char>(date[3]);
    const int minute = static_cast<unsigned char>(date[4]);
    const int second = static_cast<unsigned char>(date[5]);
    // The last byte is the GMT offset in 15 minute units: local time = UTC + offset.
    const int gmtOffset = static_cast<signed char>(date[6]) * 15 * 60;
    const QDateTime local(QDate(year, month, day), QTime(hour, minute, second), QTimeZone::UTC);
    if (!local.isValid()) {
        return 0;
    }
    return filetimeTicksFromUnixSeconds(local.toSecsSinceEpoch() - gmtOffset);
}

class IsoBackend final : public ArchiveBackend
{
public:
    std::expected<void, QString> init(const QString& archivePath, std::vector<BackendEntry>& entries)
    {
        m_path = archivePath;
        QFile file(toWin32Path(m_path));
        if (!file.open(QIODevice::ReadOnly)) {
            return std::unexpected(
                QStringLiteral("Cannot open archive file %1: %2").arg(m_path, file.errorString()));
        }
        m_fileSize = file.size();
        if (m_fileSize < (isoFirstDescriptorSector + 1) * isoLogicalBlockSize) {
            return std::unexpected(QStringLiteral("Not an ISO9660 image (file is too small): %1").arg(m_path));
        }

        QByteArray primary;
        QByteArray joliet;
        for (qint64 sector = isoFirstDescriptorSector; sector < isoFirstDescriptorSector + isoMaxDescriptorSectors; ++sector) {
            if (!file.seek(sector * isoLogicalBlockSize)) {
                break;
            }
            const QByteArray descriptor = file.read(isoLogicalBlockSize);
            if (descriptor.size() < isoLogicalBlockSize) {
                break;
            }
            if (std::memcmp(descriptor.constData() + 1, "CD001", 5) != 0) {
                if (sector == isoFirstDescriptorSector) {
                    return std::unexpected(QStringLiteral("Not an ISO9660 image: %1").arg(m_path));
                }
                break;
            }
            const int type = static_cast<unsigned char>(descriptor[0]);
            if (type == 255) {
                break;  // volume descriptor set terminator
            }
            if (type == 1 && primary.isEmpty()) {
                primary = descriptor;
            } else if (type == 2 && descriptor.mid(88, 2) == QByteArrayLiteral("%/")) {
                joliet = descriptor;  // Joliet supplementary descriptor (UCS-2 names)
            }
        }
        if (primary.isEmpty() && joliet.isEmpty()) {
            return std::unexpected(QStringLiteral("No ISO9660 volume descriptor found: %1").arg(m_path));
        }
        m_joliet = !joliet.isEmpty();
        const QByteArray& chosen = m_joliet ? joliet : primary;

        m_file = &file;
        QSet<QString> skippedMultiExtent;
        const std::expected<void, QString> result =
            walkDirectory(chosen.mid(156, 34), QString(), 0, skippedMultiExtent, entries);
        m_file = nullptr;
        return result;
    }

    std::expected<QByteArray, QString> read(const EntryLocation& location) const override
    {
        if (location.size > static_cast<std::uint64_t>(std::numeric_limits<qsizetype>::max())) {
            return std::unexpected(QStringLiteral("ISO entry is too large: %1").arg(m_path));
        }
        QFile file(toWin32Path(m_path));
        if (!file.open(QIODevice::ReadOnly)) {
            return std::unexpected(
                QStringLiteral("Cannot open archive file %1: %2").arg(m_path, file.errorString()));
        }
        if (!file.seek(static_cast<qint64>(location.dataOffset))) {
            return std::unexpected(QStringLiteral("Cannot seek in archive file: %1").arg(m_path));
        }
        QByteArray data(static_cast<qsizetype>(location.size), Qt::Uninitialized);
        if (!data.isEmpty() && file.read(data.data(), static_cast<qint64>(data.size())) != data.size()) {
            return std::unexpected(QStringLiteral("Unexpected end of ISO image while reading: %1").arg(m_path));
        }
        return data;
    }

private:
    QString decodeName(const QByteArray& raw) const
    {
        QString name;
        if (m_joliet) {
            name.reserve(raw.size() / 2);
            for (qsizetype i = 0; i + 1 < raw.size(); i += 2) {
                name.append(QChar(static_cast<char16_t>((static_cast<unsigned char>(raw[i]) << 8) |
                                                       static_cast<unsigned char>(raw[i + 1]))));
            }
        } else {
            name = decodeArchiveName(raw);
        }
        // Strip the ";1" (or other) version suffix and a mastering trailing dot.
        const qsizetype semicolon = name.lastIndexOf(u';');
        if (semicolon >= 0) {
            name.truncate(semicolon);
        }
        if (name.endsWith(u'.')) {
            name.chop(1);
        }
        return name;
    }

    std::expected<void, QString> walkDirectory(const QByteArray& rootRecord, const QString& parentPath, int depth,
                                               QSet<QString>& skippedMultiExtent, std::vector<BackendEntry>& entries)
    {
        if (rootRecord.size() < 34) {
            return std::unexpected(QStringLiteral("Corrupt ISO directory record: %1").arg(m_path));
        }
        return walkDirectory(readLe32(rootRecord, 2), readLe32(rootRecord, 10), parentPath, depth, skippedMultiExtent,
                             entries);
    }

    std::expected<void, QString> walkDirectory(std::uint32_t extent, std::uint32_t dataLength, const QString& parentPath,
                                               int depth, QSet<QString>& skippedMultiExtent,
                                               std::vector<BackendEntry>& entries)
    {
        if (depth > isoMaxDirectoryDepth) {
            return std::unexpected(QStringLiteral("ISO directory tree is too deep: %1").arg(m_path));
        }
        if (dataLength == 0) {
            return {};
        }
        const std::uint64_t start = static_cast<std::uint64_t>(extent) * isoLogicalBlockSize;
        if (start + dataLength > static_cast<std::uint64_t>(m_fileSize)) {
            return std::unexpected(QStringLiteral("ISO directory record points outside the image: %1").arg(m_path));
        }
        if (m_file == nullptr || !m_file->seek(static_cast<qint64>(start))) {
            return std::unexpected(QStringLiteral("Cannot seek in archive file: %1").arg(m_path));
        }
        const QByteArray directoryData = m_file->read(static_cast<qint64>(dataLength));
        if (directoryData.size() != static_cast<qsizetype>(dataLength)) {
            return std::unexpected(QStringLiteral("Unexpected end of ISO image while reading: %1").arg(m_path));
        }

        qsizetype position = 0;
        while (position < directoryData.size()) {
            const auto recordLength = static_cast<qsizetype>(static_cast<unsigned char>(directoryData[position]));
            if (recordLength == 0) {
                // Records never cross a sector boundary; skip to the next one.
                position = (position / isoLogicalBlockSize + 1) * isoLogicalBlockSize;
                continue;
            }
            if (recordLength < 34 || position + recordLength > directoryData.size()) {
                break;
            }
            const QByteArray record = directoryData.mid(position, recordLength);
            position += recordLength;

            const std::uint32_t recordExtent = readLe32(record, 2);
            const std::uint32_t recordSize = readLe32(record, 10);
            const auto flags = static_cast<unsigned char>(record[25]);
            const qsizetype nameLength = static_cast<unsigned char>(record[32]);
            if (nameLength == 0 || 33 + nameLength > record.size()) {
                continue;
            }
            const QByteArray rawName = record.mid(33, nameLength);
            if (nameLength == 1 && (rawName[0] == '\0' || rawName[0] == '\1')) {
                continue;  // "." and ".."
            }
            const QString name = decodeName(rawName);
            const std::optional<QString> normalized = normalizeArchivePath(name);
            if (!normalized || normalized->isEmpty()) {
                continue;
            }
            const QString fullPath = parentPath.isEmpty() ? *normalized : parentPath + u'/' + *normalized;

            if ((flags & isoFlagMultiExtent) != 0) {
                // Multi-extent files span several records; not supported.
                skippedMultiExtent.insert(fullPath);
                continue;
            }
            if (skippedMultiExtent.contains(fullPath)) {
                continue;
            }

            if ((flags & isoFlagDirectory) != 0) {
                BackendEntry directory;
                directory.entry.path = fullPath;
                directory.entry.isDirectory = true;
                entries.push_back(std::move(directory));
                const std::expected<void, QString> result =
                    walkDirectory(recordExtent, recordSize, fullPath, depth + 1, skippedMultiExtent, entries);
                if (!result) {
                    return result;
                }
                continue;
            }

            BackendEntry item;
            item.entry.path = fullPath;
            item.entry.isDirectory = false;
            item.entry.size = recordSize;
            item.entry.modifiedTicks = isoModifiedTicks(record.constData() + 18);
            item.location.dataOffset = static_cast<std::uint64_t>(recordExtent) * isoLogicalBlockSize;
            item.location.size = recordSize;
            entries.push_back(std::move(item));
        }
        return {};
    }

    QString m_path;
    qint64 m_fileSize = 0;
    bool m_joliet = false;
    QFile* m_file = nullptr;  // only valid during init()
};

}  // namespace

std::expected<OpenedArchive, QString> openIsoArchive(const QString& archivePath)
{
    auto backend = std::make_unique<IsoBackend>();
    OpenedArchive opened;
    const std::expected<void, QString> result = backend->init(archivePath, opened.entries);
    if (!result) {
        return std::unexpected(result.error());
    }
    opened.backend = std::move(backend);
    return opened;
}

}  // namespace fc::detail
