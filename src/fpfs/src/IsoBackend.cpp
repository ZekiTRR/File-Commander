#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fccore/PathUtils.h"

#include <QDate>
#include <QDateTime>
#include <QFile>
#include <QSet>
#include <QTime>
#include <QTimeZone>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace fc::detail {
namespace {

constexpr qint64 isoLogicalBlockSize = 2048;
constexpr qint64 isoFirstDescriptorSector = 16;
constexpr qint64 isoMaxDescriptorSectors = 64;
constexpr int isoMaxDirectoryDepth = 64;
constexpr int isoMaxCeDepth = 8;
// A crafted image can reference the same directory from many records
// (exponential walk) or claim a multi-gigabyte directory (huge allocation).
constexpr std::size_t isoMaxEntries = 250000; // matches RecursiveReadOptions
constexpr std::uint64_t isoMaxDirectoryBytes = 64ull * 1024 * 1024;
constexpr std::uint64_t isoMaxTotalDirectoryBytes = 1ull << 30; // GZ precedent

constexpr unsigned char isoFlagDirectory = 0x02;
constexpr unsigned char isoFlagMultiExtent = 0x80;

// Rock Ridge / SUSP flag bits (NM entry flags and SL component flags).
constexpr unsigned char rrFlagContinue = 0x01;
constexpr unsigned char rrFlagCurrent = 0x02;
constexpr unsigned char rrFlagParent = 0x04;
constexpr unsigned char rrFlagHostOrRoot = 0x08;

// PX mode_t file-type bits: S_IFMT (0170000) and S_IFLNK (0120000).
constexpr std::uint32_t isoPxFileTypeMask = 0xF000;
constexpr std::uint32_t isoPxSymlinkType = 0xA000;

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

// Offset of the System Use field in a directory record: after the fixed
// 33-byte header and the file identifier, padded to an even boundary
// (one padding byte when the identifier length is even).
qsizetype isoSystemUseOffset(const QByteArray& record)
{
    if (record.size() <= 32) {
        return record.size();
    }
    const qsizetype nameLength = static_cast<unsigned char>(record[32]);
    const qsizetype offset = 33 + nameLength + ((nameLength & 1) == 0 ? 1 : 0);
    return offset <= record.size() ? offset : record.size();
}

// Validates a SUSP "SP" entry at offset: signature, length, version byte
// present, and the 0xBE 0xEF check bytes. On success, bytesReserved (the
// number of bytes to skip before SUSP entries start in each record) is set.
bool isoHasSuspSp(const QByteArray& data, qsizetype offset, int* bytesReserved)
{
    if (offset < 0 || offset + 7 > data.size()) {
        return false;
    }
    if (data[offset] != 'S' || data[offset + 1] != 'P') {
        return false;
    }
    if (static_cast<unsigned char>(data[offset + 2]) < 7) {
        return false;
    }
    if (static_cast<unsigned char>(data[offset + 4]) != 0xBE ||
        static_cast<unsigned char>(data[offset + 5]) != 0xEF) {
        return false;
    }
    if (bytesReserved != nullptr) {
        *bytesReserved = static_cast<unsigned char>(data[offset + 6]);
    }
    return true;
}

// Looks for the SUSP "SP" entry of a volume descriptor's root directory:
// either in the descriptor's own root record or in the "." record at the
// start of the root directory extent. Returns false when absent/malformed.
bool detectIsoSuspOffset(const QByteArray& descriptor, QFile& file, qint64 fileSize, int& offsetOut)
{
    offsetOut = 0;
    if (descriptor.size() < 156 + 34) {
        return false;
    }
    qsizetype rootRecordLength = static_cast<unsigned char>(descriptor[156]);
    if (rootRecordLength < 34) {
        rootRecordLength = 34;
    }
    const QByteArray rootRecord = descriptor.mid(156, rootRecordLength);
    if (rootRecord.size() < 34) {
        return false;
    }
    int reserved = 0;
    if (isoHasSuspSp(rootRecord, isoSystemUseOffset(rootRecord), &reserved)) {
        offsetOut = reserved;
        return true;
    }
    const std::uint64_t start =
        static_cast<std::uint64_t>(readLe32(rootRecord, 2)) * static_cast<std::uint64_t>(isoLogicalBlockSize);
    const std::uint64_t dataLength = readLe32(rootRecord, 10);
    if (dataLength == 0 || fileSize < 0) {
        return false;
    }
    qint64 toRead = static_cast<qint64>(dataLength);
    if (toRead > isoLogicalBlockSize) {
        toRead = isoLogicalBlockSize;
    }
    const auto available = static_cast<std::uint64_t>(fileSize);
    if (start > available || static_cast<std::uint64_t>(toRead) > available - start) {
        return false;
    }
    if (!file.seek(static_cast<qint64>(start))) {
        return false;
    }
    const QByteArray firstChunk = file.read(toRead);
    if (firstChunk.size() < 34) {
        return false;
    }
    const qsizetype firstLength = static_cast<unsigned char>(firstChunk[0]);
    if (firstLength < 34 || firstLength > firstChunk.size()) {
        return false;
    }
    const QByteArray firstRecord = firstChunk.left(firstLength);
    // SP is only defined in the "." entry of the root directory.
    if (static_cast<unsigned char>(firstRecord[32]) != 1 || firstRecord[33] != '\0') {
        return false;
    }
    return isoHasSuspSp(firstRecord, isoSystemUseOffset(firstRecord), &offsetOut);
}

// Rock Ridge information collected from one file's System Use entries
// (across its directory record, any multi-extent records, and CE areas).
struct RockRidgeInfo
{
    QByteArray alternateName;  // accumulated NM name bytes (raw)
    bool hasAlternateName = false;
    bool nameContinues = false;  // previous NM entry had CONTINUE set
    QByteArray symlinkTarget;    // accumulated SL target bytes (raw)
    bool hasSymlink = false;     // an SL entry was seen (authoritative)
    bool symlinkContinues = false;
    bool symlinkNeedsSeparator = false;
    std::optional<std::uint32_t> pxMode;
};

class IsoBackend final : public ArchiveBackend
{
public:
    std::expected<void, QString> init(const QString& archivePath, std::vector<BackendEntry>& entries,
                                      std::vector<ArchiveWarning>* warnings = nullptr)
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

        // SUSP/Rock Ridge entries live on the primary volume's directory
        // tree; Joliet tree records carry UCS-2 names but no System Use
        // entries. Prefer the primary tree when it has a valid SP entry
        // (Rock Ridge names win over Joliet), otherwise keep the existing
        // Joliet-over-plain choice. A Joliet tree that itself carries SP is
        // honoured the same way, and NM/SL/PX entries are also parsed
        // per-record below whenever present.
        int primarySuspOffset = 0;
        const bool primaryRockRidge =
            !primary.isEmpty() && detectIsoSuspOffset(primary, file, m_fileSize, primarySuspOffset);
        int jolietSuspOffset = 0;
        const bool jolietRockRidge =
            !primaryRockRidge && !joliet.isEmpty() && detectIsoSuspOffset(joliet, file, m_fileSize, jolietSuspOffset);

        const QByteArray* chosen = &primary;
        if (primaryRockRidge) {
            m_joliet = false;
            m_suspOffset = primarySuspOffset;
        } else if (!joliet.isEmpty()) {
            m_joliet = true;
            m_suspOffset = jolietRockRidge ? jolietSuspOffset : 0;
            chosen = &joliet;
        } else {
            m_joliet = false;
            m_suspOffset = 0;
        }

        m_file = &file;
        m_warnings = warnings;
        m_visitedDirectories.clear();
        m_directoryBytesRead = 0;
        const std::expected<void, QString> result = walkDirectory(chosen->mid(156, 34), QString(), 0, entries);
        m_file = nullptr;
        m_warnings = nullptr;
        return result;
    }

    std::expected<QByteArray, QString> read(const EntryLocation& location) const override
    {
        // Rock Ridge symbolic links have no payload in the image; the
        // payload reported to callers is the link target text (UTF-8).
        // ArchiveProvider treats location.isSymlink entries as links (it
        // creates a real symlink or warns) rather than files.
        if (location.isSymlink) {
            return location.symlinkTarget;
        }

        std::vector<std::pair<std::uint64_t, std::uint64_t>> extents = location.extents;
        if (extents.empty()) {
            extents.emplace_back(location.dataOffset, location.size);
        }
        std::uint64_t totalSize = 0;
        for (const auto& extent : extents) {
            if (extent.second > std::numeric_limits<std::uint64_t>::max() - totalSize ||
                totalSize + extent.second >
                    static_cast<std::uint64_t>(std::numeric_limits<qsizetype>::max())) {
                return std::unexpected(QStringLiteral("ISO entry is too large: %1").arg(m_path));
            }
            totalSize += extent.second;
        }

        QFile file(toWin32Path(m_path));
        if (!file.open(QIODevice::ReadOnly)) {
            return std::unexpected(
                QStringLiteral("Cannot open archive file %1: %2").arg(m_path, file.errorString()));
        }
        const qint64 imageSize = file.size();
        if (imageSize < 0) {
            return std::unexpected(QStringLiteral("Cannot read archive file: %1").arg(m_path));
        }
        const auto imageSizeU = static_cast<std::uint64_t>(imageSize);

        QByteArray data(static_cast<qsizetype>(totalSize), Qt::Uninitialized);
        qsizetype written = 0;
        for (const auto& extent : extents) {
            if (extent.second == 0) {
                continue;  // zero-length extents carry no data (extent may be bogus)
            }
            if (extent.first > imageSizeU || extent.second > imageSizeU - extent.first) {
                return std::unexpected(QStringLiteral("ISO entry points outside the image: %1").arg(m_path));
            }
            if (!file.seek(static_cast<qint64>(extent.first))) {
                return std::unexpected(QStringLiteral("Cannot seek in archive file: %1").arg(m_path));
            }
            const qsizetype chunkSize = static_cast<qsizetype>(extent.second);
            if (file.read(data.data() + written, chunkSize) != chunkSize) {
                return std::unexpected(QStringLiteral("Unexpected end of ISO image while reading: %1").arg(m_path));
            }
            written += chunkSize;
        }
        return data;
    }

    // Streaming read over the entry extents: the image is opened once and
    // extents are copied through the range filter in chunkSize pieces, so
    // extraction never allocates the whole entry.
    std::expected<void, QString> readChunked(const EntryLocation& location, std::uint64_t offset,
                                             std::int64_t length, std::size_t chunkSize, const ChunkSink& sink,
                                             const CancelToken& cancel) const override
    {
        if (location.isSymlink) {
            return ArchiveBackend::readChunked(location, offset, length, chunkSize, sink, cancel);
        }
        if (!sink) {
            return std::unexpected(QStringLiteral("Chunk sink is required"));
        }
        std::vector<std::pair<std::uint64_t, std::uint64_t>> extents = location.extents;
        if (extents.empty()) {
            extents.emplace_back(location.dataOffset, location.size);
        }
        QFile file(toWin32Path(m_path));
        if (!file.open(QIODevice::ReadOnly)) {
            return std::unexpected(
                QStringLiteral("Cannot open archive file %1: %2").arg(m_path, file.errorString()));
        }
        const qint64 imageSize = file.size();
        if (imageSize < 0) {
            return std::unexpected(QStringLiteral("Cannot read archive file: %1").arg(m_path));
        }
        const auto imageSizeU = static_cast<std::uint64_t>(imageSize);
        ChunkRangeFilter filter;
        filter.offset = offset;
        filter.length = length;
        QByteArray buffer(static_cast<qsizetype>(sanitizeChunkSize(chunkSize)), Qt::Uninitialized);
        for (const auto& extent : extents) {
            if (filter.satisfied()) {
                break;
            }
            if (extent.second == 0) {
                continue;
            }
            if (extent.first > imageSizeU || extent.second > imageSizeU - extent.first) {
                return std::unexpected(QStringLiteral("ISO entry points outside the image: %1").arg(m_path));
            }
            if (!file.seek(static_cast<qint64>(extent.first))) {
                return std::unexpected(QStringLiteral("Cannot seek in archive file: %1").arg(m_path));
            }
            std::uint64_t remaining = extent.second;
            while (remaining > 0 && !filter.satisfied()) {
                if (cancel.isCancelled()) {
                    return std::unexpected(QStringLiteral("Reading cancelled"));
                }
                const qint64 piece = static_cast<qint64>(std::min<std::uint64_t>(remaining, buffer.size()));
                const qint64 got = file.read(buffer.data(), piece);
                if (got != piece) {
                    return std::unexpected(QStringLiteral("Unexpected end of ISO image while reading: %1").arg(m_path));
                }
                if (auto result = filter.push(QByteArray(buffer.constData(), got), sink, cancel); !result) {
                    return result;
                }
                remaining -= static_cast<std::uint64_t>(got);
            }
        }
        return {};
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
                                               std::vector<BackendEntry>& entries)
    {
        if (rootRecord.size() < 34) {
            return std::unexpected(QStringLiteral("Corrupt ISO directory record: %1").arg(m_path));
        }
        const std::vector<std::pair<std::uint64_t, std::uint64_t>> extents{
            {static_cast<std::uint64_t>(readLe32(rootRecord, 2)) * static_cast<std::uint64_t>(isoLogicalBlockSize),
             static_cast<std::uint64_t>(readLe32(rootRecord, 10))}};
        return walkDirectory(extents, parentPath, depth, entries);
    }

    std::expected<void, QString> walkDirectory(const std::vector<std::pair<std::uint64_t, std::uint64_t>>& directoryExtents,
                                               const QString& parentPath, int depth,
                                               std::vector<BackendEntry>& entries)
    {
        if (depth > isoMaxDirectoryDepth) {
            return std::unexpected(QStringLiteral("ISO directory tree is too deep: %1").arg(m_path));
        }
        // Identity of a directory = its normalized extent list. A crafted
        // record that points back to an ancestor (or fans out to the same
        // extent) is walked once instead of exponentially.
        {
            std::vector<std::pair<std::uint64_t, std::uint64_t>> keyExtents;
            for (const auto& extent : directoryExtents) {
                if (extent.second != 0) {
                    keyExtents.push_back(extent);
                }
            }
            std::sort(keyExtents.begin(), keyExtents.end());
            keyExtents.erase(std::unique(keyExtents.begin(), keyExtents.end()), keyExtents.end());
            QString key;
            for (const auto& [offset, length] : keyExtents) {
                key += QString::number(offset) + u':' + QString::number(length) + u'|';
            }
            if (m_visitedDirectories.contains(key)) {
                if (m_warnings != nullptr) {
                    m_warnings->push_back(
                        {parentPath, QStringLiteral("ISO directory referenced more than once; subtree skipped")});
                }
                return {};
            }
            m_visitedDirectories.insert(key);
        }
        std::uint64_t totalLength = 0;
        for (const auto& extent : directoryExtents) {
            if (extent.second > std::numeric_limits<std::uint64_t>::max() - totalLength ||
                totalLength + extent.second >
                    static_cast<std::uint64_t>(std::numeric_limits<qsizetype>::max())) {
                return std::unexpected(QStringLiteral("ISO directory is too large: %1").arg(m_path));
            }
            totalLength += extent.second;
        }
        if (totalLength == 0) {
            return {};
        }
        if (totalLength > isoMaxDirectoryBytes) {
            return std::unexpected(QStringLiteral("ISO limit: directory is too large (%1 bytes): %2")
                                       .arg(totalLength).arg(m_path));
        }
        if (m_directoryBytesRead > isoMaxTotalDirectoryBytes - totalLength) {
            return std::unexpected(QStringLiteral("ISO limit: directory data exceeds the total limit: %1").arg(m_path));
        }
        m_directoryBytesRead += totalLength;
        if (m_file == nullptr || m_fileSize < 0) {
            return std::unexpected(QStringLiteral("Cannot seek in archive file: %1").arg(m_path));
        }
        const auto fileSize = static_cast<std::uint64_t>(m_fileSize);
        QByteArray directoryData(static_cast<qsizetype>(totalLength), Qt::Uninitialized);
        qsizetype written = 0;
        for (const auto& extent : directoryExtents) {
            if (extent.second == 0) {
                continue;
            }
            if (extent.first > fileSize || extent.second > fileSize - extent.first) {
                return std::unexpected(QStringLiteral("ISO directory record points outside the image: %1").arg(m_path));
            }
            if (!m_file->seek(static_cast<qint64>(extent.first))) {
                return std::unexpected(QStringLiteral("Cannot seek in archive file: %1").arg(m_path));
            }
            const qsizetype chunkSize = static_cast<qsizetype>(extent.second);
            if (m_file->read(directoryData.data() + written, chunkSize) != chunkSize) {
                return std::unexpected(QStringLiteral("Unexpected end of ISO image while reading: %1").arg(m_path));
            }
            written += chunkSize;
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

            if (entries.size() >= isoMaxEntries) {
                return std::unexpected(QStringLiteral("ISO limit: image has too many entries (limit %1): %2")
                                           .arg(isoMaxEntries).arg(m_path));
            }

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

            // Collect this file's extents: a record with the multi-extent
            // flag is followed immediately by the next record for the same
            // file, until a record without the flag. Rock Ridge entries are
            // merged across all of the file's records in order.
            std::vector<std::pair<std::uint64_t, std::uint64_t>> extents{
                {static_cast<std::uint64_t>(recordExtent) * static_cast<std::uint64_t>(isoLogicalBlockSize),
                 static_cast<std::uint64_t>(recordSize)}};
            RockRidgeInfo rockRidge;
            parseRockRidgeExtensions(record, rockRidge);
            unsigned char currentFlags = flags;
            while ((currentFlags & isoFlagMultiExtent) != 0) {
                qsizetype nextPosition = position;
                QByteArray nextRecord;
                bool found = false;
                while (nextPosition < directoryData.size()) {
                    const auto nextLength =
                        static_cast<qsizetype>(static_cast<unsigned char>(directoryData[nextPosition]));
                    if (nextLength == 0) {
                        nextPosition = (nextPosition / isoLogicalBlockSize + 1) * isoLogicalBlockSize;
                        continue;
                    }
                    if (nextLength < 34 || nextPosition + nextLength > directoryData.size()) {
                        break;
                    }
                    nextRecord = directoryData.mid(nextPosition, nextLength);
                    found = true;
                    break;
                }
                if (!found) {
                    break;  // truncated continuation chain: keep what was collected
                }
                position = nextPosition + nextRecord.size();
                const qsizetype nextNameLength = static_cast<unsigned char>(nextRecord[32]);
                if (nextNameLength == 0 || 33 + nextNameLength > nextRecord.size()) {
                    break;
                }
                if (nextNameLength == 1 && (nextRecord[33] == '\0' || nextRecord[33] == '\1')) {
                    break;
                }
                currentFlags = static_cast<unsigned char>(nextRecord[25]);
                extents.emplace_back(
                    static_cast<std::uint64_t>(readLe32(nextRecord, 2)) * static_cast<std::uint64_t>(isoLogicalBlockSize),
                    static_cast<std::uint64_t>(readLe32(nextRecord, 10)));
                parseRockRidgeExtensions(nextRecord, rockRidge);
            }
            std::uint64_t totalSize = 0;
            for (const auto& extent : extents) {
                totalSize = extent.second > std::numeric_limits<std::uint64_t>::max() - totalSize
                                ? std::numeric_limits<std::uint64_t>::max()
                                : totalSize + extent.second;
            }

            // Name preference: Rock Ridge NM > Joliet/plain ISO name.
            QString name;
            if (!rockRidge.alternateName.isEmpty()) {
                name = decodeArchiveName(rockRidge.alternateName);
            }
            if (name.isEmpty()) {
                name = decodeName(rawName);
            }
            const std::optional<QString> normalized = normalizeArchivePath(name);
            if (!normalized || normalized->isEmpty()) {
                if (m_warnings != nullptr) {
                    m_warnings->push_back({name, QStringLiteral("Unsafe or empty ISO entry name skipped")});
                }
                continue;
            }
            const QString fullPath = parentPath.isEmpty() ? *normalized : parentPath + u'/' + *normalized;

            // The SL entry itself is authoritative for symbolic links; PX
            // mode (S_IFLNK) corroborates it. A symlink is never a
            // directory, even when it points at one.
            const bool pxIsSymlink = rockRidge.pxMode.has_value() &&
                                     ((*rockRidge.pxMode & isoPxFileTypeMask) == isoPxSymlinkType);
            const bool isSymlink = rockRidge.hasSymlink || pxIsSymlink;

            if (!isSymlink && (flags & isoFlagDirectory) != 0) {
                BackendEntry directory;
                directory.entry.path = fullPath;
                directory.entry.isDirectory = true;
                directory.entry.modifiedTicks = isoModifiedTicks(record.constData() + 18);
                if (rockRidge.pxMode) {
                    directory.entry.unixMode = *rockRidge.pxMode;
                }
                directory.location.dataOffset = extents.front().first;
                directory.location.size = totalSize;
                directory.location.extents = extents;
                entries.push_back(std::move(directory));
                const std::expected<void, QString> result =
                    walkDirectory(extents, fullPath, depth + 1, entries);
                if (!result) {
                    return result;
                }
                continue;
            }

            BackendEntry item;
            item.entry.path = fullPath;
            item.entry.isDirectory = false;
            item.entry.modifiedTicks = isoModifiedTicks(record.constData() + 18);
            if (rockRidge.pxMode) {
                item.entry.unixMode = *rockRidge.pxMode;
            }
            if (isSymlink) {
                const QString target = decodeArchiveName(rockRidge.symlinkTarget);
                const QByteArray targetBytes = target.toUtf8();
                item.entry.isSymlink = true;
                item.entry.symlinkTarget = target;
                item.entry.size = static_cast<std::uint64_t>(targetBytes.size());
                item.location.dataOffset = extents.front().first;
                item.location.size = static_cast<std::uint64_t>(targetBytes.size());
                item.location.isSymlink = true;
                item.location.symlinkTarget = targetBytes;
            } else {
                item.entry.size = totalSize;
                item.location.dataOffset = extents.front().first;
                item.location.size = totalSize;
                item.location.extents = extents;
            }
            entries.push_back(std::move(item));
        }
        return {};
    }

    // Parses the System Use entries of one directory record into info.
    void parseRockRidgeExtensions(const QByteArray& record, RockRidgeInfo& info)
    {
        qsizetype start = isoSystemUseOffset(record);
        int reserved = 0;
        if (isoHasSuspSp(record, start, &reserved)) {
            // This record starts with SP itself: skip it and use its own
            // reserved-byte count instead of the volume-wide one.
            start += 7 + reserved;
        } else {
            start += m_suspOffset;
        }
        QSet<std::uint64_t> visitedCeAreas;
        parseSystemUseSegment(record, start, record.size(), 0, visitedCeAreas, info);
    }

    // Parses one contiguous run of System Use entries in data[start, end).
    // Continuation (CE) areas referenced from the run are followed after
    // the run, depth-capped, with visited areas skipped so malformed CE
    // chains (cycles, out-of-image areas) cannot loop or crash the walk.
    void parseSystemUseSegment(const QByteArray& data, qsizetype start, qsizetype end, int ceDepth,
                               QSet<std::uint64_t>& visitedCeAreas, RockRidgeInfo& info)
    {
        struct ContinuationArea
        {
            std::uint32_t blockLocation = 0;
            std::uint32_t offset = 0;
            std::uint32_t length = 0;
        };
        std::vector<ContinuationArea> continuationAreas;

        qsizetype position = start;
        while (position + 4 <= end) {
            const auto signature0 = static_cast<unsigned char>(data[position]);
            const auto signature1 = static_cast<unsigned char>(data[position + 1]);
            const auto entryLength = static_cast<qsizetype>(static_cast<unsigned char>(data[position + 2]));
            if (entryLength < 4 || position + entryLength > end) {
                break;  // malformed or padding: stop this segment
            }
            const qsizetype entryEnd = position + entryLength;

            if (signature0 == 'C' && signature1 == 'E') {
                // CE (28 bytes): block location, offset and length, each a
                // both-endian 32-bit integer; the LE halves are at +4/+12/+20.
                if (entryLength >= 28) {
                    ContinuationArea area;
                    area.blockLocation = readLe32(data, position + 4);
                    area.offset = readLe32(data, position + 12);
                    area.length = readLe32(data, position + 20);
                    continuationAreas.push_back(area);
                }
            } else if (signature0 == 'N' && signature1 == 'M') {
                if (entryLength >= 5) {
                    const auto nmFlags = static_cast<unsigned char>(data[position + 4]);
                    if (!info.nameContinues) {
                        info.alternateName.clear();
                    }
                    if ((nmFlags & rrFlagHostOrRoot) != 0) {
                        // HOST: this fragment names the host, not the file.
                    } else if ((nmFlags & rrFlagCurrent) != 0) {
                        info.alternateName.append(".");
                        info.hasAlternateName = true;
                    } else if ((nmFlags & rrFlagParent) != 0) {
                        info.alternateName.append("..");
                        info.hasAlternateName = true;
                    } else {
                        info.alternateName.append(data.mid(position + 5, entryLength - 5));
                        info.hasAlternateName = true;
                    }
                    info.nameContinues = (nmFlags & rrFlagContinue) != 0;
                }
            } else if (signature0 == 'P' && signature1 == 'X') {
                // PX: mode_t is the first both-endian 32-bit field (LE at +4).
                if (entryLength >= 12) {
                    info.pxMode = readLe32(data, position + 4);
                }
            } else if (signature0 == 'S' && signature1 == 'L') {
                if (entryLength >= 5) {
                    parseSymlinkEntry(data, position + 5, entryEnd, info);
                    // Entry-level CONTINUE (byte 4) chains the next SL entry.
                    info.symlinkContinues =
                        (static_cast<unsigned char>(data[position + 4]) & rrFlagContinue) != 0;
                }
            } else if (signature0 == 'S' && signature1 == 'T') {
                break;  // ST: end of SUSP entries in this segment
            }
            // 'SP' here was already consumed by the caller, 'ER' is
            // informational only, and 'TF' timestamps are skipped (the
            // ISO 9660 recording date is kept); all lengths were validated.

            position = entryEnd;
        }

        if (ceDepth >= isoMaxCeDepth) {
            return;
        }
        for (const ContinuationArea& area : continuationAreas) {
            const std::uint64_t areaOffset =
                static_cast<std::uint64_t>(area.blockLocation) * static_cast<std::uint64_t>(isoLogicalBlockSize) +
                area.offset;
            if (visitedCeAreas.contains(areaOffset)) {
                continue;  // CE cycle / duplicate reference
            }
            visitedCeAreas.insert(areaOffset);
            const std::optional<QByteArray> areaData =
                readContinuationArea(area.blockLocation, area.offset, area.length);
            if (!areaData) {
                continue;
            }
            parseSystemUseSegment(*areaData, 0, areaData->size(), ceDepth + 1, visitedCeAreas, info);
        }
    }

    // Parses the components of one SL entry body in data[start, end):
    // each component is (flags, length, bytes). Components are joined with
    // '/', except CONTINUE components concatenate directly with the next
    // fragment, CURRENT contributes ".", PARENT "..", and HOST/ROOT (flag
    // 8, its SL meaning) a leading '/'.
    void parseSymlinkEntry(const QByteArray& data, qsizetype start, qsizetype end, RockRidgeInfo& info)
    {
        info.hasSymlink = true;
        if (!info.symlinkContinues) {
            info.symlinkTarget.clear();
            info.symlinkNeedsSeparator = false;
        }
        qsizetype position = start;
        while (position + 2 <= end) {
            const auto componentFlags = static_cast<unsigned char>(data[position]);
            const auto componentLength = static_cast<qsizetype>(static_cast<unsigned char>(data[position + 1]));
            position += 2;
            if (position + componentLength > end) {
                break;  // malformed component: stop this SL entry
            }
            if ((componentFlags & rrFlagHostOrRoot) != 0) {
                if (info.symlinkNeedsSeparator) {
                    info.symlinkTarget.append('/');
                }
                info.symlinkTarget.append('/');
                info.symlinkNeedsSeparator = false;
            } else {
                if (info.symlinkNeedsSeparator) {
                    info.symlinkTarget.append('/');
                }
                if ((componentFlags & rrFlagCurrent) != 0) {
                    info.symlinkTarget.append(".");
                } else if ((componentFlags & rrFlagParent) != 0) {
                    info.symlinkTarget.append("..");
                } else {
                    info.symlinkTarget.append(data.mid(position, componentLength));
                }
                info.symlinkNeedsSeparator = (componentFlags & rrFlagContinue) == 0;
            }
            position += componentLength;
        }
    }

    std::optional<QByteArray> readContinuationArea(std::uint32_t blockLocation, std::uint32_t offset,
                                                   std::uint32_t length) const
    {
        if (length == 0) {
            return QByteArray{};
        }
        if (m_file == nullptr || m_fileSize < 0) {
            return std::nullopt;
        }
        const std::uint64_t areaOffset =
            static_cast<std::uint64_t>(blockLocation) * static_cast<std::uint64_t>(isoLogicalBlockSize) + offset;
        const auto fileSize = static_cast<std::uint64_t>(m_fileSize);
        if (areaOffset > fileSize || length > fileSize - areaOffset) {
            return std::nullopt;  // outside the image: ignore this CE reference
        }
        if (!m_file->seek(static_cast<qint64>(areaOffset))) {
            return std::nullopt;
        }
        QByteArray areaData(static_cast<qsizetype>(length), Qt::Uninitialized);
        if (m_file->read(areaData.data(), static_cast<qint64>(length)) != static_cast<qint64>(length)) {
            return std::nullopt;
        }
        return areaData;
    }

    QString m_path;
    qint64 m_fileSize = 0;
    bool m_joliet = false;
    int m_suspOffset = 0;     // bytes to skip before SUSP entries (from SP, usually 0)
    QFile* m_file = nullptr;  // only valid during init()
    std::vector<ArchiveWarning>* m_warnings = nullptr; // only valid during init()
    QSet<QString> m_visitedDirectories; // normalized extent lists, per walk
    std::uint64_t m_directoryBytesRead = 0;
};

}  // namespace

std::expected<OpenedArchive, QString> openIsoArchive(const QString& archivePath)
{
    auto backend = std::make_unique<IsoBackend>();
    OpenedArchive opened;
    const std::expected<void, QString> result = backend->init(archivePath, opened.entries, &opened.warnings);
    if (!result) {
        return std::unexpected(result.error());
    }
    opened.backend = std::move(backend);
    return opened;
}

}  // namespace fc::detail
