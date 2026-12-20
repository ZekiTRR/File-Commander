#define LIBARCHIVE_STATIC 1

#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"

#include <archive.h>
#include <archive_entry.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <windows.h>

#include <algorithm>
#include <memory>
#include <mutex>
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

// "archives/sevenZipThreads" (TC [Packer] 7zThreads): 0 = writer default,
// clamped to 0..64. Read on every call so a changed setting applies without a
// restart.
int sevenZipThreadCount()
{
    bool ok = false;
    const int configured = Settings::instance()
                               .value(QStringLiteral("archives/sevenZipThreads"), 0)
                               .toInt(&ok);
    return std::clamp(ok ? configured : 0, 0, 64);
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

    // Whole-entry read on top of the chunked reader. The previous hard
    // 512 MiB cap is gone: ArchiveProvider::readFile enforces its own
    // maxBytes limit before calling, and readChunked() streams to disk
    // without any cap. (Callers of this raw backend API get what they ask
    // for; the provider is the guard.)
    std::expected<QByteArray, QString> read(const EntryLocation& location) const override
    {
        QByteArray data;
        const auto streamed = readChunked(location, 0, -1, 64 * 1024,
                                          [&data](const QByteArray& chunk) {
                                              data.append(chunk);
                                              return std::expected<void, QString>{};
                                          },
                                          {});
        if (!streamed) {
            return std::unexpected(streamed.error());
        }
        return data;
    }

    // Streaming read over a sequential cache of the open libarchive handle:
    // libarchive is a forward-only reader, so when entries are requested in
    // archive order (the common batch-extraction case) the cached handle is
    // simply advanced with archive_read_next_header() instead of reopening
    // and rescanning the archive per entry. A request for an earlier index
    // reopens (and repositions) — correctness over speed, never a wrong
    // entry. Range reads discard the prefix through the same filter.
    std::expected<void, QString> readChunked(const EntryLocation& location, std::uint64_t offset,
                                             std::int64_t length, std::size_t chunkSize, const ChunkSink& sink,
                                             const CancelToken& cancel) const override
    {
        const std::lock_guard lock(m_mutex);
        if (!sink) {
            return std::unexpected(QStringLiteral("Chunk sink is required"));
        }
        if (location.isSymlink) {
            ChunkRangeFilter filter;
            filter.offset = offset;
            filter.length = length;
            const std::size_t step = sanitizeChunkSize(chunkSize);
            for (std::size_t pos = 0; pos < static_cast<std::size_t>(location.symlinkTarget.size()); pos += step) {
                if (filter.satisfied()) {
                    break;
                }
                const std::size_t end =
                    std::min<std::size_t>(static_cast<std::size_t>(location.symlinkTarget.size()), pos + step);
                if (auto result = filter.push(location.symlinkTarget.mid(static_cast<qsizetype>(pos),
                                                                         static_cast<qsizetype>(end - pos)),
                                              sink, cancel);
                    !result) {
                    return result;
                }
            }
            return {};
        }

        archive_entry* entry = nullptr;
        if (auto positioned = positionAt(location.entryIndex, &entry); !positioned) {
            return std::unexpected(positioned.error());
        }
        archive* archive = m_cachedArchive.get();
        ChunkRangeFilter filter;
        filter.offset = offset;
        filter.length = length;
        std::vector<char> buffer(sanitizeChunkSize(chunkSize));
        while (!filter.satisfied()) {
            if (cancel.isCancelled()) {
                return std::unexpected(QStringLiteral("Reading cancelled"));
            }
            const la_ssize_t readBytes = archive_read_data(archive, buffer.data(), buffer.size());
            if (readBytes == 0) {
                break;
            }
            if (readBytes < 0) {
                const QString message = archiveError(archive);
                m_cacheValid = false;
                m_cachedArchive.reset();
                return std::unexpected(message);
            }
            if (auto result = filter.push(QByteArray(buffer.data(), static_cast<qsizetype>(readBytes)), sink, cancel);
                !result) {
                return result;
            }
        }
        return {};
    }

private:
    // Advances the cached handle so its next header is entry `index`.
    std::expected<void, QString> positionAt(std::uint32_t index, archive_entry** entryOut) const
    {
        *entryOut = nullptr;
        if (!m_cacheValid || m_nextIndex > index) {
            auto openedArchive = openReadArchive(m_archivePath, m_password);
            if (!openedArchive) {
                return std::unexpected(openedArchive.error());
            }
            m_cachedArchive = std::move(*openedArchive);
            m_nextIndex = 0;
            m_cacheValid = true;
        }
        archive* archive = m_cachedArchive.get();
        while (m_nextIndex < index) {
            archive_entry* skipped = nullptr;
            const int result = archive_read_next_header(archive, &skipped);
            if (result == ARCHIVE_EOF) {
                m_cacheValid = false;
                m_cachedArchive.reset();
                return std::unexpected(QStringLiteral("Entry %1 not found").arg(index));
            }
            if (result < ARCHIVE_OK) {
                const QString message = archiveError(archive);
                m_cacheValid = false;
                m_cachedArchive.reset();
                return std::unexpected(message);
            }
            ++m_nextIndex;
        }
        archive_entry* entry = nullptr;
        const int result = archive_read_next_header(archive, &entry);
        if (result == ARCHIVE_EOF) {
            m_cacheValid = false;
            m_cachedArchive.reset();
            return std::unexpected(QStringLiteral("Entry %1 not found").arg(index));
        }
        if (result < ARCHIVE_OK) {
            const QString message = archiveError(archive);
            m_cacheValid = false;
            m_cachedArchive.reset();
            return std::unexpected(message);
        }
        m_nextIndex = index + 1;
        *entryOut = entry;
        return {};
    }

    QString m_archivePath;
    QString m_password;
    mutable ArchivePtr m_cachedArchive;
    mutable std::uint32_t m_nextIndex = 0;
    mutable bool m_cacheValid = false;
    mutable std::mutex m_mutex;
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

        QString name;
        if (const wchar_t* wideName = archive_entry_pathname_w(entry); wideName != nullptr)
        {
            name = QString::fromWCharArray(wideName);
        }
        if (name.isEmpty())
        {
            if (const char* narrowName = archive_entry_pathname(entry); narrowName != nullptr)
            {
                name = QString::fromUtf8(narrowName);
            }
        }
        const std::optional<QString> normalized = normalizeArchivePath(name);
        const std::uint32_t currentIndex = index++;
        if (!normalized || normalized->isEmpty())
        {
            opened.warnings.push_back({name, QStringLiteral("Unsafe or empty entry name skipped")});
            continue;
        }

        BackendEntry item;
        item.entry.path = *normalized;
        item.entry.isDirectory = archive_entry_filetype(entry) == AE_IFDIR;
        item.entry.isSymlink = archive_entry_filetype(entry) == AE_IFLNK;
        // libarchive reports the symlink target directly (for ZIP symlink
        // entries it synthesizes it from the payload).
        QString symlinkTarget;
        if (item.entry.isSymlink) {
            if (const wchar_t* wide = archive_entry_symlink_w(entry); wide != nullptr && wide[0] != L'\0') {
                symlinkTarget = QString::fromWCharArray(wide);
            } else if (const char* narrow = archive_entry_symlink(entry); narrow != nullptr) {
                symlinkTarget = QString::fromUtf8(narrow);
            }
        }
        item.entry.symlinkTarget = symlinkTarget;
        item.entry.unixMode = static_cast<std::uint32_t>(archive_entry_mode(entry));
        if (item.entry.isDirectory) {
            item.entry.size = 0;
        } else if (item.entry.isSymlink) {
            item.entry.size = static_cast<std::uint64_t>(symlinkTarget.toUtf8().size());
        } else {
            item.entry.size =
                static_cast<std::uint64_t>(std::max<qint64>(archive_entry_size(entry), 0));
        }
        const time_t mtime = archive_entry_mtime(entry);
        item.entry.modifiedTicks =
            mtime > 0 ? filetimeTicksFromUnixSeconds(static_cast<std::int64_t>(mtime)) : 0;
        item.entry.isEncrypted = archive_entry_is_encrypted(entry) != 0;
        item.location.entryIndex = currentIndex;
        item.location.isSymlink = item.entry.isSymlink;
        item.location.symlinkTarget = symlinkTarget.toUtf8();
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
    if (sevenZip)
    {
        // The vendored 7z writer accepts "threads=N" (see the option parser in
        // archive_write_set_format_7zip.c); it currently feeds the threaded
        // zstd encoder only. 0 keeps the writer default.
        const int threads = sevenZipThreadCount();
        if (threads > 0)
        {
            const std::string threadsOption = "threads=" + std::to_string(threads);
            if (archive_write_set_options(archive.get(), threadsOption.c_str()) != ARCHIVE_OK)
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
        const qint64 expectedSize = info.size();
        if (!source.open(QIODevice::ReadOnly))
        {
            return std::unexpected(QStringLiteral("Cannot open %1: %2").arg(file.diskPath, source.errorString()));
        }
        std::array<char, 65536> buffer{};
        qint64 remaining = expectedSize;
        while (remaining > 0)
        {
            const qint64 chunk = std::min<qint64>(static_cast<qint64>(buffer.size()), remaining);
            const qint64 readBytes = source.read(buffer.data(), chunk);
            if (readBytes <= 0)
            {
                // Distinguish a real read error from EOF: a short source must
                // fail instead of producing an archive with a truncated entry.
                if (source.error() != QFileDevice::NoError)
                {
                    return std::unexpected(
                        QStringLiteral("Cannot read %1: %2").arg(file.diskPath, source.errorString()));
                }
                break;
            }
            if (archive_write_data(archive.get(), buffer.data(), static_cast<size_t>(readBytes))
                != readBytes)
            {
                return std::unexpected(archiveError(archive.get()));
            }
            remaining -= readBytes;
        }
        if (source.error() != QFileDevice::NoError)
        {
            return std::unexpected(
                QStringLiteral("Cannot read %1: %2").arg(file.diskPath, source.errorString()));
        }
        if (remaining > 0)
        {
            return std::unexpected(QStringLiteral("Source changed while archiving %1: %2 bytes are missing")
                                       .arg(file.diskPath)
                                       .arg(remaining));
        }
    }

    if (archive_write_close(archive.get()) != ARCHIVE_OK)
    {
        return std::unexpected(archiveError(archive.get()));
    }
    return {};
}

} // namespace fc::detail
