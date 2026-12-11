#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fccore/PathUtils.h"

#include "miniz.h"

#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>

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
        const std::wstring widePath = toWin32Path(archivePath).toStdWString();
        std::FILE* file = nullptr;
        if (_wfopen_s(&file, widePath.c_str(), L"rb") != 0 || file == nullptr) {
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
        return {};
    }

    std::expected<QByteArray, QString> read(const EntryLocation& location) const override
    {
        mz_zip_archive_file_stat stat{};
        if (mz_zip_reader_file_stat(&m_archive, location.entryIndex, &stat) == 0) {
            return std::unexpected(QStringLiteral("ZIP entry %1 is unreadable: %2")
                                       .arg(static_cast<qulonglong>(location.entryIndex))
                                       .arg(lastError()));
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
        if (mz_zip_reader_extract_to_mem(&m_archive, location.entryIndex, data.data(), static_cast<size_t>(data.size()),
                                         0) == 0) {
            return std::unexpected(QStringLiteral("Failed to extract ZIP entry %1: %2")
                                       .arg(static_cast<qulonglong>(location.entryIndex))
                                       .arg(lastError()));
        }
        return data;
    }

private:
    [[nodiscard]] QString lastError() const
    {
        return QString::fromUtf8(mz_zip_get_error_string(mz_zip_get_last_error(&m_archive)));
    }

    mutable mz_zip_archive m_archive{};
    FileHandle m_file;
    bool m_open = false;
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
