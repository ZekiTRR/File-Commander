#include "ArchiveBackend.h"

#include "fpfs/ArchiveProvider.h"

#include "fccore/PathUtils.h"

#include "miniz.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>

#include <windows.h>

#include <cstdio>
#include <cwchar>
#include <string>
#include <utility>
#include <vector>

namespace fc {
namespace {

struct SourceEntry
{
    QString diskPath;
    QString archiveName;  // '/' separated, directories end with '/'
    bool isDirectory = false;
};

class StdioFile
{
public:
    StdioFile() = default;
    ~StdioFile() { close(); }
    StdioFile(const StdioFile&) = delete;
    StdioFile& operator=(const StdioFile&) = delete;

    std::expected<void, QString> open(const QString& path, const wchar_t* mode)
    {
        close();
        const std::wstring widePath = toWin32Path(path).toStdWString();
        std::FILE* file = nullptr;
        if (_wfopen_s(&file, widePath.c_str(), mode) != 0 || file == nullptr) {
            return std::unexpected(QStringLiteral("Cannot open file %1").arg(path));
        }
        m_file = file;
        return {};
    }

    [[nodiscard]] std::FILE* get() const noexcept { return m_file; }

    void close() noexcept
    {
        if (m_file != nullptr) {
            std::fclose(m_file);
            m_file = nullptr;
        }
    }

private:
    std::FILE* m_file = nullptr;
};

// Owns the miniz archive state for one write operation. The FILE* stays owned
// by the caller: miniz only closes it for MZ_ZIP_TYPE_FILE, never for CFILE.
class ZipWriter
{
public:
    ZipWriter() = default;
    ~ZipWriter()
    {
        if (m_mode == Mode::Writer) {
            mz_zip_writer_end(&m_archive);
        } else if (m_mode == Mode::Reader) {
            mz_zip_reader_end(&m_archive);
        }
    }
    ZipWriter(const ZipWriter&) = delete;
    ZipWriter& operator=(const ZipWriter&) = delete;

    std::expected<void, QString> beginNew(std::FILE* file)
    {
        if (mz_zip_writer_init_cfile(&m_archive, file, 0) == 0) {
            return std::unexpected(QStringLiteral("Cannot create ZIP archive: %1").arg(lastError()));
        }
        m_mode = Mode::Writer;
        return {};
    }

    void setCompressionLevel(int level)
    {
        m_level = level;
    }

    std::expected<void, QString> beginAppend(std::FILE* file, mz_uint64 existingSize)
    {
        if (mz_zip_reader_init_cfile(&m_archive, file, existingSize, 0) == 0) {
            return std::unexpected(QStringLiteral("Cannot read existing ZIP archive: %1").arg(lastError()));
        }
        m_mode = Mode::Reader;
        if (mz_zip_writer_init_from_reader_v2(&m_archive, nullptr, 0) == 0) {
            return std::unexpected(QStringLiteral("Cannot append to ZIP archive: %1").arg(lastError()));
        }
        m_mode = Mode::Writer;
        return {};
    }

    std::expected<void, QString> addEntry(const SourceEntry& entry)
    {
        const QByteArray name = entry.archiveName.toUtf8();
        MZ_TIME_T modified = 0;
        const QDateTime lastModified = QFileInfo(entry.diskPath).lastModified();
        if (lastModified.isValid()) {
            modified = static_cast<MZ_TIME_T>(lastModified.toSecsSinceEpoch());
        }

        if (entry.isDirectory) {
            if (mz_zip_writer_add_mem_ex_v2(&m_archive, name.constData(), nullptr, 0, nullptr, 0,
                                           static_cast<mz_uint>(MZ_NO_COMPRESSION), 0, 0, &modified, nullptr, 0,
                                           nullptr, 0) == 0) {
                return std::unexpected(QStringLiteral("Cannot add directory %1: %2").arg(entry.archiveName, lastError()));
            }
            return {};
        }

        StdioFile file;
        const std::expected<void, QString> opened = file.open(entry.diskPath, L"rb");
        if (!opened) {
            return opened;
        }
        if (_fseeki64(file.get(), 0, SEEK_END) != 0) {
            return std::unexpected(QStringLiteral("Cannot determine size of %1").arg(entry.diskPath));
        }
        const long long size = _ftelli64(file.get());
        if (size < 0 || _fseeki64(file.get(), 0, SEEK_SET) != 0) {
            return std::unexpected(QStringLiteral("Cannot determine size of %1").arg(entry.diskPath));
        }
        const mz_uint levelAndFlags =
            m_level < 0 ? static_cast<mz_uint>(MZ_DEFAULT_COMPRESSION) : static_cast<mz_uint>(m_level);
        if (mz_zip_writer_add_cfile(&m_archive, name.constData(), file.get(), static_cast<mz_uint64>(size), &modified,
                                   nullptr, 0, levelAndFlags, nullptr, 0, nullptr,
                                   0) == 0) {
            return std::unexpected(QStringLiteral("Cannot add file %1: %2").arg(entry.archiveName, lastError()));
        }
        return {};
    }

    std::expected<void, QString> finish()
    {
        if (mz_zip_writer_finalize_archive(&m_archive) == 0) {
            return std::unexpected(QStringLiteral("Cannot finalize ZIP archive: %1").arg(lastError()));
        }
        return {};
    }

private:
    enum class Mode
    {
        None,
        Reader,
        Writer
    };

    [[nodiscard]] QString lastError()
    {
        return QString::fromUtf8(mz_zip_get_error_string(mz_zip_get_last_error(&m_archive)));
    }

    mz_zip_archive m_archive{};
    Mode m_mode = Mode::None;
    int m_level = -1;
};

bool isReparsePoint(const QString& path)
{
    const QString win32Path = toWin32Path(path);
    const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(win32Path.utf16()));
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

std::expected<void, QString> collectSourceEntries(const QString& sourcePath, const QString& archiveName,
                                                  const QString& archivePath, bool recursive,
                                                  std::vector<SourceEntry>& entries)
{
    if (isReparsePoint(sourcePath)) {
        return {};  // never follow reparse points while recursing
    }
    const QFileInfo info(sourcePath);
    const QString name = archiveName.endsWith(u'/') ? archiveName : archiveName + u'/';
    if (info.isDir()) {
        entries.push_back(SourceEntry{sourcePath, name, true});
        if (!recursive) {
            return {};
        }
        const QFileInfoList children =
            QDir(sourcePath).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                                          QDir::Name);
        const QString cleanArchivePath = QDir::cleanPath(QFileInfo(archivePath).absoluteFilePath());
        for (const QFileInfo& child : children) {
            if (QDir::cleanPath(child.absoluteFilePath()).compare(cleanArchivePath, Qt::CaseInsensitive) == 0) {
                continue;  // never add the archive being written to itself
            }
            const std::expected<void, QString> result =
                collectSourceEntries(child.absoluteFilePath(), name + child.fileName(), archivePath, true, entries);
            if (!result) {
                return result;
            }
        }
        return {};
    }
    if (info.isFile()) {
        entries.push_back(SourceEntry{sourcePath, archiveName, false});
    }
    return {};
}

std::expected<std::vector<SourceEntry>, QString> collectAll(const QString& archivePath, const QStringList& sourcePaths,
                                                            bool recursive)
{
    std::vector<SourceEntry> entries;
    for (const QString& source : sourcePaths) {
        const QFileInfo info(source);
        if (!info.exists()) {
            return std::unexpected(QStringLiteral("Source does not exist: %1").arg(source));
        }
        if (info.fileName().isEmpty()) {
            return std::unexpected(QStringLiteral("Cannot archive a drive or share root: %1").arg(source));
        }
        const std::expected<void, QString> result =
            collectSourceEntries(info.absoluteFilePath(), info.fileName(), archivePath, recursive, entries);
        if (!result) {
            return std::unexpected(result.error());
        }
    }
    return entries;
}

std::expected<void, QString> addEntries(ZipWriter& writer, const std::vector<SourceEntry>& entries)
{
    for (const SourceEntry& entry : entries) {
        const std::expected<void, QString> result = writer.addEntry(entry);
        if (!result) {
            return result;
        }
    }
    return {};
}

}  // namespace

std::expected<void, QString> ArchiveProvider::createZip(const QString& archivePath, const QStringList& sourcePaths,
                                                       bool recursive)
{
    if (archivePath.trimmed().isEmpty()) {
        return std::unexpected(QStringLiteral("Archive path is empty"));
    }
    std::expected<std::vector<SourceEntry>, QString> entries = collectAll(archivePath, sourcePaths, recursive);
    if (!entries) {
        return std::unexpected(entries.error());
    }

    StdioFile file;
    const std::expected<void, QString> opened = file.open(archivePath, L"wb");
    if (!opened) {
        return opened;
    }
    ZipWriter writer;
    const std::expected<void, QString> begun = writer.beginNew(file.get());
    if (!begun) {
        return begun;
    }
    const std::expected<void, QString> added = addEntries(writer, *entries);
    if (!added) {
        return added;
    }
    return writer.finish();
}

std::expected<void, QString> ArchiveProvider::addToZip(const QString& archivePath, const QStringList& sourcePaths,
                                                      bool recursive)
{
    if (archivePath.trimmed().isEmpty()) {
        return std::unexpected(QStringLiteral("Archive path is empty"));
    }
    if (!QFileInfo::exists(archivePath)) {
        return createZip(archivePath, sourcePaths, recursive);
    }
    std::expected<std::vector<SourceEntry>, QString> entries = collectAll(archivePath, sourcePaths, recursive);
    if (!entries) {
        return std::unexpected(entries.error());
    }

    StdioFile file;
    const std::expected<void, QString> opened = file.open(archivePath, L"r+b");
    if (!opened) {
        return opened;
    }
    if (_fseeki64(file.get(), 0, SEEK_END) != 0) {
        return std::unexpected(QStringLiteral("Cannot determine size of %1").arg(archivePath));
    }
    const long long size = _ftelli64(file.get());
    if (size < 0 || _fseeki64(file.get(), 0, SEEK_SET) != 0) {
        return std::unexpected(QStringLiteral("Cannot determine size of %1").arg(archivePath));
    }
    file.close();
    if (size == 0) {
        return createZip(archivePath, sourcePaths, recursive);
    }

    const std::expected<void, QString> reopened = file.open(archivePath, L"r+b");
    if (!reopened) {
        return reopened;
    }
    ZipWriter writer;
    const std::expected<void, QString> begun = writer.beginAppend(file.get(), static_cast<mz_uint64>(size));
    if (!begun) {
        return begun;
    }
    const std::expected<void, QString> added = addEntries(writer, *entries);
    if (!added) {
        return added;
    }
    return writer.finish();
}

std::expected<void, QString> detail::createZipArchive(const QString& archivePath, const QStringList& sourcePaths,
                                                      int compressionLevel, bool recursive)
{
    if (archivePath.trimmed().isEmpty()) {
        return std::unexpected(QStringLiteral("Archive path is empty"));
    }
    if (QFileInfo::exists(archivePath)) {
        return std::unexpected(QStringLiteral("Archive already exists: %1").arg(archivePath));
    }
    std::expected<std::vector<SourceEntry>, QString> entries = collectAll(archivePath, sourcePaths, recursive);
    if (!entries) {
        return std::unexpected(entries.error());
    }

    StdioFile file;
    const std::expected<void, QString> opened = file.open(archivePath, L"wb");
    if (!opened) {
        return opened;
    }
    ZipWriter writer;
    const std::expected<void, QString> begun = writer.beginNew(file.get());
    if (!begun) {
        return begun;
    }
    writer.setCompressionLevel(compressionLevel);
    const std::expected<void, QString> added = addEntries(writer, *entries);
    if (!added) {
        return added;
    }
    return writer.finish();
}

}  // namespace fc
