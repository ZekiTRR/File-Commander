#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fccore/PathUtils.h"

#include "miniz.h"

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

class ZipBackend final : public ArchiveBackend
{
public:
    ZipBackend() = default;
    ~ZipBackend() override
    {
        if (m_open) {
            mz_zip_reader_end(&m_archive);
        }
    }

    std::expected<void, QString> init(const QString& archivePath, std::vector<BackendEntry>& entries)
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
                continue;  // skip unreadable entries instead of failing the whole archive
            }
            const QByteArrayView rawName(stat.m_filename, static_cast<qsizetype>(std::strlen(stat.m_filename)));
            QString name;
            if ((stat.m_bit_flag & 0x0800U) != 0) {
                name = QString::fromUtf8(rawName);  // general purpose bit 11: UTF-8
            } else {
                name = decodeArchiveName(rawName);
            }
            const bool isDirectory = stat.m_is_directory != 0 || name.endsWith(u'/');
            const std::optional<QString> normalized = normalizeArchivePath(name);
            if (!normalized || normalized->isEmpty()) {
                continue;  // empty or unsafe entry
            }
            BackendEntry item;
            item.entry.path = *normalized;
            item.entry.isDirectory = isDirectory;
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

private:
    [[nodiscard]] QString lastError() const
    {
        return QString::fromUtf8(mz_zip_get_error_string(mz_zip_get_last_error(&m_archive)));
    }

    mutable mz_zip_archive m_archive{};
    mutable std::mutex m_mutex;
    FileHandle m_file;
    bool m_open = false;
    QString m_archivePath;
};

}  // namespace

std::expected<OpenedArchive, QString> openZipArchive(const QString& archivePath)
{
    auto backend = std::make_unique<ZipBackend>();
    OpenedArchive opened;
    const std::expected<void, QString> result = backend->init(archivePath, opened.entries);
    if (!result) {
        return std::unexpected(result.error());
    }
    opened.backend = std::move(backend);
    return opened;
}

}  // namespace fc::detail
