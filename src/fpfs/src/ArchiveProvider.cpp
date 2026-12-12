#include "fpfs/ArchiveProvider.h"

#include "ArchiveBackend.h"
#include "ArchiveUtils.h"
#include "ExternalArchiverBackend.h"

#include "fccore/PathUtils.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QStringView>
#include <QTemporaryDir>

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

namespace fc {

class ArchiveProvider::Impl
{
public:
    QString archivePath;
    std::vector<ArchiveEntry> entries;
    std::vector<detail::EntryLocation> locations;
    QHash<QString, qsizetype> indexByPath;
    std::unique_ptr<detail::ArchiveBackend> backend;
};

namespace {

std::expected<void, QString> writeFileContents(const QString& destination, const QByteArray& data)
{
    QFile file(toWin32Path(destination));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return std::unexpected(QStringLiteral("Cannot create file %1: %2").arg(destination, file.errorString()));
    }
    if (file.write(data) != data.size()) {
        return std::unexpected(QStringLiteral("Failed to write file %1: %2").arg(destination, file.errorString()));
    }
    if (!file.flush()) {
        return std::unexpected(QStringLiteral("Failed to flush file %1: %2").arg(destination, file.errorString()));
    }
    file.close();
    return {};
}

// True for multi-volume 7z file names such as "vol.7z.001" (the regex
// \.7z\.\d{3}$, case-insensitive, applied to the file name only). Only the
// first volume (".001") is a usable entry point; 7z.exe follows the rest.
bool isSevenZipVolumeFileName(const QString& filePath)
{
    static const QRegularExpression sevenZipVolumePattern(QStringLiteral(R"(\.7z\.\d{3}$)"),
                                                          QRegularExpression::CaseInsensitiveOption);
    return sevenZipVolumePattern.match(QFileInfo(filePath).fileName()).hasMatch();
}

// True when a built-in backend claims the file by suffix/name. Built-in
// formats keep precedence over user-defined external archivers.
bool isBuiltInArchive(const QString& filePath)
{
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    return suffix == QStringLiteral("zip") || suffix == QStringLiteral("tar") || suffix == QStringLiteral("gz") ||
           suffix == QStringLiteral("tgz") || suffix == QStringLiteral("xz") || suffix == QStringLiteral("bz2") ||
           suffix == QStringLiteral("lzma") || suffix == QStringLiteral("7z") || suffix == QStringLiteral("iso") ||
           suffix == QStringLiteral("udf") || suffix == QStringLiteral("cab") || suffix == QStringLiteral("rar") ||
           isSevenZipVolumeFileName(filePath);
}

// True when at least one entry lives below `path`, i.e. the path is (at least)
// an implicit directory even without an explicit directory record.
bool hasChildEntries(const std::vector<ArchiveEntry>& entries, const QString& path)
{
    if (path.isEmpty()) {
        return !entries.empty();
    }
    const QString prefix = path + u'/';
    return std::any_of(entries.begin(), entries.end(),
                       [&prefix](const ArchiveEntry& entry) { return entry.path.startsWith(prefix); });
}

}  // namespace

ArchiveProvider::ArchiveProvider(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}

ArchiveProvider::~ArchiveProvider() = default;

bool ArchiveProvider::isSupportedArchive(const QString& filePath)
{
    return isBuiltInArchive(filePath) || detail::findExternalArchiverDefinition(filePath).has_value();
}

std::expected<std::shared_ptr<ArchiveProvider>, QString> ArchiveProvider::open(const QString& archivePath)
{
    return open(archivePath, QString{});
}

std::expected<std::shared_ptr<ArchiveProvider>, QString> ArchiveProvider::open(const QString& archivePath,
                                                                               const QString& password)
{
    if (archivePath.trimmed().isEmpty()) {
        return std::unexpected(QStringLiteral("Archive path is empty"));
    }
    if (!isSupportedArchive(archivePath)) {
        return std::unexpected(QStringLiteral("Unsupported archive format: %1").arg(archivePath));
    }
    const QFileInfo info(archivePath);
    if (!info.exists()) {
        return std::unexpected(QStringLiteral("Archive does not exist: %1").arg(archivePath));
    }
    if (!info.isFile()) {
        return std::unexpected(QStringLiteral("Archive path is not a file: %1").arg(archivePath));
    }

    const QString absolutePath = QDir::cleanPath(info.absoluteFilePath());
    const QString suffix = info.suffix().toLower();

    // Content sniffing for misnamed archives (e.g. a real 7z payload saved
    // under a ".zip" name): magic bytes win over the suffix.
    QString sniffed;
    bool sevenZipMagic = false;
    {
        QFile probe(toWin32Path(absolutePath));
        if (probe.open(QIODevice::ReadOnly)) {
            const QByteArray head = probe.read(8);
            sevenZipMagic = head.startsWith(QByteArray("\x37\x7A\xBC\xAF\x27\x1C", 6));
            if (sevenZipMagic
                || head.startsWith(QByteArray("\xFD" "7zXZ" "\x00", 6))          // xz
                || head.startsWith(QByteArrayLiteral("BZh"))) {                // bzip2
                sniffed = QStringLiteral("libarchive");
            } else if (head.startsWith(QByteArrayLiteral("Rar!"))) {
                sniffed = QStringLiteral("rar");
            }
        }
    }

    // Encrypted 7z content cannot be decrypted by libarchive, and libarchive
    // cannot read multi-volume 7z sets at all; route both through 7z.exe
    // when available. Composite volumes (".7z.001") qualify even without a
    // password (sevenZipMagic alone would otherwise sniff as libarchive).
    const bool preferExternalSevenZip =
        !detail::findSevenZipExecutable().isEmpty()
        && (isSevenZipVolumeFileName(absolutePath)
            || (!password.isEmpty() && (suffix == QStringLiteral("7z") || sevenZipMagic)));

    // User-defined external archivers claim only suffixes no built-in format
    // handles; built-in formats (and the content sniffing above) keep precedence.
    const std::optional<detail::ExternalArchiverDefinition> externalDefinition =
        isBuiltInArchive(absolutePath) ? std::nullopt : detail::findExternalArchiverDefinition(absolutePath);

    std::expected<detail::OpenedArchive, QString> opened;
    if (externalDefinition)
    {
        opened = detail::openExternalArchiverArchive(absolutePath, *externalDefinition);
    }
    else
    {
        opened = preferExternalSevenZip
                     ? detail::openSevenZipArchive(absolutePath, password)
                 : sniffed == QStringLiteral("libarchive")
                     ? detail::openLibarchiveArchive(absolutePath, password)
                 : sniffed == QStringLiteral("rar")
                     ? detail::openRarArchive(absolutePath, password)
                 : suffix == QStringLiteral("zip")
                     ? (password.isEmpty() ? detail::openZipArchive(absolutePath)
                                           : detail::openLibarchiveArchive(absolutePath, password))
                 : suffix == QStringLiteral("tar") ? detail::openTarArchive(absolutePath)
                 : suffix == QStringLiteral("gz") || suffix == QStringLiteral("tgz")
                     ? detail::openGzArchive(absolutePath)
                 : suffix == QStringLiteral("udf") ? detail::openLibarchiveArchive(absolutePath, password)
                 : suffix == QStringLiteral("iso") ? detail::openIsoArchive(absolutePath)
                 : suffix == QStringLiteral("cab") ? detail::openCabArchive(absolutePath)
                 : suffix == QStringLiteral("rar") ? detail::openRarArchive(absolutePath, password)
                                                   : detail::openLibarchiveArchive(absolutePath, password);
    }
    if (!opened && suffix == QStringLiteral("iso")) {
        // UDF-only images carry no ISO9660 tree for the native reader;
        // libarchive probes them (UDF) transparently.
        auto retry = detail::openLibarchiveArchive(absolutePath, password);
        if (retry) {
            opened = std::move(retry);
        }
    }
    if (!opened) {
        return std::unexpected(opened.error());
    }

    auto impl = std::make_unique<Impl>();
    impl->archivePath = absolutePath;
    impl->backend = std::move(opened->backend);

    // Keep one entry per normalized path (the last archive record wins) so the
    // listing has no duplicates.
    std::vector<detail::BackendEntry> unique;
    unique.reserve(opened->entries.size());
    QHash<QString, qsizetype> lastIndex;
    lastIndex.reserve(static_cast<qsizetype>(opened->entries.size()));
    for (detail::BackendEntry& item : opened->entries) {
        const auto it = lastIndex.find(item.entry.path);
        if (it == lastIndex.end()) {
            lastIndex.insert(item.entry.path, static_cast<qsizetype>(unique.size()));
            unique.push_back(std::move(item));
        } else {
            unique[static_cast<size_t>(it.value())] = std::move(item);
        }
    }
    std::sort(unique.begin(), unique.end(), [](const detail::BackendEntry& lhs, const detail::BackendEntry& rhs) {
        return detail::archiveEntryLess(lhs.entry, rhs.entry);
    });

    impl->entries.reserve(unique.size());
    impl->locations.reserve(unique.size());
    impl->indexByPath.reserve(static_cast<qsizetype>(unique.size()));
    for (detail::BackendEntry& item : unique) {
        impl->indexByPath.insert(item.entry.path, static_cast<qsizetype>(impl->entries.size()));
        impl->entries.push_back(std::move(item.entry));
        impl->locations.push_back(item.location);
    }

    return std::shared_ptr<ArchiveProvider>(new ArchiveProvider(std::move(impl)));
}

QString ArchiveProvider::archivePath() const
{
    return m_impl->archivePath;
}

std::span<const ArchiveEntry> ArchiveProvider::entries() const
{
    return std::span<const ArchiveEntry>(m_impl->entries.data(), m_impl->entries.size());
}

std::vector<ArchiveEntry> ArchiveProvider::list(const QString& innerDirectory) const
{
    const std::optional<QString> normalized = detail::normalizeArchivePath(innerDirectory, true);
    if (!normalized) {
        return {};
    }
    const QString directory = *normalized;
    const QString prefix = directory.isEmpty() ? QString() : directory + u'/';

    bool directoryExists = directory.isEmpty();
    if (!directoryExists) {
        for (const ArchiveEntry& entry : m_impl->entries) {
            if (entry.path == directory || entry.path.startsWith(prefix)) {
                directoryExists = true;
                break;
            }
        }
    }
    if (!directoryExists) {
        return {};
    }

    std::vector<ArchiveEntry> result;
    QHash<QString, qsizetype> indexByName;
    for (const ArchiveEntry& entry : m_impl->entries) {
        if (!prefix.isEmpty() && !entry.path.startsWith(prefix)) {
            continue;
        }
        const QStringView remainder = QStringView(entry.path).mid(prefix.size());
        if (remainder.isEmpty()) {
            continue;
        }
        const qsizetype slash = remainder.indexOf(u'/');
        const QString childPath = prefix + (slash < 0 ? remainder.toString() : remainder.left(slash).toString());
        const bool impliedDirectory = slash >= 0;

        const auto it = indexByName.find(childPath);
        if (it == indexByName.end()) {
            ArchiveEntry child;
            child.path = childPath;
            child.isDirectory = impliedDirectory || entry.isDirectory;
            if (!child.isDirectory) {
                child.size = entry.size;
                child.modifiedTicks = entry.modifiedTicks;
            }
            indexByName.insert(childPath, static_cast<qsizetype>(result.size()));
            result.push_back(std::move(child));
        } else if (impliedDirectory) {
            ArchiveEntry& existing = result[static_cast<size_t>(it.value())];
            if (!existing.isDirectory) {
                existing.isDirectory = true;
                existing.size = 0;
                existing.modifiedTicks = 0;
            }
        }
    }

    std::sort(result.begin(), result.end(), detail::archiveEntryLess);
    return result;
}

std::expected<QByteArray, QString> ArchiveProvider::readFile(const QString& innerPath, qsizetype maxBytes) const
{
    const std::optional<QString> normalized = detail::normalizeArchivePath(innerPath);
    if (!normalized) {
        return std::unexpected(QStringLiteral("Invalid archive path: %1").arg(innerPath));
    }
    if (normalized->isEmpty()) {
        return std::unexpected(QStringLiteral("Path is the archive root, not a file: %1").arg(innerPath));
    }
    const auto it = m_impl->indexByPath.constFind(*normalized);
    if (it == m_impl->indexByPath.cend()) {
        if (hasChildEntries(m_impl->entries, *normalized)) {
            return std::unexpected(QStringLiteral("Entry is a directory, not a file: %1").arg(*normalized));
        }
        return std::unexpected(QStringLiteral("Entry not found in archive: %1").arg(*normalized));
    }
    const size_t index = static_cast<size_t>(it.value());
    const ArchiveEntry& entry = m_impl->entries[index];
    if (entry.isDirectory) {
        return std::unexpected(QStringLiteral("Entry is a directory, not a file: %1").arg(entry.path));
    }
    if (maxBytes >= 0 && entry.size > static_cast<std::uint64_t>(maxBytes)) {
        return std::unexpected(
            QStringLiteral("Entry is too large to open in memory (%1 bytes, limit %2): %3")
                .arg(entry.size)
                .arg(static_cast<std::uint64_t>(maxBytes))
                .arg(entry.path));
    }
    std::expected<QByteArray, QString> data = m_impl->backend->read(m_impl->locations[index]);
    if (!data) {
        return std::unexpected(QStringLiteral("Cannot read %1: %2").arg(entry.path, data.error()));
    }
    return data;
}

std::expected<void, QString> ArchiveProvider::extract(const QString& innerPath, const QString& targetDirectory,
                                                      const CancelToken& cancel) const
{
    if (targetDirectory.trimmed().isEmpty()) {
        return std::unexpected(QStringLiteral("Target directory is empty"));
    }
    const std::optional<QString> normalized = detail::normalizeArchivePath(innerPath, true);
    if (!normalized) {
        return std::unexpected(QStringLiteral("Invalid archive path: %1").arg(innerPath));
    }
    const QString path = *normalized;

    const QString target = QDir::cleanPath(targetDirectory);
    if (target.isEmpty() || !QDir().mkpath(target)) {
        return std::unexpected(QStringLiteral("Cannot create target directory: %1").arg(targetDirectory));
    }
    const QString targetPrefix = target.endsWith(u'/') ? target : target + u'/';

    auto destinationFor = [&](const QString& relativePath) -> std::expected<QString, QString> {
        if (!detail::isSafeRelativePath(relativePath)) {
            return std::unexpected(QStringLiteral("Refusing to extract unsafe path: %1").arg(relativePath));
        }
        const QString destination = QDir::cleanPath(target + u'/' + relativePath);
        if (!destination.startsWith(targetPrefix, Qt::CaseInsensitive)) {
            return std::unexpected(QStringLiteral("Refusing to write outside target directory: %1").arg(relativePath));
        }
        return destination;
    };

    auto createDirectory = [&](const QString& relativePath) -> std::expected<void, QString> {
        std::expected<QString, QString> destination = destinationFor(relativePath);
        if (!destination) {
            return std::unexpected(destination.error());
        }
        if (!QDir().mkpath(*destination)) {
            return std::unexpected(QStringLiteral("Cannot create directory: %1").arg(*destination));
        }
        return {};
    };

    auto extractFile = [&](const ArchiveEntry& entry, const QString& relativePath) -> std::expected<void, QString> {
        std::expected<QString, QString> destination = destinationFor(relativePath);
        if (!destination) {
            return std::unexpected(destination.error());
        }
        const QString parent = QFileInfo(*destination).absolutePath();
        if (!parent.isEmpty() && !QDir().mkpath(parent)) {
            return std::unexpected(QStringLiteral("Cannot create directory: %1").arg(parent));
        }
        std::expected<QByteArray, QString> data = readFile(entry.path, -1);
        if (!data) {
            return std::unexpected(data.error());
        }
        return writeFileContents(*destination, *data);
    };

    if (path.isEmpty()) {
        for (const ArchiveEntry& entry : m_impl->entries) {
            if (cancel.isCancelled()) {
                return std::unexpected(QStringLiteral("Extraction cancelled"));
            }
            const std::expected<void, QString> result =
                entry.isDirectory ? createDirectory(entry.path) : extractFile(entry, entry.path);
            if (!result) {
                return std::unexpected(result.error());
            }
        }
        return {};
    }

    const auto it = m_impl->indexByPath.constFind(path);
    const bool found = it != m_impl->indexByPath.cend();
    const bool childrenExist = hasChildEntries(m_impl->entries, path);
    if (!found && !childrenExist) {
        return std::unexpected(QStringLiteral("Entry not found in archive: %1").arg(path));
    }
    if (found && !childrenExist && !m_impl->entries[static_cast<size_t>(it.value())].isDirectory) {
        const ArchiveEntry& selected = m_impl->entries[static_cast<size_t>(it.value())];
        return extractFile(selected, QFileInfo(selected.path).fileName());
    }

    const QString subtreePrefix = path + u'/';
    for (const ArchiveEntry& entry : m_impl->entries) {
        if (cancel.isCancelled()) {
            return std::unexpected(QStringLiteral("Extraction cancelled"));
        }
        if (entry.path != path && !entry.path.startsWith(subtreePrefix)) {
            continue;
        }
        if (entry.path == path && !entry.isDirectory && childrenExist) {
            continue;  // an implicit directory wins over a conflicting file record
        }
        const std::expected<void, QString> result =
            entry.isDirectory ? createDirectory(entry.path) : extractFile(entry, entry.path);
        if (!result) {
            return std::unexpected(result.error());
        }
    }
    return {};
}

ArchiveInfo ArchiveProvider::info() const
{
    ArchiveInfo info;
    const QString suffix = QFileInfo(m_impl->archivePath).suffix().toLower();
    if (suffix == QStringLiteral("zip")) {
        info.format = QStringLiteral("ZIP");
    } else if (suffix == QStringLiteral("7z") || isSevenZipVolumeFileName(m_impl->archivePath)) {
        info.format = QStringLiteral("7Z");
    } else if (suffix == QStringLiteral("tar")) {
        info.format = QStringLiteral("TAR");
    } else if (suffix == QStringLiteral("gz") || suffix == QStringLiteral("tgz")) {
        info.format = QStringLiteral("GZIP");
    } else if (suffix == QStringLiteral("xz")) {
        info.format = QStringLiteral("XZ");
    } else if (suffix == QStringLiteral("bz2")) {
        info.format = QStringLiteral("BZIP2");
    } else if (suffix == QStringLiteral("iso")) {
        info.format = QStringLiteral("ISO9660");
    } else if (suffix == QStringLiteral("cab")) {
        info.format = QStringLiteral("CAB");
    } else if (suffix == QStringLiteral("rar")) {
        info.format = QStringLiteral("RAR");
    } else {
        info.format = suffix.toUpper();
    }
    info.entryCount = static_cast<qsizetype>(m_impl->entries.size());
    bool allCompressedKnown = true;
    bool anyFile = false;
    for (const ArchiveEntry& entry : m_impl->entries) {
        info.totalUncompressed += entry.size;
        info.totalCompressed += entry.compressedSize;
        info.anyEncrypted = info.anyEncrypted || entry.isEncrypted;
        if (!entry.isDirectory) {
            anyFile = true;
            if (entry.size > 0 && entry.compressedSize == 0) {
                allCompressedKnown = false;
            }
        }
    }
    info.hasCompressedSizes = anyFile && allCompressedKnown;
    return info;
}

std::expected<void, QString> ArchiveProvider::verify(const CancelToken& cancel) const
{
    for (const ArchiveEntry& entry : m_impl->entries) {
        if (cancel.isCancelled()) {
            return std::unexpected(QStringLiteral("Verification cancelled"));
        }
        if (entry.isDirectory) {
            continue;
        }
        const std::expected<QByteArray, QString> data = readFile(entry.path, -1);
        if (!data) {
            return std::unexpected(QStringLiteral("Entry '%1': %2").arg(entry.path, data.error()));
        }
    }
    return {};
}

std::expected<void, QString> ArchiveProvider::createArchive(const QString& archivePath,
                                                            const QStringList& sourcePaths,
                                                            const CreateArchiveOptions& options)
{
    if (archivePath.trimmed().isEmpty()) {
        return std::unexpected(QStringLiteral("Archive path is empty"));
    }
    if (QFileInfo::exists(archivePath)) {
        return std::unexpected(QStringLiteral("Archive already exists: %1").arg(archivePath));
    }
    // External MultiArc archivers claim non-built-in suffixes before the
    // Format switch (there is no Format value for them, so options.format is
    // ignored on this path); built-in suffixes keep precedence, exactly as
    // when opening. A matching definition without an "add" command is a
    // read-only format; no match falls through to the built-in formats.
    if (!isBuiltInArchive(archivePath)) {
        if (const std::optional<detail::ExternalArchiverDefinition> externalDefinition =
                detail::findExternalArchiverDefinition(archivePath);
            externalDefinition) {
            if (externalDefinition->addCommand.trimmed().isEmpty()) {
                return std::unexpected(
                    QStringLiteral("external archiver for .%1 is read-only (no add command configured)")
                        .arg(QFileInfo(archivePath).suffix().toLower()));
            }
            return detail::createExternalArchiverArchive(archivePath, sourcePaths, options);
        }
    }
    switch (options.format) {
    case CreateArchiveOptions::Format::Zip:
        if (!options.password.isEmpty()) {
            return detail::createLibarchiveArchive(archivePath, sourcePaths, options);
        }
        return detail::createZipArchive(archivePath, sourcePaths, options.compressionLevel, options.recursive);
    case CreateArchiveOptions::Format::Tar:
        return detail::createTarArchive(archivePath, sourcePaths, false, options.compressionLevel,
                                        options.recursive);
    case CreateArchiveOptions::Format::TarGz:
        return detail::createTarArchive(archivePath, sourcePaths, true, options.compressionLevel,
                                        options.recursive);
    case CreateArchiveOptions::Format::SevenZip:
        // libarchive cannot write split 7z volumes, so multi-volume (and
        // encrypted) creation goes through 7z.exe even without a password.
        if (!options.password.isEmpty() || options.volumeSizeBytes > 0)
        {
            return detail::createSevenZipArchive(archivePath, sourcePaths, options);
        }
        return detail::createLibarchiveArchive(archivePath, sourcePaths, options);
    }
    return std::unexpected(QStringLiteral("Unsupported archive creation format"));
}

std::expected<void, QString> ArchiveProvider::repackArchiveEntry(const QString& archivePath,
                                                                 const QString& innerPath,
                                                                 const QString& replacementFilePath,
                                                                 const CancelToken& cancel)
{
    auto opened = open(archivePath);
    if (!opened)
    {
        return std::unexpected(opened.error());
    }
    std::shared_ptr<ArchiveProvider> provider = std::move(*opened);
    if (provider->info().anyEncrypted)
    {
        return std::unexpected(QStringLiteral("Encrypted archives cannot be repacked yet: %1").arg(archivePath));
    }

    const QString suffix = QFileInfo(archivePath).suffix().toLower();
    CreateArchiveOptions options;
    if (suffix == QStringLiteral("zip"))
    {
        options.format = CreateArchiveOptions::Format::Zip;
    }
    else if (suffix == QStringLiteral("tar"))
    {
        options.format = CreateArchiveOptions::Format::Tar;
    }
    else if (suffix == QStringLiteral("gz") || suffix == QStringLiteral("tgz"))
    {
        options.format = CreateArchiveOptions::Format::TarGz;
    }
    else if (suffix == QStringLiteral("7z"))
    {
        options.format = CreateArchiveOptions::Format::SevenZip;
    }
    else
    {
        return std::unexpected(QStringLiteral("Repacking is supported for ZIP, TAR, TAR.GZ and 7Z archives: %1")
                                   .arg(archivePath));
    }

    const std::optional<QString> normalized = detail::normalizeArchivePath(innerPath);
    if (!normalized || normalized->isEmpty())
    {
        return std::unexpected(QStringLiteral("Invalid archive path: %1").arg(innerPath));
    }
    const ArchiveEntry* targetEntry = nullptr;
    for (const ArchiveEntry& entry : provider->entries())
    {
        if (entry.path == *normalized)
        {
            targetEntry = &entry;
            break;
        }
    }
    if (targetEntry == nullptr)
    {
        return std::unexpected(QStringLiteral("Entry not found in archive: %1").arg(*normalized));
    }
    if (targetEntry->isDirectory)
    {
        return std::unexpected(QStringLiteral("Entry is a directory, not a file: %1").arg(*normalized));
    }
    if (!QFileInfo(replacementFilePath).isFile())
    {
        return std::unexpected(QStringLiteral("Replacement file does not exist: %1").arg(replacementFilePath));
    }

    QTemporaryDir temp;
    if (!temp.isValid())
    {
        return std::unexpected(QStringLiteral("Cannot create temporary directory for repacking"));
    }
    const QString extractDir = temp.path() + QStringLiteral("/extract");
    if (!QDir().mkpath(extractDir))
    {
        return std::unexpected(QStringLiteral("Cannot create directory: %1").arg(extractDir));
    }
    if (auto extracted = provider->extract(QString{}, extractDir, cancel); !extracted)
    {
        return extracted;
    }
    if (cancel.isCancelled())
    {
        return std::unexpected(QStringLiteral("Repacking cancelled"));
    }

    const QString targetFile = QStringLiteral("%1/%2").arg(extractDir, *normalized);
    QFile::remove(targetFile);
    if (!QFile::copy(replacementFilePath, targetFile))
    {
        return std::unexpected(QStringLiteral("Cannot place replacement file in repack directory: %1").arg(targetFile));
    }

    QStringList sources;
    for (const QFileInfo& child : QDir(extractDir).entryInfoList(
             QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDir::Name))
    {
        sources.append(child.absoluteFilePath());
    }
    const QString repackedPath = temp.path() + QStringLiteral("/repacked.") + suffix;
    if (auto created = createArchive(repackedPath, sources, options); !created)
    {
        return created;
    }

    // Swap the repacked file over the original, keeping a same-directory
    // backup until the copy succeeds so a failure cannot lose the archive.
    const QString backupPath = archivePath + QStringLiteral(".repack-bak");
    QFile::remove(backupPath);
    if (!QFile::rename(archivePath, backupPath))
    {
        return std::unexpected(QStringLiteral("Cannot replace archive (rename failed): %1").arg(archivePath));
    }
    if (!QFile::copy(repackedPath, archivePath))
    {
        QFile::rename(backupPath, archivePath);
        return std::unexpected(QStringLiteral("Cannot write repacked archive: %1").arg(archivePath));
    }
    QFile::remove(backupPath);
    return {};
}

}  // namespace fc
