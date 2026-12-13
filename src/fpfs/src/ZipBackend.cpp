#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"

#include "miniz.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QUuid>

#include <array>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

namespace fc::detail {
namespace {

class FileHandle
{
public:
    FileHandle() = default;
    ~FileHandle() { reset(); }
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;

    void reset(std::FILE* file = nullptr) noexcept
    {
        if (m_file != nullptr) {
            std::fclose(m_file);
        }
        m_file = file;
    }

    [[nodiscard]] std::FILE* get() const noexcept { return m_file; }

private:
    std::FILE* m_file = nullptr;
};

#ifdef _WIN32
// Opens the archive with full sharing (including FILE_SHARE_DELETE) so a
// cached provider never locks the .zip against deletion/renaming from
// elsewhere, then wraps the handle as a CRT FILE* for miniz.
std::FILE* openShareableFile(const QString& archivePath)
{
    const std::wstring widePath = toWin32Path(archivePath).toStdWString();
    const HANDLE handle = CreateFileW(widePath.c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return nullptr;
    }
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_BINARY);
    if (fd < 0) {
        CloseHandle(handle);
        return nullptr;
    }
    std::FILE* file = _fdopen(fd, "rb");
    if (file == nullptr) {
        _close(fd);
    }
    return file;
}
#endif

bool matchesPattern(const QString& name, const QString& pattern)
{
    // Not static: this helper is called with several different patterns.
    const QRegularExpression re(pattern, QRegularExpression::CaseInsensitiveOption);
    return re.match(name).hasMatch();
}

// Reads the End Of Central Directory record near the end of a ZIP file and
// reports whether it declares a multi-disk (split) archive. std::nullopt
// when no EOCD record is found (e.g. ZIP64-only locator layout).
std::optional<bool> zipLooksMultiDisk(const QString& path)
{
    QFile file(toWin32Path(path));
    if (!file.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    const qint64 size = file.size();
    if (size < 22) {
        return std::nullopt;
    }
    const qint64 tailSize = std::min<qint64>(size, 22 + 65535);
    if (!file.seek(size - tailSize)) {
        return std::nullopt;
    }
    const QByteArray tail = file.read(tailSize);
    for (qsizetype i = tail.size() - 22; i >= 0; --i) {
        if (static_cast<unsigned char>(tail[i]) == 0x50 && static_cast<unsigned char>(tail[i + 1]) == 0x4B &&
            static_cast<unsigned char>(tail[i + 2]) == 0x05 && static_cast<unsigned char>(tail[i + 3]) == 0x06) {
            const auto u16 = [&tail, i](qsizetype at) {
                return static_cast<std::uint32_t>(static_cast<unsigned char>(tail[i + at])) |
                       (static_cast<std::uint32_t>(static_cast<unsigned char>(tail[i + at + 1])) << 8U);
            };
            const std::uint32_t diskNumber = u16(4);
            const std::uint32_t cdStartDisk = u16(6);
            const std::uint32_t entriesThisDisk = u16(8);
            const std::uint32_t totalEntries = u16(10);
            return diskNumber != 0 || cdStartDisk != 0 || entriesThisDisk != totalEntries;
        }
    }
    return std::nullopt;
}

class ZipBackend final : public ArchiveBackend
{
public:
    ZipBackend() = default;
    ~ZipBackend() override
    {
        if (m_open) {
            mz_zip_reader_end(&m_archive);
        }
        m_file.reset();
        if (!m_ownedTempPath.isEmpty()) {
            QFile::remove(m_ownedTempPath);
        }
    }

    // Takes ownership of the concatenated temporary file backing a
    // multi-volume set; removed when this backend dies.
    void adoptTempFile(const QString& tempPath, const QString& displayPath)
    {
        m_ownedTempPath = tempPath;
        m_archivePath = displayPath;
    }

    std::expected<void, QString> init(const QString& archivePath, std::vector<BackendEntry>& entries,
                                      std::vector<ArchiveWarning>* warnings = nullptr)
    {
        m_archivePath = archivePath;
#ifdef _WIN32
        std::FILE* file = openShareableFile(archivePath);
#else
        std::FILE* file = std::fopen(toWin32Path(archivePath).toLocal8Bit().constData(), "rb");
#endif
        if (file == nullptr) {
            return std::unexpected(QStringLiteral("Cannot open archive file: %1").arg(archivePath));
        }
        m_file.reset(file);

        if (_fseeki64(file, 0, SEEK_END) != 0) {
            return std::unexpected(QStringLiteral("Cannot determine archive size: %1").arg(archivePath));
        }
        const long long fileSize = _ftelli64(file);
        if (fileSize < 0 || _fseeki64(file, 0, SEEK_SET) != 0) {
            return std::unexpected(QStringLiteral("Cannot determine archive size: %1").arg(archivePath));
        }

        if (mz_zip_reader_init_cfile(&m_archive, file, static_cast<mz_uint64>(fileSize), 0) == 0) {
            return std::unexpected(QStringLiteral("Not a valid ZIP archive: %1 (%2)").arg(archivePath, lastError()));
        }
        m_open = true;

        const mz_uint fileCount = mz_zip_reader_get_num_files(&m_archive);
        entries.reserve(entries.size() + fileCount);
        for (mz_uint index = 0; index < fileCount; ++index) {
            mz_zip_archive_file_stat stat{};
            if (mz_zip_reader_file_stat(&m_archive, index, &stat) == 0) {
                if (warnings != nullptr) {
                    warnings->push_back({QStringLiteral("entry %1").arg(index),
                                         QStringLiteral("Unreadable ZIP entry skipped: %1").arg(lastError())});
                }
                continue;  // skip unreadable entries instead of failing the whole archive
            }
            const QByteArrayView rawName(stat.m_filename, static_cast<qsizetype>(std::strlen(stat.m_filename)));
            // Flag-aware ZIP name decoding (general-purpose bit 11 = UTF-8;
            // without it the name is CP437 per spec — see ArchiveUtils).
            const QString name = decodeArchiveName(rawName, (stat.m_bit_flag & 0x0800U) != 0);
            const bool isDirectory = stat.m_is_directory != 0 || name.endsWith(u'/');
            const std::optional<QString> normalized = normalizeArchivePath(name);
            if (!normalized || normalized->isEmpty()) {
                if (warnings != nullptr) {
                    warnings->push_back({name, QStringLiteral("Unsafe or empty ZIP entry name skipped")});
                }
                continue;  // empty or unsafe entry
            }
            // Unix file type/mode live in the high two bytes of the external
            // attributes when the creator OS is Unix (versionMadeBy host 3).
            const std::uint32_t hostOs = (static_cast<std::uint32_t>(stat.m_version_made_by) >> 8U) & 0xFFU;
            const std::uint32_t unixMode = hostOs == 3 ? (stat.m_external_attr >> 16U) : 0;
            const bool isSymlink = !isDirectory && (unixMode & 0xF000U) == 0xA000U;
            BackendEntry item;
            item.entry.path = *normalized;
            item.entry.isDirectory = isDirectory;
            item.entry.isSymlink = isSymlink;
            item.entry.unixMode = unixMode;
            item.entry.size = isDirectory ? 0 : static_cast<std::uint64_t>(stat.m_uncomp_size);
            const std::int64_t mtimeSeconds = static_cast<std::int64_t>(stat.m_time);
            item.entry.modifiedTicks = mtimeSeconds < 0 ? 0 : filetimeTicksFromUnixSeconds(mtimeSeconds);
            item.entry.compressedSize = stat.m_comp_size;
            item.entry.crc32 = stat.m_crc32;
            item.entry.isEncrypted = (stat.m_bit_flag & 1U) != 0;
            item.entry.compressionMethod =
                stat.m_method == 0 ? QStringLiteral("store")
                : stat.m_method == 8
                    ? QStringLiteral("deflate")
                    : QStringLiteral("method-%1").arg(stat.m_method);
            item.location.entryIndex = index;
            entries.push_back(std::move(item));
        }
        // Keep the initialized reader (parsed central directory) and the
        // file handle for the provider's lifetime: reopening and reparsing
        // the central directory on every read made extracting many entries
        // quadratic. The handle is opened with FILE_SHARE_DELETE (see
        // openShareableFile), so holding it does not block deleting or
        // renaming the .zip from elsewhere; reads then serve the snapshot
        // the listing was built from.
        return {};
    }

    std::expected<QByteArray, QString> read(const EntryLocation& location) const override
    {
        // miniz reader state (including its last-error field) is not
        // thread-safe, so serialize reads on the cached archive.
        const std::lock_guard lock(m_mutex);
        if (!m_open) {
            return std::unexpected(QStringLiteral("Cannot open archive file: %1").arg(m_archivePath));
        }
        mz_zip_archive& archive = m_archive;
        const auto archiveError = [&archive] {
            return QString::fromUtf8(mz_zip_get_error_string(mz_zip_get_last_error(&archive)));
        };

        mz_zip_archive_file_stat stat{};
        if (mz_zip_reader_file_stat(&archive, location.entryIndex, &stat) == 0) {
            return std::unexpected(QStringLiteral("ZIP entry %1 is unreadable: %2")
                                       .arg(static_cast<qulonglong>(location.entryIndex))
                                       .arg(archiveError()));
        }
        if (stat.m_is_directory != 0) {
            return std::unexpected(
                QStringLiteral("ZIP entry %1 is a directory").arg(static_cast<qulonglong>(location.entryIndex)));
        }
        if (stat.m_uncomp_size > static_cast<mz_uint64>(std::numeric_limits<qsizetype>::max())) {
            return std::unexpected(
                QStringLiteral("ZIP entry %1 is too large").arg(static_cast<qulonglong>(location.entryIndex)));
        }

        QByteArray data(static_cast<qsizetype>(stat.m_uncomp_size), Qt::Uninitialized);
        if (data.isEmpty()) {
            return data;
        }
        if (mz_zip_reader_extract_to_mem(&archive, location.entryIndex, data.data(), static_cast<size_t>(data.size()),
                                         0) == 0) {
            return std::unexpected(QStringLiteral("Failed to extract ZIP entry %1: %2")
                                       .arg(static_cast<qulonglong>(location.entryIndex))
                                       .arg(archiveError()));
        }
        return data;
    }

    // Streaming read through miniz's extract iterator: the entry is
    // decompressed in chunkSize pieces and never held whole in memory.
    // Reaching EOF validates size+CRC (mz_zip_reader_extract_iter_free
    // reports it); a range read that stops early skips CRC validation, as
    // the unread tail was never touched.
    std::expected<void, QString> readChunked(const EntryLocation& location, std::uint64_t offset,
                                             std::int64_t length, std::size_t chunkSize, const ChunkSink& sink,
                                             const CancelToken& cancel) const override
    {
        const std::lock_guard lock(m_mutex);
        if (!m_open) {
            return std::unexpected(QStringLiteral("Cannot open archive file: %1").arg(m_archivePath));
        }
        if (!sink) {
            return std::unexpected(QStringLiteral("Chunk sink is required"));
        }
        mz_zip_archive& archive = m_archive;
        mz_zip_archive_file_stat stat{};
        if (mz_zip_reader_file_stat(&archive, location.entryIndex, &stat) == 0) {
            return std::unexpected(QStringLiteral("ZIP entry %1 is unreadable: %2")
                                       .arg(static_cast<qulonglong>(location.entryIndex))
                                       .arg(archiveError()));
        }
        if (stat.m_is_directory != 0) {
            return std::unexpected(
                QStringLiteral("ZIP entry %1 is a directory").arg(static_cast<qulonglong>(location.entryIndex)));
        }
        if ((stat.m_bit_flag & 1U) != 0) {
            return std::unexpected(QStringLiteral("ZIP entry %1 is encrypted").arg(entryLabel(location)));
        }
        mz_zip_reader_extract_iter_state* state =
            mz_zip_reader_extract_iter_new(&archive, location.entryIndex, 0);
        if (state == nullptr) {
            return std::unexpected(QStringLiteral("Failed to extract ZIP entry %1: %2")
                                       .arg(entryLabel(location))
                                       .arg(archiveError()));
        }

        ChunkRangeFilter filter;
        filter.offset = offset;
        filter.length = length;
        QByteArray buffer(static_cast<qsizetype>(sanitizeChunkSize(chunkSize)), Qt::Uninitialized);
        bool reachedEof = false;
        std::expected<void, QString> sinkResult;
        while (!filter.satisfied()) {
            if (cancel.isCancelled()) {
                mz_zip_reader_extract_iter_free(state);
                return std::unexpected(QStringLiteral("Reading cancelled"));
            }
            const std::size_t produced =
                mz_zip_reader_extract_iter_read(state, buffer.data(), static_cast<std::size_t>(buffer.size()));
            if (produced == 0) {
                reachedEof = true;
                break;
            }
            sinkResult = filter.push(QByteArray(buffer.constData(), static_cast<qsizetype>(produced)), sink, cancel);
            if (!sinkResult) {
                mz_zip_reader_extract_iter_free(state);
                return sinkResult;
            }
        }
        if (reachedEof) {
            if (mz_zip_reader_extract_iter_free(state) == 0) {
                return std::unexpected(QStringLiteral("Failed to extract ZIP entry %1: %2")
                                           .arg(entryLabel(location))
                                           .arg(archiveError()));
            }
        } else {
            mz_zip_reader_extract_iter_free(state); // early stop (range satisfied): CRC not validated
        }
        return {};
    }

private:
    [[nodiscard]] QString lastError() const
    {
        return QString::fromUtf8(mz_zip_get_error_string(mz_zip_get_last_error(&m_archive)));
    }

    [[nodiscard]] QString archiveError() const
    {
        return QString::fromUtf8(mz_zip_get_error_string(mz_zip_get_last_error(&m_archive)));
    }

    static QString entryLabel(const EntryLocation& location)
    {
        return QString::number(location.entryIndex);
    }

    mutable mz_zip_archive m_archive{};
    mutable std::mutex m_mutex;
    FileHandle m_file;
    bool m_open = false;
    QString m_archivePath;
    QString m_ownedTempPath;
};

}  // namespace

std::vector<QString> resolveZipVolumePaths(const QString& archivePath)
{
    const QFileInfo info(archivePath);
    const QString absolute = QDir::cleanPath(info.absoluteFilePath());
    const QString fileName = info.fileName();
    std::vector<QString> volumes;

    if (matchesPattern(fileName, QStringLiteral(R"(\.zip\.\d{3}$)"))) {
        const QString stem = absolute.left(absolute.size() - 4); // strip ".001"
        for (int number = 1;; ++number) {
            const QString candidate = stem + QStringLiteral(".%1").arg(number, 3, 10, QLatin1Char('0'));
            if (!QFileInfo::exists(candidate)) {
                break;
            }
            volumes.push_back(candidate);
        }
        return volumes;
    }
    if (matchesPattern(fileName, QStringLiteral(R"(\.z\d{2}$)"))) {
        const QString stem = absolute.left(absolute.size() - 4); // strip ".z01"
        for (int number = 1;; ++number) {
            const QString candidate = stem + QStringLiteral(".z%1").arg(number, 2, 10, QLatin1Char('0'));
            if (!QFileInfo::exists(candidate)) {
                break;
            }
            volumes.push_back(candidate);
        }
        const QString last = stem + QStringLiteral(".zip");
        if (!volumes.empty() && QFileInfo::exists(last)) {
            volumes.push_back(last);
        }
        return volumes;
    }
    if (info.suffix().compare(QStringLiteral("zip"), Qt::CaseInsensitive) == 0) {
        const QString stem = absolute.left(absolute.size() - 4); // strip ".zip"
        const QString first = stem + QStringLiteral(".z01");
        if (!QFileInfo::exists(first)) {
            return volumes;
        }
        // A stray ".z01" next to a standalone .zip must not hijack it: only
        // treat the set as multi-volume when the EOCD says so (or cannot be
        // read at all, in which case the concatenated attempt falls back).
        const std::optional<bool> multiDisk = zipLooksMultiDisk(absolute);
        if (multiDisk.has_value() && !*multiDisk) {
            return volumes;
        }
        for (int number = 1;; ++number) {
            const QString candidate = stem + QStringLiteral(".z%1").arg(number, 2, 10, QLatin1Char('0'));
            if (!QFileInfo::exists(candidate)) {
                break;
            }
            volumes.push_back(candidate);
        }
        volumes.push_back(absolute);
        return volumes;
    }
    return volumes;
}

std::expected<OpenedArchive, QString> openZipArchive(const QString& archivePath)
{
    const std::vector<QString> volumes = resolveZipVolumePaths(archivePath);
    const bool looksLikeVolumeSet = !volumes.empty() &&
                                    (matchesPattern(QFileInfo(archivePath).fileName(),
                                                   QStringLiteral(R"(\.zip\.\d{3}$|\.z\d{2}$)")) ||
                                     volumes.size() > 1);
    if (!looksLikeVolumeSet) {
        auto backend = std::make_unique<ZipBackend>();
        OpenedArchive opened;
        const std::expected<void, QString> result = backend->init(archivePath, opened.entries, &opened.warnings);
        if (!result) {
            return std::unexpected(result.error());
        }
        opened.backend = std::move(backend);
        return opened;
    }

    // Multi-volume set: concatenate the volumes (their local-header offsets
    // are cumulative from the first volume) into a temporary file and let
    // the regular ZIP reader work on the joined image. The backend owns
    // (and on destruction removes) the temporary file. Portable layout:
    // the temp file lives under <exe>/temp (Settings::dataDirectory()),
    // never in the system temp; failure to create it is an explicit error.
    const QString tempRoot = QDir(Settings::dataDirectory()).filePath(QStringLiteral("temp"));
    if (!QDir().mkpath(tempRoot)) {
        return std::unexpected(
            QStringLiteral("Cannot create temporary directory under the executable folder: %1").arg(tempRoot));
    }
    const QString tempPath = tempRoot + QStringLiteral("/fc-zipvol-") +
                             QUuid::createUuid().toString(QUuid::WithoutBraces) + QStringLiteral(".zip");
    {
        QFile out(toWin32Path(tempPath));
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return std::unexpected(QStringLiteral("Cannot create temporary file for multi-volume ZIP: %1").arg(tempPath));
        }
        for (const QString& volume : volumes) {
            QFile in(toWin32Path(volume));
            if (!in.open(QIODevice::ReadOnly)) {
                QFile::remove(tempPath);
                return std::unexpected(
                    QStringLiteral("Cannot read multi-volume ZIP volume %1 of %2").arg(volume, archivePath));
            }
            std::array<char, 64 * 1024> buffer{};
            while (!in.atEnd()) {
                const qint64 readBytes = in.read(buffer.data(), static_cast<qint64>(buffer.size()));
                if (readBytes <= 0 || out.write(buffer.data(), readBytes) != readBytes) {
                    QFile::remove(tempPath);
                    return std::unexpected(
                        QStringLiteral("Cannot assemble multi-volume ZIP %1 (volume %2)").arg(archivePath, volume));
                }
            }
        }
    }

    auto backend = std::make_unique<ZipBackend>();
    OpenedArchive opened;
    const std::expected<void, QString> result = backend->init(tempPath, opened.entries, &opened.warnings);
    if (!result) {
        const QString concatError = result.error();
        backend.reset();
        QFile::remove(tempPath);
        // A standalone .zip that merely sits next to a ".z01" file: fall
        // back to opening it directly when that works.
        if (QFileInfo(archivePath).suffix().compare(QStringLiteral("zip"), Qt::CaseInsensitive) == 0 &&
            !matchesPattern(QFileInfo(archivePath).fileName(), QStringLiteral(R"(\.z\d{2}$)"))) {
            auto plain = std::make_unique<ZipBackend>();
            OpenedArchive plainOpened;
            if (plain->init(archivePath, plainOpened.entries, &plainOpened.warnings).has_value()) {
                plainOpened.backend = std::move(plain);
                return plainOpened;
            }
        }
        return std::unexpected(QStringLiteral("Cannot read multi-volume ZIP %1 (%2 volumes): %3")
                                   .arg(archivePath)
                                   .arg(static_cast<qulonglong>(volumes.size()))
                                   .arg(concatError));
    }
    backend->adoptTempFile(tempPath, archivePath);
    opened.warnings.push_back({archivePath,
                               QStringLiteral("Multi-volume ZIP assembled from %1 volumes").arg(volumes.size())});
    opened.backend = std::move(backend);
    return opened;
}

}  // namespace fc::detail
