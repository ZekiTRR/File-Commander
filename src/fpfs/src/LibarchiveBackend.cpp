#define LIBARCHIVE_STATIC 1

#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fccore/PathUtils.h"

#include <archive.h>
#include <archive_entry.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <windows.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace fc::detail {
namespace {

struct ArchiveDeleter
{
    void operator()(archive* handle) const noexcept
    {
        if (handle != nullptr)
        {
            archive_read_free(handle);
        }
    }
};
using ArchivePtr = std::unique_ptr<archive, ArchiveDeleter>;

struct WriteArchiveDeleter
{
    void operator()(archive* handle) const noexcept
    {
        if (handle != nullptr)
        {
            archive_write_free(handle);
        }
    }
};
using WriteArchivePtr = std::unique_ptr<archive, WriteArchiveDeleter>;

QString archiveError(archive* handle)
{
    const char* message = handle != nullptr ? archive_error_string(handle) : nullptr;
    return message != nullptr ? QString::fromUtf8(message) : QStringLiteral("libarchive error");
}

std::expected<ArchivePtr, QString> openReadArchive(const QString& path, const QString& password)
{
    ArchivePtr archive(archive_read_new());
    if (archive == nullptr)
    {
        return std::unexpected(QStringLiteral("libarchive unavailable"));
    }
    archive_read_support_filter_all(archive.get());
    archive_read_support_format_all(archive.get());
    // format_all does not include the raw format; single-stream xz/bzip2/
    // lzma files need it explicitly.
    archive_read_support_format_raw(archive.get());
    if (!password.isEmpty())
    {
        archive_read_add_passphrase(archive.get(), password.toUtf8().constData());
    }
    const std::wstring widePath = toWin32Path(path).toStdWString();
    const int result = archive_read_open_filename_w(archive.get(), widePath.c_str(), 10240);
    if (result != ARCHIVE_OK)
    {
        return std::unexpected(archiveError(archive.get()));
    }
    return archive;
}

bool isReparsePoint(const QString& path)
{
    const QString win32Path = toWin32Path(path);
    const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(win32Path.utf16()));
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

class LibarchiveBackend final : public ArchiveBackend
{
public:
    LibarchiveBackend(QString archivePath, QString password)
        : m_archivePath(std::move(archivePath))
        , m_password(std::move(password))
    {
    }

    std::expected<QByteArray, QString> read(const EntryLocation& location) const override
    {
        auto openedArchive = openReadArchive(m_archivePath, m_password);
        if (!openedArchive)
        {
            return std::unexpected(openedArchive.error());
        }
        ArchivePtr archive = std::move(*openedArchive);
        archive_entry* entry = nullptr;
        std::uint32_t index = 0;
        while (true)
        {
            const int result = archive_read_next_header(archive.get(), &entry);
            if (result == ARCHIVE_EOF)
            {
                return std::unexpected(QStringLiteral("Entry %1 not found").arg(location.entryIndex));
            }
            if (result < ARCHIVE_OK)
            {
                return std::unexpected(archiveError(archive.get()));
            }
            if (index == location.entryIndex)
            {
                break;
            }
            ++index;
        }

        QByteArray data;
        const qint64 entrySize = archive_entry_size(entry);
        if (entrySize > 0 && entrySize <= 512LL * 1024 * 1024)
        {
            data.reserve(static_cast<qsizetype>(entrySize));
        }
        std::array<char, 65536> buffer{};
        while (true)
        {
            const auto readBytes = archive_read_data(archive.get(), buffer.data(), buffer.size());
            if (readBytes == 0)
            {
                break;
            }
            if (readBytes < 0)
            {
                return std::unexpected(archiveError(archive.get()));
            }
            data.append(buffer.data(), static_cast<qsizetype>(readBytes));
            if (data.size() > 512LL * 1024 * 1024)
            {
                return std::unexpected(QStringLiteral("Archive entry is too large"));
            }
        }
        return data;
    }

private:
    QString m_archivePath;
    QString m_password;
};

struct SourceFile
{
    QString diskPath;
    QString archiveName; // '/' separated, directories end with '/'
    bool isDirectory = false;
};

std::expected<void, QString> collectSources(const QString& sourcePath, const QString& archiveName,
                                            const QString& archivePath, bool recursive,
                                            std::vector<SourceFile>& files)
{
    if (isReparsePoint(sourcePath))
    {
        return {};
    }
    const QFileInfo info(sourcePath);
    if (info.isDir())
    {
        const QString dirName = archiveName.endsWith(u'/') ? archiveName : archiveName + u'/';
        files.push_back({sourcePath, dirName, true});
        if (!recursive)
        {
            return {};
        }
        const QFileInfoList children =
            QDir(sourcePath).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                                           QDir::Name);
        const QString cleanArchivePath = QDir::cleanPath(QFileInfo(archivePath).absoluteFilePath());
        for (const QFileInfo& child : children)
        {
            if (QDir::cleanPath(child.absoluteFilePath()).compare(cleanArchivePath, Qt::CaseInsensitive) == 0)
            {
                continue; // never add the archive being written to itself
            }
            if (auto result = collectSources(child.absoluteFilePath(), dirName + child.fileName(), archivePath,
                                             true, files);
                !result)
            {
                return result;
            }
        }
        return {};
    }
    if (info.isFile())
    {
        files.push_back({sourcePath, archiveName, false});
    }
    return {};
}

} // namespace

std::expected<OpenedArchive, QString> openLibarchiveArchive(const QString& archivePath, const QString& password)
{
    auto openedArchive = openReadArchive(archivePath, password);
    if (!openedArchive)
    {
        return std::unexpected(openedArchive.error());
    }
    ArchivePtr archive = std::move(*openedArchive);

    OpenedArchive opened;
    archive_entry* entry = nullptr;
    std::uint32_t index = 0;
    while (true)
    {
        const int result = archive_read_next_header(archive.get(), &entry);
        if (result == ARCHIVE_EOF)
        {
            break;
        }
        if (result < ARCHIVE_OK)
        {
            return std::unexpected(archiveError(archive.get()));
        }

        QString name = QString::fromWCharArray(archive_entry_pathname_w(entry));
        if (name.isEmpty())
        {
            name = QString::fromUtf8(archive_entry_pathname(entry));
        }
        const std::optional<QString> normalized = normalizeArchivePath(name);
        const std::uint32_t currentIndex = index++;
        if (!normalized || normalized->isEmpty())
        {
            continue;
        }

        BackendEntry item;
        item.entry.path = *normalized;
        item.entry.isDirectory = archive_entry_filetype(entry) == AE_IFDIR;
        item.entry.size =
            item.entry.isDirectory ? 0 : static_cast<std::uint64_t>(std::max<qint64>(archive_entry_size(entry), 0));
        const time_t mtime = archive_entry_mtime(entry);
        item.entry.modifiedTicks =
            mtime > 0 ? filetimeTicksFromUnixSeconds(static_cast<std::int64_t>(mtime)) : 0;
        item.entry.isEncrypted = archive_entry_is_encrypted(entry) != 0;
        item.location.entryIndex = currentIndex;
        opened.entries.push_back(std::move(item));
    }

    // Single-stream formats (raw xz/bzip2/lzma) report the archive file name
    // as the entry name; present it stripped of the compression suffix.
    const QString sourceSuffix = QFileInfo(archivePath).suffix().toLower();
    if (opened.entries.size() == 1
        && (sourceSuffix == QStringLiteral("xz") || sourceSuffix == QStringLiteral("bz2")
            || sourceSuffix == QStringLiteral("lzma")))
    {
        QString single = QFileInfo(archivePath).fileName();
        const qsizetype dot = single.lastIndexOf(u'.');
        if (dot > 0)
        {
            single = single.left(dot);
        }
        opened.entries.front().entry.path = single;
    }

    opened.backend = std::make_unique<LibarchiveBackend>(archivePath, password);
    return opened;
}

std::expected<void, QString> createLibarchiveArchive(const QString& archivePath, const QStringList& sourcePaths,
                                                     const CreateArchiveOptions& options)
{
    // libarchive's 7zip writer silently ignores passphrases; refuse instead
    // of producing an unencrypted archive the user believes is protected.
    // (Its 7zip reader likewise cannot decrypt: "currently not supported".)
    if (options.format == CreateArchiveOptions::Format::SevenZip && !options.password.isEmpty())
    {
        return std::unexpected(
            QStringLiteral("Password protection is not available for 7z archives; use ZIP instead"));
    }
    std::vector<SourceFile> files;
    for (const QString& source : sourcePaths)
    {
        const QFileInfo info(source);
        if (!info.exists())
        {
            return std::unexpected(QStringLiteral("Source does not exist: %1").arg(source));
        }
        if (info.fileName().isEmpty())
        {
            return std::unexpected(QStringLiteral("Cannot archive a drive or share root: %1").arg(source));
        }
        if (auto result = collectSources(info.absoluteFilePath(), info.fileName(), archivePath, options.recursive,
                                         files);
            !result)
        {
            return result;
        }
    }

    WriteArchivePtr archive(archive_write_new());
    if (archive == nullptr)
    {
        return std::unexpected(QStringLiteral("Cannot create archive writer"));
    }
    const bool sevenZip = options.format == CreateArchiveOptions::Format::SevenZip;
    if (sevenZip ? archive_write_set_format_7zip(archive.get()) != ARCHIVE_OK
                 : archive_write_set_format_zip(archive.get()) != ARCHIVE_OK)
    {
        return std::unexpected(archiveError(archive.get()));
    }
    if (!options.password.isEmpty())
    {
        archive_write_set_passphrase(archive.get(), options.password.toUtf8().constData());
        if (archive_write_set_options(archive.get(), "encryption=aes256") != ARCHIVE_OK)
        {
            return std::unexpected(archiveError(archive.get()));
        }
    }
    if (!sevenZip)
    {
        const char* zipOptions = nullptr;
        if (options.compressionLevel == 0)
        {
            zipOptions = "compression=store";
        }
        else if (options.compressionLevel > 0)
        {
            zipOptions = "compression=deflate";
        }
        if (zipOptions != nullptr && archive_write_set_options(archive.get(), zipOptions) != ARCHIVE_OK)
        {
            return std::unexpected(archiveError(archive.get()));
        }
        if (options.compressionLevel > 0)
        {
            const std::string levelOption =
                "compression-level=" + std::to_string(std::clamp(options.compressionLevel, 1, 9));
            if (archive_write_set_options(archive.get(), levelOption.c_str()) != ARCHIVE_OK)
            {
                return std::unexpected(archiveError(archive.get()));
            }
        }
    }

    const std::wstring widePath = toWin32Path(archivePath).toStdWString();
    if (archive_write_open_filename_w(archive.get(), widePath.c_str()) != ARCHIVE_OK)
    {
        return std::unexpected(archiveError(archive.get()));
    }

    for (const SourceFile& file : files)
    {
        std::unique_ptr<archive_entry, decltype(&archive_entry_free)> entry(archive_entry_new(), &archive_entry_free);
        archive_entry_set_pathname(entry.get(), file.archiveName.toUtf8().constData());
        const QFileInfo info(file.diskPath);
        archive_entry_set_mtime(entry.get(), info.lastModified().toSecsSinceEpoch(), 0);
        archive_entry_set_perm(entry.get(), file.isDirectory ? 0755 : 0644);
        if (file.isDirectory)
        {
            archive_entry_set_filetype(entry.get(), AE_IFDIR);
            archive_entry_set_size(entry.get(), 0);
        }
        else
        {
            archive_entry_set_filetype(entry.get(), AE_IFREG);
            archive_entry_set_size(entry.get(), info.size());
        }
        if (archive_write_header(archive.get(), entry.get()) != ARCHIVE_OK)
        {
            return std::unexpected(archiveError(archive.get()));
        }
        if (file.isDirectory)
        {
            continue;
        }
        QFile source(toWin32Path(file.diskPath));
        if (!source.open(QIODevice::ReadOnly))
        {
            return std::unexpected(QStringLiteral("Cannot open %1: %2").arg(file.diskPath, source.errorString()));
        }
        std::array<char, 65536> buffer{};
        while (!source.atEnd())
        {
            const qint64 readBytes = source.read(buffer.data(), static_cast<qint64>(buffer.size()));
            if (readBytes <= 0)
            {
                break;
            }
            if (archive_write_data(archive.get(), buffer.data(), static_cast<size_t>(readBytes))
                != readBytes)
            {
                return std::unexpected(archiveError(archive.get()));
            }
        }
    }

    if (archive_write_close(archive.get()) != ARCHIVE_OK)
    {
        return std::unexpected(archiveError(archive.get()));
    }
    return {};
}

} // namespace fc::detail
