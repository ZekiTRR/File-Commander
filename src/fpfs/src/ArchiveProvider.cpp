#include "fpfs/ArchiveProvider.h"

#include "ArchiveBackend.h"
#include "ArchiveUtils.h"
#include "ExternalArchiverBackend.h"
#include "fpfs/PackerPluginBridge.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>
#include <QStringView>
#include <QUuid>

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace fc::detail {
[[nodiscard]] std::expected<OpenedArchive, QString> openPackerPluginArchive(const QString& archivePath,
                                                                            const QString& password);
}  // namespace fc::detail

namespace fc {

class ArchiveProvider::Impl
{
public:
    QString archivePath;
    std::vector<ArchiveEntry> entries;
    std::vector<detail::EntryLocation> locations;
    QHash<QString, qsizetype> indexByPath;
    std::vector<ArchiveWarning> warnings;
    std::unique_ptr<detail::ArchiveBackend> backend;
    // Serializes every access to `backend`, the only mutable state after
    // open(). The metadata vectors above are immutable then, so list/info
    // stay lock-free (the UI thread reads them). Non-recursive: streamAt is
    // the innermost chokepoint and calls no public provider method.
    mutable QMutex backendMutex;

    // Streams entries[index] (following hard-link chains, resolving
    // listing-known symlink targets) through the backend chunked reader.
    [[nodiscard]] std::expected<void, QString> streamAt(size_t index, std::uint64_t offset, std::int64_t length,
                                                        std::size_t chunkSize, const ArchiveChunkCallback& sink,
                                                        const CancelToken& cancel) const
    {
        if (!sink) {
            return std::unexpected(QStringLiteral("Chunk callback is required"));
        }
        const QMutexLocker backendLocker(&backendMutex);
        size_t current = index;
        for (int guard = 0; guard < 16 && entries[current].isHardlink; ++guard) {
            const QString target = entries[current].symlinkTarget;
            if (target.isEmpty()) {
                return std::unexpected(QStringLiteral("Hard link entry has no target: %1").arg(entries[current].path));
            }
            const std::optional<QString> normalized = detail::normalizeArchivePath(target);
            if (!normalized || normalized->isEmpty()) {
                return std::unexpected(QStringLiteral("Hard link target is not a safe archive path: %1").arg(target));
            }
            const auto it = indexByPath.constFind(*normalized);
            if (it == indexByPath.cend()) {
                return std::unexpected(QStringLiteral("Hard link target not in archive: %1").arg(*normalized));
            }
            const size_t next = static_cast<size_t>(it.value());
            if (next == current) {
                return std::unexpected(QStringLiteral("Hard link cycle at %1").arg(entries[current].path));
            }
            current = next;
        }
        if (entries[current].isHardlink) {
            return std::unexpected(QStringLiteral("Hard link chain too deep at %1").arg(entries[current].path));
        }

        const ArchiveEntry& entry = entries[current];
        const detail::EntryLocation& location = locations[current];
        const QByteArray knownTarget = !location.symlinkTarget.isEmpty()
                                           ? location.symlinkTarget
                                           : entry.symlinkTarget.toUtf8();
        if (entry.isSymlink && (location.isSymlink || !knownTarget.isEmpty())) {
            detail::ChunkRangeFilter filter;
            filter.offset = offset;
            filter.length = length;
            const std::size_t step = detail::sanitizeChunkSize(chunkSize);
            const detail::ChunkSink backendSink = sink;
            for (std::size_t pos = 0; pos < static_cast<std::size_t>(knownTarget.size()); pos += step) {
                if (filter.satisfied()) {
                    break;
                }
                const std::size_t end =
                    std::min<std::size_t>(static_cast<std::size_t>(knownTarget.size()), pos + step);
                if (auto result = filter.push(knownTarget.mid(static_cast<qsizetype>(pos),
                                                              static_cast<qsizetype>(end - pos)),
                                              backendSink, cancel);
                    !result) {
                    return result;
                }
            }
            return {};
        }
        return backend->readChunked(location, offset, length, chunkSize, sink, cancel);
    }

    [[nodiscard]] std::expected<size_t, QString> resolveIndex(const QString& innerPath) const
    {
        const std::optional<QString> normalized = detail::normalizeArchivePath(innerPath);
        if (!normalized) {
            return std::unexpected(QStringLiteral("Invalid archive path: %1").arg(innerPath));
        }
        if (normalized->isEmpty()) {
            return std::unexpected(QStringLiteral("Path is the archive root, not a file: %1").arg(innerPath));
        }
        const auto it = indexByPath.constFind(*normalized);
        if (it == indexByPath.cend()) {
            return std::unexpected(QStringLiteral("Entry not found in archive: %1").arg(*normalized));
        }
        return static_cast<size_t>(it.value());
    }
};

namespace {

// True for multi-volume 7z file names such as "vol.7z.001".
bool isSevenZipVolumeFileName(const QString& filePath)
{
    static const QRegularExpression sevenZipVolumePattern(QStringLiteral(R"(\.7z\.\d{3}$)"),
                                                          QRegularExpression::CaseInsensitiveOption);
    return sevenZipVolumePattern.match(QFileInfo(filePath).fileName()).hasMatch();
}

// True for split-ZIP volume names: "vol.zip.001" (7-Zip style) and
// "vol.z01".."vol.z99" (WinZip/Info-ZIP style, last volume is ".zip").
bool isZipVolumeFileName(const QString& filePath)
{
    static const QRegularExpression zipDotPattern(QStringLiteral(R"(\.zip\.\d{3}$)"),
                                                  QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression zPattern(QStringLiteral(R"(\.z\d{2}$)"),
                                             QRegularExpression::CaseInsensitiveOption);
    const QString name = QFileInfo(filePath).fileName();
    return zipDotPattern.match(name).hasMatch() || zPattern.match(name).hasMatch();
}

bool isBuiltInArchive(const QString& filePath)
{
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    return suffix == QStringLiteral("zip") || suffix == QStringLiteral("tar") || suffix == QStringLiteral("gz") ||
           suffix == QStringLiteral("tgz") || suffix == QStringLiteral("xz") || suffix == QStringLiteral("bz2") ||
           suffix == QStringLiteral("lzma") || suffix == QStringLiteral("7z") || suffix == QStringLiteral("iso") ||
           suffix == QStringLiteral("udf") || suffix == QStringLiteral("cab") || suffix == QStringLiteral("rar") ||
           isSevenZipVolumeFileName(filePath) || isZipVolumeFileName(filePath);
}

bool hasChildEntries(const std::vector<ArchiveEntry>& entries, const QString& path)
{
    if (path.isEmpty()) {
        return !entries.empty();
    }
    const QString prefix = path + u'/';
    return std::any_of(entries.begin(), entries.end(),
                       [&prefix](const ArchiveEntry& entry) { return entry.path.startsWith(prefix); });
}

bool entryExists(const std::vector<ArchiveEntry>& entries, const QHash<QString, qsizetype>& indexByPath,
                 const QString& path)
{
    return indexByPath.contains(path) || hasChildEntries(entries, path);
}

#ifdef _WIN32
QString win32ErrorString(DWORD error)
{
    return QStringLiteral("Win32 error %1").arg(static_cast<qulonglong>(error));
}

QString lastWin32ErrorString()
{
    return win32ErrorString(GetLastError());
}

// Clears the read-only bit of one entry (a reparse point is never followed:
// SetFileAttributesW acts on the link itself). A failure to clear it is
// logged instead of being silently ignored.
void clearReadonlyWin(const QString& path)
{
    const std::wstring wide = toWin32Path(path).toStdWString();
    const DWORD attributes = GetFileAttributesW(wide.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_READONLY) == 0) {
        return;
    }
    if (SetFileAttributesW(wide.c_str(), attributes & ~FILE_ATTRIBUTE_READONLY) == FALSE) {
        qWarning().noquote() << "clearReadonlyWin: cannot clear read-only attribute on" << path << ":"
                             << win32ErrorString(GetLastError());
    }
}

bool applyReadonlyWin(const QString& path, bool readonly)
{
    const std::wstring wide = toWin32Path(path).toStdWString();
    DWORD attributes = GetFileAttributesW(wide.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    const DWORD updated = readonly ? (attributes | FILE_ATTRIBUTE_READONLY)
                                   : (attributes & ~FILE_ATTRIBUTE_READONLY);
    return updated == attributes || SetFileAttributesW(wide.c_str(), updated) != FALSE;
}

bool applyFileTimesWin(const QString& path, std::int64_t filetimeTicks)
{
    if (filetimeTicks <= 0) {
        return false;
    }
    const std::wstring wide = toWin32Path(path).toStdWString();
    // FILE_FLAG_BACKUP_SEMANTICS is required to open a directory handle;
    // without it CreateFileW fails on directory entries.
    const HANDLE handle = CreateFileW(wide.c_str(), FILE_WRITE_ATTRIBUTES,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    FILETIME times{};
    times.dwLowDateTime = static_cast<DWORD>(static_cast<std::uint64_t>(filetimeTicks) & 0xFFFFFFFFULL);
    times.dwHighDateTime = static_cast<DWORD>(static_cast<std::uint64_t>(filetimeTicks) >> 32U);
    const bool ok = SetFileTime(handle, nullptr, nullptr, &times) != FALSE;
    CloseHandle(handle);
    return ok;
}

std::int64_t filetimeTicksFromQDateTime(const QDateTime& dateTime)
{
    if (!dateTime.isValid()) {
        return 0;
    }
    const qint64 millis = dateTime.toMSecsSinceEpoch();
    return (millis + 11644473600000LL) * 10000LL;
}

// Enumerates the children of `directory` with Win32 FindFirstFileW (not Qt),
// so the attributes of each entry are reported without following it. Calls
// `visit` for every entry except "." and "..".
template <typename Visitor>
void forEachChildWin32(const QString& directory, const Visitor& visit)
{
    const QString childPrefix = directory.endsWith(u'/') || directory.endsWith(u'\\') ? directory : directory + u'/';
    // toExtendedWin32Path() even below MAX_PATH: a directory just under the
    // limit can still hold children whose full path crosses it. Relative
    // paths are returned unchanged.
    const std::wstring pattern = toExtendedWin32Path(childPrefix + u'*').toStdWString();
    WIN32_FIND_DATAW data{};
    const HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        const QString name = QString::fromWCharArray(data.cFileName);
        if (name == QStringLiteral(".") || name == QStringLiteral("..")) {
            continue;
        }
        visit(childPrefix + name, data.dwFileAttributes);
    } while (FindNextFileW(find, &data) != FALSE);
    FindClose(find);
}

// Recursively removes `path` with an explicit reparse guard: a reparse point
// of any kind (symbolic link, junction, mount point, ...) is unlinked as an
// entry and NEVER entered, so content reachable through it is left alone.
void removeTreeWin32(const QString& path)
{
    const std::wstring wide = toWin32Path(path).toStdWString();
    const DWORD attributes = GetFileAttributesW(wide.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return; // already gone
    }
    const bool isDirectory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const bool isReparse = (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    if (!isDirectory || isReparse) {
        clearReadonlyWin(path);
        const BOOL removed = isDirectory ? RemoveDirectoryW(wide.c_str()) : DeleteFileW(wide.c_str());
        if (removed == FALSE) {
            const DWORD error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
                qWarning().noquote() << "removeTreeQuiet: cannot remove" << path << ":"
                                     << win32ErrorString(error);
            }
        }
        return;
    }
    // Real directory: empty it first (post-order) so it can be removed.
    forEachChildWin32(path, [](const QString& child, DWORD) { removeTreeWin32(child); });
    clearReadonlyWin(path);
    if (RemoveDirectoryW(wide.c_str()) == FALSE) {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
            qWarning().noquote() << "removeTreeQuiet: cannot remove directory" << path << ":"
                                 << win32ErrorString(error);
        }
    }
}

// Recursively clears read-only bits on a real directory tree. Reparse points
// are never entered: only the link entry itself has its attribute cleared.
void clearReadonlyTreeWin32(const QString& path)
{
    const std::wstring wide = toWin32Path(path).toStdWString();
    const DWORD attributes = GetFileAttributesW(wide.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return;
    }
    clearReadonlyWin(path);
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return;
    }
    forEachChildWin32(path, [](const QString& child, DWORD) { clearReadonlyTreeWin32(child); });
}
#else
void clearReadonlyWin(const QString&) {}
bool applyReadonlyWin(const QString&, bool) { return false; }
bool applyFileTimesWin(const QString&, std::int64_t) { return false; }
std::int64_t filetimeTicksFromQDateTime(const QDateTime&) { return 0; }
QString win32ErrorString(DWORD) { return QStringLiteral("unsupported platform"); }
QString lastWin32ErrorString() { return QStringLiteral("unsupported platform"); }
#endif

// Removes a file, link or directory tree (best effort), clearing read-only
// attributes first so restored archives can be cleaned up. Never follows a
// reparse point (symbolic link, junction, mount point, ...): the link itself
// is removed and the content it points to is untouched.
void removeTreeQuietImpl(const QString& path)
{
    if (path.isEmpty()) {
        return;
    }
#ifdef _WIN32
    removeTreeWin32(path);
#else
    const QFileInfo info(path);
    if (info.isSymLink() || info.isFile()) {
        clearReadonlyWin(path);
        QFile::remove(path);
        return;
    }
    if (info.isDir()) {
        QDirIterator iterator(path, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                              QDirIterator::Subdirectories);
        while (iterator.hasNext()) {
            clearReadonlyWin(iterator.next());
        }
        QDir(path).removeRecursively();
    }
#endif
}

// True for anything occupying `path`, including a dangling symbolic link
// (QFileInfo::exists() follows links and reports false for those).
bool entryOccupiesPath(const QString& path)
{
    const QFileInfo info(path);
    return info.exists() || info.isSymLink();
}

enum class PathKind
{
    Missing,
    Regular,
    Reparse
};

// Classifies a path without following it: symlinks, junctions and any other
// reparse point count as Reparse.
PathKind classifyPath(const QString& path)
{
#ifdef _WIN32
    const std::wstring wide = toWin32Path(path).toStdWString();
    const DWORD attributes = GetFileAttributesW(wide.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return PathKind::Missing;
    }
    return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ? PathKind::Reparse : PathKind::Regular;
#else
    const QFileInfo info(path);
    if (info.isSymLink()) {
        return PathKind::Reparse;
    }
    return info.exists() ? PathKind::Regular : PathKind::Missing;
#endif
}

// First free sibling of `path` in the "name (n).ext" series (n starts at 2).
QString autoRenamedPath(const QString& path)
{
    const QFileInfo info(path);
    const QString directory = info.absolutePath();
    const QString suffix = info.suffix();
    const QString stem = suffix.isEmpty() ? info.fileName() : info.completeBaseName();
    for (int counter = 2; counter < 10000; ++counter) {
        QString candidate = directory + u'/' + stem + QStringLiteral(" (%1)").arg(counter);
        if (!suffix.isEmpty()) {
            candidate += u'.' + suffix;
        }
        if (!entryOccupiesPath(candidate)) {
            return candidate;
        }
    }
    return path;
}

// Clears read-only bits on a path (recursively for a real directory) so it
// can be renamed aside for undo. Reparse points are never entered: only the
// link entry itself is touched.
void clearReadonlyTree(const QString& path)
{
#ifdef _WIN32
    clearReadonlyTreeWin32(path);
#else
    const QFileInfo info(path);
    if (!info.isDir() || info.isSymLink()) {
        clearReadonlyWin(path);
        return;
    }
    QDirIterator iterator(path, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                          QDirIterator::Subdirectories);
    while (iterator.hasNext()) {
        clearReadonlyWin(iterator.next());
    }
    clearReadonlyWin(path);
#endif
}

// Moves an existing file/link/directory out of the way (undo backup). The
// backup is a sibling, so the rename never crosses a volume. Both paths go
// through toWin32Path(): the ".fcundo-<uuid>" suffix alone can push a valid
// path past MAX_PATH.
bool moveEntryAside(const QString& path, const QString& backupPath)
{
    const QFileInfo info(path);
    if (info.isDir() && !info.isSymLink()) {
        clearReadonlyTree(path);
        return QDir().rename(toWin32Path(path), toWin32Path(backupPath));
    }
    clearReadonlyWin(path);
    return QFile::rename(toWin32Path(path), toWin32Path(backupPath));
}

// Puts a backup made by moveEntryAside() back at its original path.
bool restoreAside(const QString& backupPath, const QString& path, bool isDirectory)
{
    return isDirectory ? QDir().rename(toWin32Path(backupPath), toWin32Path(path))
                       : QFile::rename(toWin32Path(backupPath), toWin32Path(path));
}

// The one and only temporary directory fpfs is allowed to use: "temp"
// inside Settings::dataDirectory() (the executable folder — File Commander
// is fully portable, system temp / %TEMP% / %APPDATA% are never touched).
// Created on demand; failure is an explicit error, never a fallback.
std::expected<QString, QString> fpfsTempDirectory()
{
    const QString dir = QDir(Settings::dataDirectory()).filePath(QStringLiteral("temp"));
    if (!QDir().mkpath(dir)) {
        return std::unexpected(
            QStringLiteral("Cannot create temporary directory under the executable folder: %1").arg(dir));
    }
    return dir;
}

QString uniqueSuffix()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

// Atomically replaces destinationPath by tempPath (backup/rollback rename
// dance). destinationPath must exist. The temp file lives under the
// executable folder and may be on another volume than the archive, in
// which case rename falls back to copy-into-place (still rolled back from
// the backup on failure, so the original is never lost).
std::expected<void, QString> atomicReplaceFile(const QString& tempPath, const QString& destinationPath)
{
    const QString backupPath = destinationPath + QStringLiteral(".fc-backup-") + uniqueSuffix();
    // Extended-length forms for every file operation: the backup suffix alone
    // can push a path that fits MAX_PATH past the Win32 limit.
    const QString winTemp = toWin32Path(tempPath);
    const QString winDestination = toWin32Path(destinationPath);
    const QString winBackup = toWin32Path(backupPath);
    clearReadonlyWin(destinationPath);
    if (!QFile::rename(winDestination, winBackup)) {
        return std::unexpected(QStringLiteral("Cannot replace archive (rename to backup failed): %1")
                                   .arg(destinationPath));
    }
    if (!QFile::rename(winTemp, winDestination)) {
        if (!QFile::copy(winTemp, winDestination)) {
            // Roll back: drop any partial output, then put the backup back.
            if (!QFile::remove(winDestination) && classifyPath(destinationPath) != PathKind::Missing) {
                qWarning().noquote() << "atomicReplaceFile: cannot remove partial file" << destinationPath;
            }
            if (!QFile::rename(winBackup, winDestination)) {
                return std::unexpected(
                    QStringLiteral("Cannot replace archive (rename into place failed, and restoring backup %1 "
                                   "failed): %2")
                        .arg(backupPath, destinationPath));
            }
            return std::unexpected(QStringLiteral("Cannot replace archive (rename into place failed): %1")
                                       .arg(destinationPath));
        }
        if (!QFile::remove(winTemp)) {
            qWarning().noquote() << "atomicReplaceFile: cannot remove temporary file after copy:" << tempPath;
        }
    }
    clearReadonlyWin(backupPath);
    if (!QFile::remove(winBackup)) {
        qWarning().noquote() << "atomicReplaceFile: cannot remove backup file after replace:" << backupPath;
    }
    return {};
}

// Copies one disk source file/directory tree onto destPath in the staging
// extract directory (merging into an existing directory), preserving
// mtimes. Reparse-point directories are skipped, never followed.
std::expected<void, QString> copySourceToStaging(const QString& sourcePath, const QString& destPath,
                                                  const CancelToken& cancel)
{
    if (cancel.isCancelled()) {
        return std::unexpected(QStringLiteral("Operation cancelled"));
    }
    const QFileInfo info(sourcePath);
    if (info.isDir() && !info.isSymLink()) {
        if (!QDir().mkpath(destPath)) {
            return std::unexpected(QStringLiteral("Cannot create directory: %1").arg(destPath));
        }
        const QFileInfoList children =
            QDir(sourcePath).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                                           QDir::Name);
        for (const QFileInfo& child : children) {
            if (child.isDir() && child.isSymLink()) {
                continue; // never follow reparse points while adding
            }
            if (auto result = copySourceToStaging(child.absoluteFilePath(), destPath + u'/' + child.fileName(), cancel);
                !result) {
                return result;
            }
        }
        return {};
    }
    if (!info.isFile()) {
        return std::unexpected(QStringLiteral("Source does not exist: %1").arg(sourcePath));
    }
    const QString parent = QFileInfo(destPath).absolutePath();
    if (!parent.isEmpty() && !QDir().mkpath(parent)) {
        return std::unexpected(QStringLiteral("Cannot create directory: %1").arg(parent));
    }
    removeTreeQuietImpl(destPath);
    if (!QFile::copy(sourcePath, destPath)) {
        return std::unexpected(QStringLiteral("Cannot copy source into staging area: %1").arg(sourcePath));
    }
#ifdef _WIN32
    const std::int64_t ticks = filetimeTicksFromQDateTime(info.lastModified());
    if (ticks > 0) {
        applyFileTimesWin(destPath, ticks);
    }
#endif
    return {};
}

}  // namespace

namespace detail {

void removeTreeQuiet(const QString& path)
{
    removeTreeQuietImpl(path);
}

}  // namespace detail

ArchiveProvider::ArchiveProvider(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}

ArchiveProvider::~ArchiveProvider() = default;

bool ArchiveProvider::isSupportedArchive(const QString& filePath)
{
    if (isBuiltInArchive(filePath) || detail::findExternalArchiverDefinition(filePath).has_value())
    {
        return true;
    }
    // Last resort: a packer plugin (WCX through the fcui bridge) claims the
    // file. Only consulted when no built-in or external archiver matched.
    return packerPluginCanHandle(filePath);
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

    const bool preferExternalSevenZip =
        !detail::findSevenZipExecutable().isEmpty()
        && (isSevenZipVolumeFileName(absolutePath)
            || (!password.isEmpty() && (suffix == QStringLiteral("7z") || sevenZipMagic)));
    const bool zipVolume = isZipVolumeFileName(absolutePath);

    const bool builtIn = isBuiltInArchive(absolutePath);
    const std::optional<detail::ExternalArchiverDefinition> externalDefinition =
        builtIn ? std::nullopt : detail::findExternalArchiverDefinition(absolutePath);
    // WCX (packer plugin) fallback: only when the file is neither a built-in
    // format (by suffix or magic bytes) nor claimed by an external MultiArc
    // definition. Built-ins and external archivers keep precedence.
    const bool packerPlugin =
        !builtIn && !externalDefinition && sniffed.isEmpty() && packerPluginCanHandle(absolutePath);

    std::expected<detail::OpenedArchive, QString> opened;
    if (externalDefinition)
    {
        opened = detail::openExternalArchiverArchive(absolutePath, *externalDefinition);
    }
    else if (zipVolume && !password.isEmpty())
    {
        return std::unexpected(QStringLiteral("Password-protected multi-volume ZIP archives are not supported: %1")
                                   .arg(absolutePath));
    }
    else if (preferExternalSevenZip)
    {
        opened = detail::openSevenZipArchive(absolutePath, password);
    }
    else if (sniffed == QStringLiteral("libarchive"))
    {
        opened = detail::openLibarchiveArchive(absolutePath, password);
    }
    else if (sniffed == QStringLiteral("rar"))
    {
        opened = detail::openRarArchive(absolutePath, password);
    }
    else if (zipVolume)
    {
        opened = detail::openZipArchive(absolutePath);
    }
    else if (suffix == QStringLiteral("zip"))
    {
        opened = password.isEmpty() ? detail::openZipArchive(absolutePath)
                                    : detail::openLibarchiveArchive(absolutePath, password);
    }
    else if (suffix == QStringLiteral("tar"))
    {
        opened = detail::openTarArchive(absolutePath);
    }
    else if (suffix == QStringLiteral("gz") || suffix == QStringLiteral("tgz"))
    {
        opened = detail::openGzArchive(absolutePath);
    }
    else if (suffix == QStringLiteral("udf"))
    {
        opened = detail::openLibarchiveArchive(absolutePath, password);
    }
    else if (suffix == QStringLiteral("iso"))
    {
        opened = detail::openIsoArchive(absolutePath);
    }
    else if (suffix == QStringLiteral("cab"))
    {
        opened = detail::openCabArchive(absolutePath);
    }
    else if (suffix == QStringLiteral("rar"))
    {
        opened = detail::openRarArchive(absolutePath, password);
    }
    else if (packerPlugin)
    {
        opened = detail::openPackerPluginArchive(absolutePath, password);
    }
    else
    {
        opened = detail::openLibarchiveArchive(absolutePath, password);
    }
    if (!opened && suffix == QStringLiteral("iso")
        && !opened.error().startsWith(QStringLiteral("ISO limit:"))) {
        // UDF-only images carry no ISO9660 tree for the native reader;
        // libarchive probes them (ISO9660/UDF bridge) transparently. Pure
        // UDF images without a bridge are not supported by the vendored
        // libarchive and fail here with its explicit probe error. A native
        // limit error is final: retrying through libarchive would bypass it.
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
    impl->warnings = std::move(opened->warnings);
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

std::span<const ArchiveWarning> ArchiveProvider::warnings() const
{
    return std::span<const ArchiveWarning>(m_impl->warnings.data(), m_impl->warnings.size());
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
                child.isSymlink = entry.isSymlink;
                child.isHardlink = entry.isHardlink;
                child.symlinkTarget = entry.symlinkTarget;
                child.unixMode = entry.unixMode;
                child.compressionMethod = entry.compressionMethod;
                child.crc32 = entry.crc32;
            }
            indexByName.insert(childPath, static_cast<qsizetype>(result.size()));
            result.push_back(std::move(child));
        } else if (impliedDirectory) {
            ArchiveEntry& existing = result[static_cast<size_t>(it.value())];
            if (!existing.isDirectory) {
                existing.isDirectory = true;
                existing.size = 0;
                existing.modifiedTicks = 0;
                existing.isSymlink = false;
                existing.isHardlink = false;
                existing.symlinkTarget.clear();
            }
        }
    }

    std::sort(result.begin(), result.end(), detail::archiveEntryLess);
    return result;
}

std::expected<void, QString> ArchiveProvider::streamFile(const QString& innerPath,
                                                         const ArchiveChunkCallback& callback,
                                                         const CancelToken& cancel, std::uint64_t offset,
                                                         std::int64_t length, std::size_t chunkSizeBytes) const
{
    auto index = m_impl->resolveIndex(innerPath);
    if (!index) {
        return std::unexpected(index.error());
    }
    const ArchiveEntry& entry = m_impl->entries[*index];
    if (entry.isDirectory) {
        return std::unexpected(QStringLiteral("Entry is a directory, not a file: %1").arg(entry.path));
    }
    return m_impl->streamAt(*index, offset, length, chunkSizeBytes, callback, cancel);
}

std::expected<QByteArray, QString> ArchiveProvider::readRange(const QString& innerPath, std::uint64_t offset,
                                                              std::uint64_t length) const
{
    auto index = m_impl->resolveIndex(innerPath);
    if (!index) {
        return std::unexpected(index.error());
    }
    const ArchiveEntry& entry = m_impl->entries[*index];
    if (entry.isDirectory) {
        return std::unexpected(QStringLiteral("Entry is a directory, not a file: %1").arg(entry.path));
    }
    if (offset > entry.size && entry.size > 0) {
        // Some backends report size 0 for entries they cannot size at
        // listing time (FDI CAB); only trust a non-zero listed size here.
        return std::unexpected(QStringLiteral("Range offset %1 is past the end of entry %2 (%3 bytes)")
                                   .arg(offset)
                                   .arg(entry.path)
                                   .arg(entry.size));
    }
    QByteArray result;
    const auto streamed = streamFile(innerPath,
                                     [&result](const QByteArray& chunk) {
                                         result.append(chunk);
                                         return std::expected<void, QString>{};
                                     },
                                     {}, offset, static_cast<std::int64_t>(length));
    if (!streamed) {
        return std::unexpected(QStringLiteral("Cannot read %1: %2").arg(entry.path, streamed.error()));
    }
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
    QByteArray data;
    bool exceeded = false;
    const auto streamed = m_impl->streamAt(index, 0, -1, 64 * 1024,
                                           [&data, &exceeded, maxBytes](const QByteArray& chunk) -> std::expected<void, QString> {
                                               data.append(chunk);
                                               if (maxBytes >= 0 && data.size() > maxBytes) {
                                                   exceeded = true;
                                                   return std::unexpected(QStringLiteral("Entry exceeds size limit"));
                                               }
                                               return std::expected<void, QString>{};
                                           },
                                           {});
    if (!streamed) {
        if (exceeded) {
            return std::unexpected(QStringLiteral("Entry is too large to open in memory (limit %1): %2")
                                       .arg(static_cast<std::uint64_t>(maxBytes))
                                       .arg(entry.path));
        }
        return std::unexpected(QStringLiteral("Cannot read %1: %2").arg(entry.path, streamed.error()));
    }
    return data;
}

std::expected<ExtractReport, QString> ArchiveProvider::extractWithReport(const QString& innerPath,
                                                                         const QString& targetDirectory,
                                                                         const ExtractOptions& options) const
{
    ExtractReport report;
    report.warnings = m_impl->warnings;
    const CancelToken& cancel = options.cancel;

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

    auto journal = [&options](ExtractJournalEntry::Kind kind, const QString& path, const QString& backupPath = {},
                              bool isDirectory = false) {
        if (options.journal) {
            options.journal(ExtractJournalEntry{kind, path, backupPath, isDirectory});
        }
    };

    // Creates every missing ancestor of `destination` below the extraction
    // root, top-down, journaling each directory it actually creates. The root
    // itself is never journaled: it either existed or was created above.
    auto ensureParents = [&](const QString& destination) -> std::expected<void, QString> {
        QStringList missing;
        for (QString current = QDir::cleanPath(QFileInfo(destination).absolutePath());
             current.size() > target.size() && current.startsWith(targetPrefix, Qt::CaseInsensitive);
             current = QDir::cleanPath(QFileInfo(current).absolutePath())) {
            if (entryOccupiesPath(current)) {
                break; // it and everything above it already exist
            }
            missing.prepend(current);
        }
        for (const QString& directory : missing) {
            if (QDir().mkdir(directory)) {
                journal(ExtractJournalEntry::Kind::Created, directory, {}, true);
            } else if (!QFileInfo(directory).isDir()) {
                return std::unexpected(QStringLiteral("Cannot create directory: %1").arg(directory));
            }
        }
        return {};
    };

    QHash<QString, bool> verifiedSafeDirectories;

    struct DestinationPlan
    {
        QString path;
        QString backupPath; // non-empty when a pre-existing entry was moved aside
        bool backupIsDirectory = false;
        bool skip = false;
    };

    // Applies the conflict policy to `destination` and, for Overwrite, moves
    // the existing entry aside (journaled Replaced) before anything is
    // written. Directory-vs-directory always merges.
    auto planDestination = [&](const ArchiveEntry& entry, const QString& destination)
        -> std::expected<DestinationPlan, QString> {
        DestinationPlan plan;
        plan.path = destination;
        const QFileInfo existing(destination);
        if (!entryOccupiesPath(destination)) {
            return plan;
        }
        const bool destinationIsDirectory = existing.isDir() && !existing.isSymLink();
        if (entry.isDirectory && destinationIsDirectory) {
            return plan; // merge into the existing directory
        }
        ExtractConflictPolicy policy = options.conflictPolicy;
        if (options.resolveConflict) {
            ExtractConflict conflict;
            conflict.entryPath = entry.path;
            conflict.destination = destination;
            conflict.entryIsDirectory = entry.isDirectory;
            conflict.destinationIsDirectory = destinationIsDirectory;
            conflict.entryModifiedTicks = entry.modifiedTicks;
            conflict.destinationModifiedTicks = filetimeTicksFromQDateTime(existing.lastModified());
            policy = options.resolveConflict(conflict);
        }
        if (entry.isDirectory && policy == ExtractConflictPolicy::AutoRename) {
            // A directory cannot be renamed per entry without remapping its
            // whole subtree; replace the conflicting non-directory instead.
            policy = ExtractConflictPolicy::Overwrite;
        }
        switch (policy) {
        case ExtractConflictPolicy::Skip:
            ++report.entriesSkipped;
            plan.skip = true;
            return plan;
        case ExtractConflictPolicy::Refuse:
            return std::unexpected(QStringLiteral("Refusing to overwrite the existing entry %1 (archive entry: %2)")
                                       .arg(destination, entry.path));
        case ExtractConflictPolicy::AutoRename:
            plan.path = autoRenamedPath(destination);
            return plan;
        case ExtractConflictPolicy::Overwrite: {
            const QString backupPath = destination + QStringLiteral(".fcundo-") + uniqueSuffix();
            if (!moveEntryAside(destination, backupPath)) {
                return std::unexpected(QStringLiteral("Cannot move the existing entry aside: %1").arg(destination));
            }
            // A replaced directory may become a symlink later (or a file),
            // so ancestors checked before this point must be checked again.
            verifiedSafeDirectories.clear();
            plan.backupPath = backupPath;
            plan.backupIsDirectory = destinationIsDirectory;
            ++report.entriesReplaced;
            journal(ExtractJournalEntry::Kind::Replaced, destination, backupPath, destinationIsDirectory);
            return plan;
        }
        }
        return plan;
    };

    // Rolls a planned replacement back after a failed write: removes the
    // partial output and restores the backup. The Restored journal line is
    // only emitted when the backup really is back in place; otherwise the
    // Replaced record stays so Ctrl+Z can still restore it.
    auto rollbackPlan = [&](const DestinationPlan& plan) {
        if (plan.backupPath.isEmpty()) {
            return;
        }
        removeTreeQuietImpl(plan.path);
        if (restoreAside(plan.backupPath, plan.path, plan.backupIsDirectory)) {
            journal(ExtractJournalEntry::Kind::Restored, plan.path, plan.backupPath, plan.backupIsDirectory);
        }
    };

    // Pre-existing symlinks/junctions inside the target directory could
    // redirect an otherwise safe relative path outside `target` (writing
    // through a junction escapes the targetPrefix check, which only looks
    // at the string path). Every existing ancestor below the root is
    // verified once; missing levels are created later as real directories.
    auto traversesReparsePoint = [&](const QString& destination) -> bool {
        QStringList chain;
        for (QString current = QDir::cleanPath(QFileInfo(destination).absolutePath());
             current.size() > target.size() && current.startsWith(targetPrefix, Qt::CaseInsensitive)
             && !verifiedSafeDirectories.contains(current);
             current = QDir::cleanPath(QFileInfo(current).absolutePath())) {
            chain.prepend(current);
        }
        for (const QString& directory : chain) {
            if (verifiedSafeDirectories.contains(directory)) {
                continue;
            }
            const PathKind kind = classifyPath(directory);
            if (kind == PathKind::Reparse) {
                return true;
            }
            if (kind == PathKind::Regular) {
                verifiedSafeDirectories.insert(directory, true);
            }
        }
        return false;
    };

    auto destinationFor = [&](const QString& relativePath) -> std::expected<QString, QString> {
        if (!detail::isSafeRelativePath(relativePath)) {
            return std::unexpected(QStringLiteral("Refusing to extract unsafe path: %1").arg(relativePath));
        }
        const QString destination = QDir::cleanPath(target + u'/' + relativePath);
        if (!destination.startsWith(targetPrefix, Qt::CaseInsensitive)) {
            return std::unexpected(QStringLiteral("Refusing to write outside target directory: %1").arg(relativePath));
        }
        if (traversesReparsePoint(destination)) {
            return std::unexpected(
                QStringLiteral("Refusing to extract through a symbolic link or junction inside the target "
                               "directory: %1")
                    .arg(relativePath));
        }
        return destination;
    };

    struct Job
    {
        size_t index;
        QString relativePath;
    };
    std::vector<Job> jobs;
    if (path.isEmpty()) {
        for (size_t i = 0; i < m_impl->entries.size(); ++i) {
            jobs.push_back({i, m_impl->entries[i].path});
        }
    } else {
        const auto it = m_impl->indexByPath.constFind(path);
        const bool found = it != m_impl->indexByPath.cend();
        const bool childrenExist = hasChildEntries(m_impl->entries, path);
        if (!found && !childrenExist) {
            return std::unexpected(QStringLiteral("Entry not found in archive: %1").arg(path));
        }
        if (found && !childrenExist && !m_impl->entries[static_cast<size_t>(it.value())].isDirectory) {
            const ArchiveEntry& selected = m_impl->entries[static_cast<size_t>(it.value())];
            jobs.push_back({static_cast<size_t>(it.value()), QFileInfo(selected.path).fileName()});
        } else {
            const QString subtreePrefix = path + u'/';
            for (size_t i = 0; i < m_impl->entries.size(); ++i) {
                const ArchiveEntry& entry = m_impl->entries[i];
                if (entry.path != path && !entry.path.startsWith(subtreePrefix)) {
                    continue;
                }
                if (entry.path == path && !entry.isDirectory && childrenExist) {
                    continue; // an implicit directory wins over a conflicting file record
                }
                jobs.push_back({i, entry.path});
            }
        }
    }

    std::uint64_t bytesTotal = 0;
    for (const Job& job : jobs) {
        const ArchiveEntry& entry = m_impl->entries[job.index];
        if (!entry.isDirectory) {
            bytesTotal += entry.size;
        }
    }
    std::uint64_t bytesDone = 0;
    auto emitProgress = [&](const QString& currentPath, bool finished) {
        if (options.progress) {
            ArchiveProgress progress;
            progress.currentPath = currentPath;
            progress.bytesDone = bytesDone;
            progress.bytesTotal = bytesTotal;
            progress.entriesDone = report.filesExtracted + report.directoriesCreated + report.symlinksCreated +
                                   report.hardlinksCreated + report.entriesSkipped +
                                   static_cast<std::uint64_t>(report.skippedPaths.size());
            progress.entriesTotal = static_cast<std::uint64_t>(jobs.size());
            progress.finished = finished;
            options.progress(progress);
        }
    };

    struct PendingDirectoryTimes
    {
        QString path;
        std::int64_t modifiedTicks = 0;
        std::uint32_t unixMode = 0;
    };
    std::vector<PendingDirectoryTimes> pendingDirectoryTimes;

    auto applyEntryAttributes = [&](const QString& destination, const ArchiveEntry& entry, bool isDirectory) {
        if (options.preserveTimestamps && entry.modifiedTicks > 0) {
#ifdef _WIN32
            if (!applyFileTimesWin(destination, entry.modifiedTicks)) {
                report.warnings.push_back({entry.path,
                                           QStringLiteral("Cannot restore modification time on %1").arg(destination)});
            }
#endif
        }
        if (options.preserveAttributes && entry.unixMode != 0 && !isDirectory) {
            const bool readonly = (entry.unixMode & 0222U) == 0;
#ifdef _WIN32
            applyReadonlyWin(destination, readonly);
#endif
        }
    };

    // Streams one regular-file (or hard-link content) entry to destination.
    // The caller has already planned the destination (conflict policy and
    // parent directories), so nothing pre-existing is removed here.
    // Returns the number of bytes written; removes the partial file on error.
    auto writeEntryToFile = [&](size_t streamIndex, const ArchiveEntry& metaEntry, const QString& destination,
                                const QString& progressPath) -> std::expected<std::uint64_t, QString> {
        const QString parent = QFileInfo(destination).absolutePath();
        if (!parent.isEmpty() && !QDir().mkpath(parent)) {
            return std::unexpected(QStringLiteral("Cannot create directory: %1").arg(parent));
        }
        QFile file(toWin32Path(destination));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            clearReadonlyWin(destination);
            file.close();
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                return std::unexpected(
                    QStringLiteral("Cannot create file %1: %2").arg(destination, file.errorString()));
            }
        }
        std::uint64_t written = 0;
        const std::uint64_t doneBefore = bytesDone;
        const ArchiveChunkCallback sink = [&](const QByteArray& chunk) -> std::expected<void, QString> {
            if (cancel.isCancelled()) {
                return std::unexpected(QStringLiteral("Extraction cancelled"));
            }
            if (file.write(chunk) != chunk.size()) {
                return std::unexpected(QStringLiteral("Failed to write file %1: %2").arg(destination, file.errorString()));
            }
            written += static_cast<std::uint64_t>(chunk.size());
            bytesDone = doneBefore + written;
            emitProgress(progressPath, false);
            return {};
        };
        const auto streamed = m_impl->streamAt(streamIndex, 0, -1, detail::sanitizeChunkSize(options.chunkSizeBytes),
                                               sink, cancel);
        if (!file.flush()) {
            const QString error = QStringLiteral("Failed to flush file %1: %2").arg(destination, file.errorString());
            file.close();
            removeTreeQuietImpl(destination);
            return std::unexpected(error);
        }
        file.close();
        if (!streamed) {
            removeTreeQuietImpl(destination);
            return std::unexpected(streamed.error());
        }
        bytesDone = doneBefore + written;
        applyEntryAttributes(destination, metaEntry, false);
        return written;
    };

    for (const Job& job : jobs) {
        if (cancel.isCancelled()) {
            return std::unexpected(QStringLiteral("Extraction cancelled"));
        }
        const ArchiveEntry& entry = m_impl->entries[job.index];
        const auto destination = destinationFor(job.relativePath);
        if (!destination) {
            report.warnings.push_back({entry.path, destination.error()});
            report.skippedPaths.append(entry.path);
            continue;
        }
        emitProgress(entry.path, false);

        if (entry.isDirectory) {
            auto planned = planDestination(entry, *destination);
            if (!planned) {
                return std::unexpected(planned.error());
            }
            if (planned->skip) {
                continue;
            }
            const bool existedBefore = entryOccupiesPath(planned->path);
            if (auto parents = ensureParents(planned->path); !parents) {
                rollbackPlan(*planned);
                report.warnings.push_back({entry.path, parents.error()});
                report.skippedPaths.append(entry.path);
                continue;
            }
            if (!QDir().mkpath(planned->path)) {
                rollbackPlan(*planned);
                report.warnings.push_back(
                    {entry.path, QStringLiteral("Cannot create directory: %1").arg(planned->path)});
                report.skippedPaths.append(entry.path);
                continue;
            }
            // Merged/pre-existing directories are neither counted nor
            // journaled: only paths that did not exist before are Created.
            if (!existedBefore && planned->backupPath.isEmpty()) {
                ++report.directoriesCreated;
                journal(ExtractJournalEntry::Kind::Created, planned->path, {}, true);
            }
            if (entry.modifiedTicks > 0 || entry.unixMode != 0) {
                pendingDirectoryTimes.push_back({planned->path, entry.modifiedTicks, entry.unixMode});
            }
            continue;
        }

        if (entry.isSymlink) {
            QString targetText = entry.symlinkTarget;
            if (targetText.isEmpty() && !m_impl->locations[job.index].symlinkTarget.isEmpty()) {
                targetText = QString::fromUtf8(m_impl->locations[job.index].symlinkTarget);
            }
            if (targetText.isEmpty()) {
                QByteArray collected;
                bool tooLong = false;
                const auto streamed = m_impl->streamAt(job.index, 0, -1, 4096,
                                                       [&collected, &tooLong](const QByteArray& chunk) -> std::expected<void, QString> {
                                                           collected.append(chunk);
                                                           if (collected.size() > 1024 * 1024) {
                                                               tooLong = true;
                                                               return std::unexpected(QStringLiteral("link target too long"));
                                                           }
                                                           return std::expected<void, QString>{};
                                                       },
                                                       cancel);
                if (!streamed || tooLong) {
                    report.warnings.push_back({entry.path,
                                               QStringLiteral("Cannot read symbolic link target: %1")
                                                   .arg(streamed ? QStringLiteral("target exceeds 1 MiB") : streamed.error())});
                    report.skippedPaths.append(entry.path);
                    continue;
                }
                targetText = QString::fromUtf8(collected);
            }
            if (targetText.isEmpty()) {
                report.warnings.push_back({entry.path, QStringLiteral("Symbolic link has an empty target")});
                report.skippedPaths.append(entry.path);
                continue;
            }
            if (!options.createSymlinks) {
                report.warnings.push_back({entry.path,
                                           QStringLiteral("Symbolic link to '%1' not created (creation disabled)")
                                               .arg(targetText)});
                report.skippedPaths.append(entry.path);
                bytesDone += entry.size;
                continue;
            }
            // A link target is attacker-controlled archive data. Resolve it
            // the way Windows will (relative to the link's directory) and
            // refuse anything that leaves the extraction directory: a link
            // to the Startup folder followed by writes through it would
            // otherwise persist code outside the destination.
            {
                const QString linkParent = QFileInfo(*destination).absolutePath();
                const QString resolvedTarget =
                    QDir::isAbsolutePath(targetText)
                        ? QDir::cleanPath(targetText)
                        : QDir::cleanPath(linkParent + u'/' + targetText);
                if (!fc::isPathInsideOrEqual(resolvedTarget, target)) {
                    report.warnings.push_back(
                        {entry.path,
                         QStringLiteral("Refusing to create symbolic link '%1' outside the target directory (resolves to %2)")
                             .arg(targetText, resolvedTarget)});
                    report.skippedPaths.append(entry.path);
                    bytesDone += entry.size;
                    continue;
                }
            }
            auto planned = planDestination(entry, *destination);
            if (!planned) {
                return std::unexpected(planned.error());
            }
            if (planned->skip) {
                bytesDone += entry.size;
                continue;
            }
            if (auto parents = ensureParents(planned->path); !parents) {
                rollbackPlan(*planned);
                report.warnings.push_back({entry.path, parents.error()});
                report.skippedPaths.append(entry.path);
                bytesDone += entry.size;
                continue;
            }
            bool targetIsDirectory = targetText.endsWith(u'/') || targetText.endsWith(u'\\');
            if (!targetIsDirectory) {
                QString resolved = targetText;
                resolved.replace(u'\\', u'/');
                QString resolvedPath;
                if (resolved.startsWith(u'/')) {
                    resolvedPath = resolved.mid(1);
                } else {
                    const QString parentPath = QFileInfo(entry.path).absolutePath();
                    resolvedPath = parentPath == QStringLiteral(".")
                                       ? resolved
                                       : QDir::cleanPath(parentPath + u'/' + resolved);
                }
                const auto targetIt = m_impl->indexByPath.constFind(resolvedPath);
                if (targetIt != m_impl->indexByPath.cend() &&
                    m_impl->entries[static_cast<size_t>(targetIt.value())].isDirectory) {
                    targetIsDirectory = true;
                }
            }
            bool created = false;
            QString linkError = QStringLiteral("symbolic links are not supported on this platform");
#ifdef _WIN32
            {
                const std::wstring targetWide = targetText.toStdWString();
                const std::wstring destinationWide = toWin32Path(planned->path).toStdWString();
                const DWORD flags = targetIsDirectory ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0;
                if (CreateSymbolicLinkW(destinationWide.c_str(), targetWide.c_str(), flags) != FALSE) {
                    created = true;
                } else {
                    linkError = QStringLiteral("Cannot create symbolic link %1 -> %2: %3")
                                    .arg(planned->path, targetText, win32ErrorString(GetLastError()));
                }
            }
#endif
            if (!created) {
                rollbackPlan(*planned);
                report.warnings.push_back({entry.path, linkError});
                report.skippedPaths.append(entry.path);
                bytesDone += entry.size;
                continue;
            }
            if (planned->backupPath.isEmpty()) {
                journal(ExtractJournalEntry::Kind::Created, planned->path, {}, false);
            }
            // The new link may become an ancestor of a later entry.
            verifiedSafeDirectories.clear();
            ++report.symlinksCreated;
            bytesDone += entry.size;
            continue;
        }

        if (entry.isHardlink) {
            const std::optional<QString> targetNormalized = detail::normalizeArchivePath(entry.symlinkTarget);
            auto planned = planDestination(entry, *destination);
            if (!planned) {
                return std::unexpected(planned.error());
            }
            if (planned->skip) {
                bytesDone += entry.size;
                continue;
            }
            if (auto parents = ensureParents(planned->path); !parents) {
                rollbackPlan(*planned);
                report.warnings.push_back({entry.path, parents.error()});
                report.skippedPaths.append(entry.path);
                continue;
            }
            bool linked = false;
#ifdef _WIN32
            if (targetNormalized && job.relativePath == entry.path) {
                const QString existingPath = QDir::cleanPath(target + u'/' + *targetNormalized);
                const QFileInfo existingInfo(existingPath);
                if (existingInfo.isFile() && !existingInfo.isSymLink() && !traversesReparsePoint(existingPath)) {
                    const std::wstring destWide = toWin32Path(planned->path).toStdWString();
                    const std::wstring existingWide = toWin32Path(existingPath).toStdWString();
                    linked = CreateHardLinkW(destWide.c_str(), existingWide.c_str(), nullptr) != FALSE;
                }
            }
#endif
            if (linked) {
                ++report.hardlinksCreated;
                const ArchiveEntry* meta = &entry;
                if (targetNormalized) {
                    const auto targetIt = m_impl->indexByPath.constFind(*targetNormalized);
                    if (targetIt != m_impl->indexByPath.cend()) {
                        meta = &m_impl->entries[static_cast<size_t>(targetIt.value())];
                    }
                }
                applyEntryAttributes(planned->path, *meta, false);
                if (planned->backupPath.isEmpty()) {
                    journal(ExtractJournalEntry::Kind::Created, planned->path, {}, false);
                }
                bytesDone += entry.size;
                continue;
            }
            // Fall back to copying the linked entry's content as a regular
            // file (content-correct) when no hard link can be made.
            auto written = writeEntryToFile(job.index, entry, planned->path, entry.path);
            if (!written) {
                rollbackPlan(*planned);
                if (cancel.isCancelled()) {
                    return std::unexpected(QStringLiteral("Extraction cancelled"));
                }
                return std::unexpected(written.error());
            }
            if (planned->backupPath.isEmpty()) {
                journal(ExtractJournalEntry::Kind::Created, planned->path, {}, false);
            }
            report.bytesWritten += *written;
            ++report.filesExtracted;
            continue;
        }

        auto planned = planDestination(entry, *destination);
        if (!planned) {
            return std::unexpected(planned.error());
        }
        if (planned->skip) {
            bytesDone += entry.size;
            continue;
        }
        if (auto parents = ensureParents(planned->path); !parents) {
            rollbackPlan(*planned);
            report.warnings.push_back({entry.path, parents.error()});
            report.skippedPaths.append(entry.path);
            continue;
        }
        auto written = writeEntryToFile(job.index, entry, planned->path, entry.path);
        if (!written) {
            rollbackPlan(*planned);
            if (cancel.isCancelled()) {
                return std::unexpected(QStringLiteral("Extraction cancelled"));
            }
            return std::unexpected(written.error());
        }
        if (planned->backupPath.isEmpty()) {
            journal(ExtractJournalEntry::Kind::Created, planned->path, {}, false);
        }
        report.bytesWritten += *written;
        ++report.filesExtracted;
    }

    // Directory timestamps last: creating children changes a directory's
    // mtime after the directory record itself was written.
    if (options.preserveTimestamps || options.preserveAttributes) {
        for (auto it = pendingDirectoryTimes.rbegin(); it != pendingDirectoryTimes.rend(); ++it) {
            if (options.preserveTimestamps && it->modifiedTicks > 0) {
#ifdef _WIN32
                if (!applyFileTimesWin(it->path, it->modifiedTicks)) {
                    report.warnings.push_back(
                        {it->path, QStringLiteral("Cannot restore modification time on %1").arg(it->path)});
                }
#endif
            }
            if (options.preserveAttributes && it->unixMode != 0) {
#ifdef _WIN32
                applyReadonlyWin(it->path, (it->unixMode & 0222U) == 0);
#endif
            }
        }
    }

    emitProgress(QString{}, true);
    return report;
}

std::expected<void, QString> ArchiveProvider::extract(const QString& innerPath, const QString& targetDirectory,
                                                      const CancelToken& cancel) const
{
    ExtractOptions options;
    options.cancel = cancel;
    auto result = extractWithReport(innerPath, targetDirectory, options);
    if (!result) {
        return std::unexpected(result.error());
    }
    return {};
}

ArchiveInfo ArchiveProvider::info() const
{
    ArchiveInfo info;
    const QString suffix = QFileInfo(m_impl->archivePath).suffix().toLower();

    const std::vector<QString> zipVolumes = detail::resolveZipVolumePaths(m_impl->archivePath);
    if (zipVolumes.size() > 1) {
        info.isMultiVolume = true;
        for (const QString& volume : zipVolumes) {
            info.volumePaths.append(volume);
        }
    } else if (isSevenZipVolumeFileName(m_impl->archivePath)) {
        info.isMultiVolume = true;
        const QFileInfo archiveInfo(m_impl->archivePath);
        const QString directory = archiveInfo.absolutePath();
        const QString baseName = archiveInfo.fileName();
        const qsizetype marker = baseName.lastIndexOf(QStringLiteral(".7z."), Qt::CaseInsensitive);
        if (marker > 0) {
            const QString stem = baseName.left(marker);
            static const QRegularExpression volumePattern(QStringLiteral(R"(\.7z\.\d{3}$)"),
                                                          QRegularExpression::CaseInsensitiveOption);
            QStringList volumes;
            for (const QFileInfo& candidate : QDir(directory).entryInfoList(QDir::Files)) {
                if (candidate.fileName().startsWith(stem, Qt::CaseInsensitive) &&
                    volumePattern.match(candidate.fileName()).hasMatch()) {
                    volumes.append(candidate.absoluteFilePath());
                }
            }
            volumes.sort(Qt::CaseInsensitive);
            info.volumePaths = volumes;
            if (volumes.size() <= 1) {
                info.isMultiVolume = false;
                info.volumePaths.clear();
            }
        }
    }

    if (suffix == QStringLiteral("zip") || isZipVolumeFileName(m_impl->archivePath) || !zipVolumes.empty()) {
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
    return verify(ArchiveProgressCallback{}, cancel);
}

std::expected<void, QString> ArchiveProvider::verify(const ArchiveProgressCallback& progress,
                                                     const CancelToken& cancel) const
{
    std::uint64_t bytesTotal = 0;
    std::uint64_t entriesTotal = 0;
    for (const ArchiveEntry& entry : m_impl->entries) {
        if (!entry.isDirectory) {
            bytesTotal += entry.size;
            ++entriesTotal;
        }
    }
    std::uint64_t bytesDone = 0;
    std::uint64_t entriesDone = 0;
    auto emitProgress = [&](const QString& currentPath, bool finished) {
        if (progress) {
            ArchiveProgress snapshot;
            snapshot.currentPath = currentPath;
            snapshot.bytesDone = bytesDone;
            snapshot.bytesTotal = bytesTotal;
            snapshot.entriesDone = entriesDone;
            snapshot.entriesTotal = entriesTotal;
            snapshot.finished = finished;
            progress(snapshot);
        }
    };

    for (size_t index = 0; index < m_impl->entries.size(); ++index) {
        const ArchiveEntry& entry = m_impl->entries[index];
        if (entry.isDirectory) {
            continue;
        }
        if (cancel.isCancelled()) {
            return std::unexpected(QStringLiteral("Verification cancelled"));
        }
        const std::uint64_t doneBefore = bytesDone;
        std::uint64_t streamedBytes = 0;
        const ArchiveChunkCallback sink = [&](const QByteArray& chunk) -> std::expected<void, QString> {
            if (cancel.isCancelled()) {
                return std::unexpected(QStringLiteral("Verification cancelled"));
            }
            streamedBytes += static_cast<std::uint64_t>(chunk.size());
            bytesDone = doneBefore + streamedBytes;
            emitProgress(entry.path, false);
            return std::expected<void, QString>{};
        };
        const auto streamed = m_impl->streamAt(index, 0, -1, 64 * 1024, sink, cancel);
        if (!streamed) {
            if (cancel.isCancelled()) {
                return std::unexpected(QStringLiteral("Verification cancelled"));
            }
            return std::unexpected(QStringLiteral("Entry '%1': %2").arg(entry.path, streamed.error()));
        }
        bytesDone = doneBefore + streamedBytes;
        ++entriesDone;
        emitProgress(entry.path, false);
    }
    emitProgress(QString{}, true);
    return {};
}

namespace {

// "archives/*" packer settings consumed by the creation path (the keys mapped
// from Total Commander's [Packer] section). Read on every call so a changed
// setting applies without a restart.
constexpr char zipCompressionLevelSettingsKey[] = "archives/zipCompressionLevel";
constexpr char verifyAfterCreateSettingsKey[] = "archives/verifyAfterCreate";

// Compression level actually handed to the ZIP writers: an explicit choice
// (0 = store, 1..9) wins; the "default" sentinel (-1, also used by the
// rewrite/repack paths) maps to the configured level, clamped to the range
// miniz and libarchive accept.
int effectiveZipCompressionLevel(int requestedLevel)
{
    if (requestedLevel >= 0)
    {
        return requestedLevel;
    }
    bool ok = false;
    const int configured =
        Settings::instance().value(QString::fromLatin1(zipCompressionLevelSettingsKey), 6).toInt(&ok);
    return std::clamp(ok ? configured : 6, 0, 9);
}

// Re-opens a freshly written archive and streams every entry through the
// backend once, which validates the CRCs/checksums the format provides.
// Multi-volume 7z creation writes "<name>.001", ... instead of <name>.
std::expected<void, QString> verifyCreatedArchive(const QString& archivePath, const QString& password)
{
    QString openPath = archivePath;
    if (!QFileInfo::exists(openPath))
    {
        const QString firstVolume = archivePath + QStringLiteral(".001");
        if (QFileInfo::exists(firstVolume))
        {
            openPath = firstVolume;
        }
    }
    const std::expected<std::shared_ptr<ArchiveProvider>, QString> opened =
        ArchiveProvider::open(openPath, password);
    if (!opened)
    {
        return std::unexpected(
            QStringLiteral("Archive was created but cannot be reopened for verification: %1").arg(opened.error()));
    }
    if (const std::expected<void, QString> verified = (*opened)->verify(); !verified)
    {
        return std::unexpected(QStringLiteral("Archive verification failed: %1").arg(verified.error()));
    }
    return {};
}

// Tail shared by every creation path: verifies only when the setting is on.
std::expected<void, QString> verifyCreatedArchiveIfRequested(const QString& archivePath, const QString& password)
{
    if (!Settings::instance().value(QString::fromLatin1(verifyAfterCreateSettingsKey), false).toBool())
    {
        return {};
    }
    return verifyCreatedArchive(archivePath, password);
}

// Sibling temporary path for an archive that is not published yet: the
// ".fctmp-<uuid>" marker is inserted before the extension, so the extension
// (including multi-part suffixes such as ".tar.gz") stays last. Format
// selection depends on it: 7z.exe, external archivers and packer plugins all
// resolve the format/plugin from the suffix.
QString temporaryArchivePath(const QString& archivePath)
{
    const QFileInfo info(archivePath);
    const QString fileName = info.fileName();
    const QString completeSuffix = info.completeSuffix();
    const QString marker = QStringLiteral(".fctmp-") + uniqueSuffix();
    if (completeSuffix.isEmpty()) {
        return archivePath + marker;
    }
    const QString suffixWithDot = u'.' + completeSuffix;
    if (fileName.size() <= suffixWithDot.size() || !archivePath.endsWith(suffixWithDot)) {
        return archivePath + marker;
    }
    return archivePath.left(archivePath.size() - suffixWithDot.size()) + marker + suffixWithDot;
}

// Deletes a (possibly multi-volume) archive output: the path itself and
// "<path>.001", "<path>.002", ... Missing files are ignored; real failures
// are logged (best effort cleanup never masks the original error).
void removeArchiveFileQuiet(const QString& path)
{
    auto removeOne = [](const QString& filePath) {
#ifdef _WIN32
        if (DeleteFileW(toWin32Path(filePath).toStdWString().c_str()) == FALSE) {
            const DWORD error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
                qWarning().noquote() << "createArchive: cannot remove temporary file" << filePath << ":"
                                     << win32ErrorString(error);
            }
        }
#else
        if (classifyPath(filePath) != PathKind::Missing && !QFile::remove(toWin32Path(filePath))) {
            qWarning().noquote() << "createArchive: cannot remove temporary file" << filePath;
        }
#endif
    };
    removeOne(path);
    for (int index = 1; index < 10000; ++index) {
        const QString volume = path + QStringLiteral(".%1").arg(index, 3, 10, QLatin1Char('0'));
        if (classifyPath(volume) == PathKind::Missing) {
            break;
        }
        removeOne(volume);
    }
}

// Publishes a freshly written archive (single file or multi-volume set) from
// its sibling temp path to archivePath. archivePath was checked absent before
// creation; REPLACE_EXISTING also keeps this safe for the not-yet-existing
// staging paths rewriteArchive()/repackArchiveEntry() pass.
std::expected<void, QString> publishCreatedArchive(const QString& tempPath, const QString& archivePath)
{
    // Captures the Win32 error immediately after MoveFileExW fails: any
    // allocation in between could overwrite GetLastError().
    auto moveOne = [](const QString& source, const QString& target, QString& errorOut) -> bool {
#ifdef _WIN32
        if (MoveFileExW(toWin32Path(source).toStdWString().c_str(), toWin32Path(target).toStdWString().c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
            != FALSE) {
            return true;
        }
        errorOut = lastWin32ErrorString();
        return false;
#else
        if (QFile::rename(toWin32Path(source), toWin32Path(target))) {
            return true;
        }
        errorOut = QStringLiteral("rename failed");
        return false;
#endif
    };
    if (classifyPath(tempPath) != PathKind::Missing) {
        QString error;
        if (!moveOne(tempPath, archivePath, error)) {
            return std::unexpected(QStringLiteral("Cannot publish created archive %1: %2").arg(archivePath, error));
        }
        return {};
    }
    // Multi-volume output: "<temp>.001", ... -> "<archive>.001", ...
    QStringList published;
    for (int index = 1; index < 10000; ++index) {
        const QString suffix = QStringLiteral(".%1").arg(index, 3, 10, QLatin1Char('0'));
        const QString source = tempPath + suffix;
        if (classifyPath(source) == PathKind::Missing) {
            break;
        }
        const QString target = archivePath + suffix;
        QString error;
        if (!moveOne(source, target, error)) {
            for (const QString& done : published) {
                removeArchiveFileQuiet(done);
            }
            return std::unexpected(
                QStringLiteral("Cannot publish created archive volume %1: %2").arg(target, error));
        }
        published.append(target);
    }
    if (published.isEmpty()) {
        return std::unexpected(QStringLiteral("Archive creation produced no output file: %1").arg(archivePath));
    }
    return {};
}

// Writes a new archive into tempArchivePath through `create`, verifies it
// there (the temp name keeps the original extension, so the provider still
// recognises the format) and publishes it at archivePath only after
// everything succeeded. On any failure the temp output is removed and
// archivePath is never created.
std::expected<void, QString> createArchiveViaTemp(
    const QString& archivePath, const QString& tempArchivePath,
    const std::function<std::expected<void, QString>(const QString&)>& create, const QString& password)
{
    // Failures inside the backend name the temp path; surface the user's
    // target path instead so errors never leak the internal staging name.
    auto userFacing = [&archivePath, &tempArchivePath](const QString& error) {
        QString message = error;
        message.replace(tempArchivePath, archivePath);
        return message;
    };
    const std::expected<void, QString> created = create(tempArchivePath);
    if (!created) {
        removeArchiveFileQuiet(tempArchivePath);
        return std::unexpected(userFacing(created.error()));
    }
    if (const std::expected<void, QString> verified = verifyCreatedArchiveIfRequested(tempArchivePath, password);
        !verified) {
        removeArchiveFileQuiet(tempArchivePath);
        return std::unexpected(userFacing(verified.error()));
    }
    const std::expected<void, QString> published = publishCreatedArchive(tempArchivePath, archivePath);
    if (!published) {
        removeArchiveFileQuiet(tempArchivePath);
        return published;
    }
    return {};
}

// Splits an absolute path into (root, segments): "C:/a/b" -> ("C:", {a,b}),
// "//server/share/a" -> ("//server/share", {a}), "/a" -> ("/", {a}).
std::pair<QString, QStringList> splitAbsolutePath(const QString& rawPath)
{
    const QString path = QDir::cleanPath(QDir::fromNativeSeparators(rawPath));
    if (path.startsWith(QStringLiteral("//")))
    {
        const QStringList parts = path.mid(2).split(u'/', Qt::SkipEmptyParts);
        if (parts.size() >= 2)
        {
            QStringList rest;
            for (qsizetype i = 2; i < parts.size(); ++i)
            {
                rest.append(parts.at(i));
            }
            return {QStringLiteral("//") + parts.at(0) + u'/' + parts.at(1), rest};
        }
    }
    if (path.size() >= 2 && path.at(1) == u':')
    {
        return {path.left(2).toUpper(), path.mid(2).split(u'/', Qt::SkipEmptyParts)};
    }
    if (path.startsWith(u'/'))
    {
        return {QStringLiteral("/"), path.mid(1).split(u'/', Qt::SkipEmptyParts)};
    }
    return {QString(), path.split(u'/', Qt::SkipEmptyParts)};
}

QString joinRootAndSegments(const QString& root, const QStringList& segments)
{
    if (segments.isEmpty())
    {
        if (root.isEmpty() || root.endsWith(u'/'))
        {
            return root;
        }
        return root + u'/';
    }
    QString result = root;
    for (const QString& segment : segments)
    {
        if (!result.isEmpty() && !result.endsWith(u'/'))
        {
            result += u'/';
        }
        result += segment;
    }
    return result;
}

// Mirrors the packer-plugin branch of open(): a file is served by a WCX
// plugin only when it is neither a built-in format nor claimed by an
// external archiver and does not carry a known archive magic signature.
bool isPackerPluginArchivePath(const QString& absoluteArchivePath)
{
    if (isBuiltInArchive(absoluteArchivePath))
    {
        return false;
    }
    if (detail::findExternalArchiverDefinition(absoluteArchivePath).has_value())
    {
        return false;
    }
    {
        QFile probe(toWin32Path(absoluteArchivePath));
        if (probe.open(QIODevice::ReadOnly))
        {
            const QByteArray head = probe.read(8);
            if (head.startsWith(QByteArray("\x37\x7A\xBC\xAF\x27\x1C", 6))
                || head.startsWith(QByteArray("\xFD" "7zXZ" "\x00", 6)) || head.startsWith(QByteArrayLiteral("BZh"))
                || head.startsWith(QByteArrayLiteral("Rar!")))
            {
                return false;
            }
        }
    }
    return packerPluginCanHandle(absoluteArchivePath);
}

std::expected<void, QString> createArchiveViaWcx(const QString& archivePath, const QStringList& sourcePaths,
                                                 const CreateArchiveOptions& options, const QString& pluginName)
{
    if (!hasPackerPluginHooks())
    {
        return std::unexpected(QStringLiteral("WCX packer plugin bridge is not available"));
    }
    if (!packerPluginCanPackNew(archivePath, pluginName))
    {
        if (!pluginName.trimmed().isEmpty())
        {
            return std::unexpected(
                QStringLiteral("WCX plugin '%1' is not loaded or does not support creating archives (PK_CAPS_NEW): %2")
                    .arg(pluginName, archivePath));
        }
        return std::unexpected(
            QStringLiteral("No WCX packer plugin supporting archive creation (PK_CAPS_NEW) handles: %1")
                .arg(archivePath));
    }
    if (!options.password.isEmpty())
    {
        return std::unexpected(
            QStringLiteral("Password-protected WCX archive creation is not supported: %1").arg(archivePath));
    }
    if (sourcePaths.isEmpty())
    {
        return std::unexpected(QStringLiteral("No source files to pack into: %1").arg(archivePath));
    }

    QStringList absoluteSources;
    absoluteSources.reserve(sourcePaths.size());
    bool hasDirectorySource = false;
    for (const QString& source : sourcePaths)
    {
        if (source.trimmed().isEmpty())
        {
            return std::unexpected(QStringLiteral("Source path is empty"));
        }
        const QFileInfo info(source);
        if (!info.exists())
        {
            return std::unexpected(QStringLiteral("Source does not exist: %1").arg(source));
        }
        if (info.isDir())
        {
            hasDirectorySource = true;
        }
        absoluteSources.append(QDir::cleanPath(info.absoluteFilePath()));
    }
    if (!options.recursive && hasDirectorySource)
    {
        return std::unexpected(
            QStringLiteral("WCX plugins cannot pack directories without recursion: %1").arg(archivePath));
    }

    QString commonRoot;
    QStringList commonSegments;
    bool firstPath = true;
    for (const QString& absoluteSource : absoluteSources)
    {
        const std::pair<QString, QStringList> split = splitAbsolutePath(QFileInfo(absoluteSource).absolutePath());
        if (firstPath)
        {
            commonRoot = split.first;
            commonSegments = split.second;
            firstPath = false;
            continue;
        }
        if (split.first.compare(commonRoot, Qt::CaseInsensitive) != 0)
        {
            return std::unexpected(
                QStringLiteral("Sources on different drives/roots cannot be packed into one WCX archive: %1")
                    .arg(archivePath));
        }
        qsizetype commonCount = 0;
        const qsizetype limit = qMin(commonSegments.size(), split.second.size());
        while (commonCount < limit
               && commonSegments.at(commonCount).compare(split.second.at(commonCount), Qt::CaseInsensitive) == 0)
        {
            ++commonCount;
        }
        commonSegments = commonSegments.mid(0, commonCount);
    }
    const QString srcPath = joinRootAndSegments(commonRoot, commonSegments);
    if (srcPath.isEmpty())
    {
        return std::unexpected(
            QStringLiteral("Cannot determine a source directory for WCX packing: %1").arg(archivePath));
    }

    const QDir sourceRoot(srcPath);
    QStringList addList;
    addList.reserve(absoluteSources.size());
    for (const QString& absoluteSource : absoluteSources)
    {
        const QString relative = QDir::fromNativeSeparators(sourceRoot.relativeFilePath(absoluteSource));
        if (relative.isEmpty() || relative == QStringLiteral(".") || relative == QStringLiteral("..")
            || relative.startsWith(QStringLiteral("../")))
        {
            return std::unexpected(
                QStringLiteral("Cannot compute the archive-relative path for: %1").arg(absoluteSource));
        }
        addList.append(relative);
    }

    const std::expected<void, QString> packed = packerPluginPackFiles(
        archivePath, pluginName, QString{}, srcPath, addList, PackerPluginPackSavePaths);
    if (!packed)
    {
        // createArchive() checked the target did not exist before packing;
        // remove any partial file the plugin may have left behind.
        removeArchiveFileQuiet(archivePath);
        return packed;
    }
    if (classifyPath(archivePath) == PathKind::Missing)
    {
        return std::unexpected(QStringLiteral("WCX plugin did not create the archive: %1").arg(archivePath));
    }
    // Verification and publication happen in createArchive() on the staged
    // temp output; this function only produces the archive file.
    return {};
}

std::expected<void, QString> deleteEntriesViaWcx(const QString& absoluteArchivePath, const QStringList& innerPaths,
                                                 const CancelToken& cancel, const ArchiveProgressCallback& progress)
{
    if (cancel.isCancelled())
    {
        return std::unexpected(QStringLiteral("Operation cancelled"));
    }
    if (!packerPluginCanDelete(absoluteArchivePath))
    {
        return std::unexpected(
            QStringLiteral("The WCX plugin handling '%1' does not support deleting entries (PK_CAPS_DELETE)")
                .arg(absoluteArchivePath));
    }
    QStringList deleteList;
    {
        // The provider scope ends before DeleteFiles runs: files named by a
        // WCX plugin are opened by the host during listing, and holding our
        // own provider/backend handles while the plugin rewrites the archive
        // would block it on Windows.
        const std::expected<std::shared_ptr<ArchiveProvider>, QString> opened =
            ArchiveProvider::open(absoluteArchivePath);
        if (!opened)
        {
            return std::unexpected(opened.error());
        }
        const std::shared_ptr<ArchiveProvider> provider = *opened;
        const std::vector<ArchiveEntry> entries(provider->entries().begin(), provider->entries().end());
        QHash<QString, qsizetype> indexByPath;
        for (qsizetype i = 0; i < static_cast<qsizetype>(entries.size()); ++i)
        {
            indexByPath.insert(entries[static_cast<size_t>(i)].path, i);
        }

        QSet<QString> seenKeys;
        for (const QString& innerPath : innerPaths)
        {
            const std::optional<QString> normalized = detail::normalizeArchivePath(innerPath);
            if (!normalized || normalized->isEmpty())
            {
                return std::unexpected(QStringLiteral("Invalid archive path: %1").arg(innerPath));
            }
            if (!entryExists(entries, indexByPath, *normalized))
            {
                return std::unexpected(QStringLiteral("Entry not found in archive: %1").arg(*normalized));
            }
            bool isDirectory = false;
            const auto it = indexByPath.constFind(*normalized);
            if (it != indexByPath.cend())
            {
                isDirectory = entries[static_cast<size_t>(it.value())].isDirectory;
            }
            else
            {
                isDirectory = hasChildEntries(entries, *normalized);
            }
            QString entryPath = *normalized;
            if (isDirectory && !entryPath.endsWith(u'/'))
            {
                entryPath += u'/';
            }
            const QString key = entryPath.toLower();
            if (!seenKeys.contains(key))
            {
                seenKeys.insert(key);
                deleteList.append(entryPath);
            }
        }
    }
    if (deleteList.isEmpty())
    {
        return std::unexpected(QStringLiteral("Nothing to delete"));
    }

    if (cancel.isCancelled())
    {
        return std::unexpected(QStringLiteral("Operation cancelled"));
    }
    if (progress)
    {
        ArchiveProgress snapshot;
        snapshot.currentPath = absoluteArchivePath;
        progress(snapshot);
    }
    const std::expected<void, QString> deleted = packerPluginDeleteFiles(absoluteArchivePath, deleteList, 0, cancel);
    if (!deleted)
    {
        return deleted;
    }
    if (progress)
    {
        ArchiveProgress snapshot;
        snapshot.currentPath = absoluteArchivePath;
        snapshot.finished = true;
        progress(snapshot);
    }
    return {};
}

}  // namespace

std::expected<void, QString> ArchiveProvider::createArchive(const QString& archivePath,
                                                            const QStringList& sourcePaths,
                                                            const CreateArchiveOptions& options)
{
    if (archivePath.trimmed().isEmpty()) {
        return std::unexpected(QStringLiteral("Archive path is empty"));
    }
    if (classifyPath(archivePath) != PathKind::Missing) {
        return std::unexpected(QStringLiteral("Archive already exists: %1").arg(archivePath));
    }
    // Every built-in/WCX creation path writes into a sibling temporary file
    // first and publishes it at archivePath only after success (and optional
    // verification), so a failed creation never leaves a partial archive at
    // the target and never touches an existing file there.
    const QString tempArchivePath = temporaryArchivePath(archivePath);

    // Explicit WCX selection (Format::Wcx or a named plugin) takes precedence
    // over external archivers and built-in formats; the packer-plugin bridge
    // packs through PackFilesW/PackFiles.
    if (options.format == CreateArchiveOptions::Format::Wcx || !options.wcxPlugin.trimmed().isEmpty()) {
        return createArchiveViaTemp(
            archivePath, tempArchivePath,
            [&](const QString& outputPath) {
                return createArchiveViaWcx(outputPath, sourcePaths, options, options.wcxPlugin.trimmed());
            },
            options.password);
    }
    // External MultiArc archivers claim non-built-in suffixes before the
    // Format switch (there is no Format value for them, so options.format is
    // ignored on this path); built-in suffixes keep precedence, exactly as
    // when opening. A matching definition without an "add" command is a
    // read-only format; no match falls through to the built-in formats and
    // then to the WCX fallback.
    if (!isBuiltInArchive(archivePath)) {
        if (const std::optional<detail::ExternalArchiverDefinition> externalDefinition =
                detail::findExternalArchiverDefinition(archivePath);
            externalDefinition) {
            if (externalDefinition->addCommand.trimmed().isEmpty()) {
                return std::unexpected(
                    QStringLiteral("external archiver for .%1 is read-only (no add command configured)")
                        .arg(QFileInfo(archivePath).suffix().toLower()));
            }
            // External archivers may create companion files/directories next
            // to %A (volume sets or sidecar stores), which a single temp
            // rename cannot publish, so they keep writing to archivePath
            // directly. The target was checked absent above and any partial
            // output is removed on failure.
            const std::expected<void, QString> created =
                detail::createExternalArchiverArchive(archivePath, sourcePaths, options);
            if (!created) {
                removeArchiveFileQuiet(archivePath);
                return created;
            }
            if (const std::expected<void, QString> verified =
                    verifyCreatedArchiveIfRequested(archivePath, options.password);
                !verified) {
                removeArchiveFileQuiet(archivePath);
                return verified;
            }
            return {};
        }
    }
    // WCX fallback: a suffix that is neither built-in nor claimed by an
    // external archiver definition may still be creatable by a packer plugin
    // with PK_CAPS_NEW.
    if (!isBuiltInArchive(archivePath) && !detail::findExternalArchiverDefinition(archivePath).has_value()
        && packerPluginCanPackNew(archivePath, QString{})) {
        return createArchiveViaTemp(
            archivePath, tempArchivePath,
            [&](const QString& outputPath) {
                return createArchiveViaWcx(outputPath, sourcePaths, options, QString{});
            },
            options.password);
    }
    return createArchiveViaTemp(
        archivePath, tempArchivePath,
        [&](const QString& outputPath) -> std::expected<void, QString> {
            switch (options.format) {
            case CreateArchiveOptions::Format::Zip: {
                const int compressionLevel = effectiveZipCompressionLevel(options.compressionLevel);
                if (!options.password.isEmpty()) {
                    CreateArchiveOptions zipOptions = options;
                    zipOptions.compressionLevel = compressionLevel;
                    return detail::createLibarchiveArchive(outputPath, sourcePaths, zipOptions);
                }
                return detail::createZipArchive(outputPath, sourcePaths, compressionLevel, options.recursive);
            }
            case CreateArchiveOptions::Format::Tar:
                return detail::createTarArchive(outputPath, sourcePaths, false, options.compressionLevel,
                                                options.recursive);
            case CreateArchiveOptions::Format::TarGz:
                return detail::createTarArchive(outputPath, sourcePaths, true, options.compressionLevel,
                                                options.recursive);
            case CreateArchiveOptions::Format::SevenZip:
                // libarchive cannot write split 7z volumes, so multi-volume (and
                // encrypted) creation goes through 7z.exe even without a password.
                if (!options.password.isEmpty() || options.volumeSizeBytes > 0)
                {
                    return detail::createSevenZipArchive(outputPath, sourcePaths, options);
                }
                return detail::createLibarchiveArchive(outputPath, sourcePaths, options);
            case CreateArchiveOptions::Format::Wcx:
                // Handled by the explicit WCX branch above; the fallback path already
                // returned as well, so this is only reachable for an explicit
                // Format::Wcx that somehow bypassed it.
                return std::unexpected(
                    QStringLiteral("WCX packer plugin packing is not available for: %1").arg(archivePath));
            }
            return std::unexpected(QStringLiteral("Unsupported archive format for: %1").arg(archivePath));
        },
        options.password);
}

namespace {

// Shared rewrite engine for addFiles/deleteEntries/renameEntry. Extracts the
// archive into a staging directory under <exe>/temp (portable layout),
// applies `mutate` there, writes a fresh archive into the staging
// directory, verifies it, and atomically swaps it over the original.
using ArchiveMutator =
    std::function<std::expected<void, QString>(const QString& extractDir,
                                               const std::vector<ArchiveEntry>& entries,
                                               const QHash<QString, qsizetype>& indexByPath)>;

std::expected<void, QString> rewriteArchive(const QString& archivePath, const ArchiveMutator& mutate,
                                            const CancelToken& cancel, const ArchiveProgressCallback& progress)
{
    if (archivePath.trimmed().isEmpty()) {
        return std::unexpected(QStringLiteral("Archive path is empty"));
    }
    const QString absoluteArchivePath = QDir::cleanPath(QFileInfo(archivePath).absoluteFilePath());

    if (isSevenZipVolumeFileName(absoluteArchivePath) || isZipVolumeFileName(absoluteArchivePath) ||
        detail::resolveZipVolumePaths(absoluteArchivePath).size() > 1) {
        return std::unexpected(QStringLiteral("Editing multi-volume archives is not supported: %1")
                                   .arg(absoluteArchivePath));
    }

    std::optional<CreateArchiveOptions> createOptions;
    // Staging lives under <exe>/temp (portable layout), never in the system
    // temp and never next to the user's archive in the browsed directory.
    auto tempRoot = fpfsTempDirectory();
    if (!tempRoot) {
        return std::unexpected(tempRoot.error());
    }
    const QString stagingDir = *tempRoot + QStringLiteral("/fpfs-edit-") + uniqueSuffix();
    const QString extractDir = stagingDir + QStringLiteral("/extract");
    struct StagingGuard
    {
        QString path;
        ~StagingGuard() { removeTreeQuietImpl(path); }
    } stagingGuard{stagingDir};
    if (!QDir().mkpath(extractDir)) {
        return std::unexpected(QStringLiteral("Cannot create staging directory: %1").arg(extractDir));
    }
    QString tempArchivePath;
    {
        auto opened = ArchiveProvider::open(absoluteArchivePath);
        if (!opened) {
            return std::unexpected(opened.error());
        }
        const std::shared_ptr<ArchiveProvider> provider = *opened;
        if (provider->info().anyEncrypted) {
            return std::unexpected(
                QStringLiteral("Editing encrypted archives is not supported (rewriting would drop encryption): %1")
                    .arg(absoluteArchivePath));
        }
        const QString format = provider->info().format;
        const QString completeSuffix = QFileInfo(absoluteArchivePath).completeSuffix().toLower();
        const QString suffix = QFileInfo(absoluteArchivePath).suffix().toLower();
        if (format == QStringLiteral("ZIP")) {
            createOptions = CreateArchiveOptions{};
            createOptions->format = CreateArchiveOptions::Format::Zip;
        } else if (format == QStringLiteral("TAR")) {
            createOptions = CreateArchiveOptions{};
            createOptions->format = CreateArchiveOptions::Format::Tar;
        } else if (completeSuffix.endsWith(QStringLiteral(".tar.gz")) || suffix == QStringLiteral("tgz")) {
            createOptions = CreateArchiveOptions{};
            createOptions->format = CreateArchiveOptions::Format::TarGz;
        } else if (format == QStringLiteral("7Z")) {
            createOptions = CreateArchiveOptions{};
            createOptions->format = CreateArchiveOptions::Format::SevenZip;
        } else if (format == QStringLiteral("GZIP")) {
            return std::unexpected(QStringLiteral(
                                       "Editing a plain .gz file is not supported (name a tar.gz archive "
                                       ".tar.gz or .tgz): %1")
                                       .arg(absoluteArchivePath));
        } else {
            return std::unexpected(QStringLiteral("Editing %1 archives is not supported: %2")
                                       .arg(format.isEmpty() ? QStringLiteral("this") : format, absoluteArchivePath));
        }

        ExtractOptions extractOptions;
        extractOptions.cancel = cancel;
        extractOptions.progress = progress;
        if (auto extracted = provider->extractWithReport(QString{}, extractDir, extractOptions); !extracted) {
            return std::unexpected(extracted.error());
        }
        if (cancel.isCancelled()) {
            return std::unexpected(QStringLiteral("Editing cancelled"));
        }

        const std::vector<ArchiveEntry> entries(provider->entries().begin(), provider->entries().end());
        QHash<QString, qsizetype> indexByPath;
        for (qsizetype i = 0; i < static_cast<qsizetype>(entries.size()); ++i) {
            indexByPath.insert(entries[static_cast<size_t>(i)].path, i);
        }
        if (auto mutated = mutate(extractDir, entries, indexByPath); !mutated) {
            return mutated;
        }
        if (cancel.isCancelled()) {
            return std::unexpected(QStringLiteral("Editing cancelled"));
        }

        QStringList sources;
        for (const QFileInfo& child : QDir(extractDir).entryInfoList(
                 QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDir::Name)) {
            sources.append(child.absoluteFilePath());
        }

        const QString extension = createOptions->format == CreateArchiveOptions::Format::Zip      ? QStringLiteral(".zip")
                                  : createOptions->format == CreateArchiveOptions::Format::Tar  ? QStringLiteral(".tar")
                                  : createOptions->format == CreateArchiveOptions::Format::TarGz
                                      ? QStringLiteral(".tar.gz")
                                      : QStringLiteral(".7z");
        tempArchivePath = stagingDir + QStringLiteral("/repacked") + extension;
        if (auto created = ArchiveProvider::createArchive(tempArchivePath, sources, *createOptions); !created) {
            return std::unexpected(QStringLiteral("Cannot rewrite archive: %1").arg(created.error()));
        }
        {
            auto verified = ArchiveProvider::open(tempArchivePath);
            if (!verified) {
                return std::unexpected(QStringLiteral("Rewritten archive cannot be opened: %1").arg(verified.error()));
            }
            if (auto check = (*verified)->verify(cancel); !check) {
                return std::unexpected(QStringLiteral("Rewritten archive failed verification: %1").arg(check.error()));
            }
        }
    }
    // The provider scope above has ended, so every backend file handle is
    // closed; renaming the original over its backup cannot fail on sharing.
    // StagingGuard removes the staging directory on scope exit (the temp
    // archive was renamed out of it by the replace).
    if (auto replaced = atomicReplaceFile(tempArchivePath, absoluteArchivePath); !replaced) {
        return replaced;
    }
    return {};
}

}  // namespace

std::expected<void, QString> ArchiveProvider::addFiles(const QString& archivePath, const QStringList& sourcePaths,
                                                       const CancelToken& cancel,
                                                       const ArchiveProgressCallback& progress)
{
    if (sourcePaths.isEmpty()) {
        return std::unexpected(QStringLiteral("Nothing to add"));
    }
    for (const QString& source : sourcePaths) {
        const QFileInfo info(source);
        if (!info.exists()) {
            return std::unexpected(QStringLiteral("Source does not exist: %1").arg(source));
        }
        if (info.fileName().isEmpty()) {
            return std::unexpected(QStringLiteral("Cannot archive a drive or share root: %1").arg(source));
        }
    }
    // External archivers with an "add" command append through that command
    // directly (the existing archive file is their input, not a rewrite).
    if (!isBuiltInArchive(archivePath)) {
        if (const std::optional<detail::ExternalArchiverDefinition> definition =
                detail::findExternalArchiverDefinition(archivePath)) {
            if (definition->addCommand.trimmed().isEmpty()) {
                return std::unexpected(
                    QStringLiteral("external archiver for .%1 is read-only (no add command configured)")
                        .arg(QFileInfo(archivePath).suffix().toLower()));
            }
            if (cancel.isCancelled()) {
                return std::unexpected(QStringLiteral("Operation cancelled"));
            }
            return detail::createExternalArchiverArchive(archivePath, sourcePaths, CreateArchiveOptions{});
        }
    }
    const QString absoluteArchivePath = QDir::cleanPath(QFileInfo(archivePath).absoluteFilePath());
    if (isPackerPluginArchivePath(absoluteArchivePath)) {
        return std::unexpected(
            QStringLiteral("Adding files to WCX archives is not supported: %1").arg(absoluteArchivePath));
    }
    return rewriteArchive(archivePath,
                          [sourcePaths, &cancel](const QString& extractDir, const std::vector<ArchiveEntry>&,
                                                 const QHash<QString, qsizetype>&) -> std::expected<void, QString> {
                              for (const QString& source : sourcePaths) {
                                  const QFileInfo info(source);
                                  const QString destPath = extractDir + u'/' + info.fileName();
                                  if (auto copied = copySourceToStaging(info.absoluteFilePath(), destPath, cancel);
                                      !copied) {
                                      return copied;
                                  }
                              }
                              return std::expected<void, QString>{};
                          },
                          cancel, progress);
}

std::expected<void, QString> ArchiveProvider::deleteEntries(const QString& archivePath, const QStringList& innerPaths,
                                                            const CancelToken& cancel,
                                                            const ArchiveProgressCallback& progress)
{
    if (innerPaths.isEmpty()) {
        return std::unexpected(QStringLiteral("Nothing to delete"));
    }
    const QString absoluteArchivePath = QDir::cleanPath(QFileInfo(archivePath).absoluteFilePath());
    if (isPackerPluginArchivePath(absoluteArchivePath)) {
        return deleteEntriesViaWcx(absoluteArchivePath, innerPaths, cancel, progress);
    }
    return rewriteArchive(archivePath,
                          [innerPaths](const QString& extractDir, const std::vector<ArchiveEntry>& entries,
                                       const QHash<QString, qsizetype>& indexByPath) -> std::expected<void, QString> {
                              QStringList normalizedPaths;
                              for (const QString& innerPath : innerPaths) {
                                  const std::optional<QString> normalized = detail::normalizeArchivePath(innerPath);
                                  if (!normalized || normalized->isEmpty()) {
                                      return std::unexpected(
                                          QStringLiteral("Invalid archive path: %1").arg(innerPath));
                                  }
                                  if (!entryExists(entries, indexByPath, *normalized)) {
                                      return std::unexpected(
                                          QStringLiteral("Entry not found in archive: %1").arg(*normalized));
                                  }
                                  normalizedPaths.append(*normalized);
                              }
                              for (const QString& normalizedPath : normalizedPaths) {
                                  removeTreeQuietImpl(extractDir + u'/' + normalizedPath);
                                  if (QFileInfo::exists(extractDir + u'/' + normalizedPath)) {
                                      return std::unexpected(QStringLiteral("Cannot delete entry: %1").arg(normalizedPath));
                                  }
                              }
                              return std::expected<void, QString>{};
                          },
                          cancel, progress);
}

std::expected<void, QString> ArchiveProvider::renameEntry(const QString& archivePath, const QString& innerPath,
                                                          const QString& newInnerPath, const CancelToken& cancel,
                                                          const ArchiveProgressCallback& progress)
{
    const QString absoluteArchivePath = QDir::cleanPath(QFileInfo(archivePath).absoluteFilePath());
    if (isPackerPluginArchivePath(absoluteArchivePath)) {
        return std::unexpected(
            QStringLiteral("Renaming entries in WCX archives is not supported: %1").arg(absoluteArchivePath));
    }
    return rewriteArchive(archivePath,
                          [innerPath, newInnerPath](const QString& extractDir,
                                                    const std::vector<ArchiveEntry>& entries,
                                                    const QHash<QString, qsizetype>& indexByPath) -> std::expected<void, QString> {
                              const std::optional<QString> oldPath = detail::normalizeArchivePath(innerPath);
                              if (!oldPath || oldPath->isEmpty()) {
                                  return std::unexpected(QStringLiteral("Invalid archive path: %1").arg(innerPath));
                              }
                              const std::optional<QString> newPath = detail::normalizeArchivePath(newInnerPath);
                              if (!newPath || newPath->isEmpty()) {
                                  return std::unexpected(QStringLiteral("Invalid archive path: %1").arg(newInnerPath));
                              }
                              if (*oldPath == *newPath) {
                                  return std::unexpected(QStringLiteral("New path is the same as the old path: %1")
                                                             .arg(*oldPath));
                              }
                              if (newPath->startsWith(*oldPath + u'/')) {
                                  return std::unexpected(
                                      QStringLiteral("Cannot rename %1 into itself: %2").arg(*oldPath, *newPath));
                              }
                              if (!detail::isSafeRelativePath(*newPath)) {
                                  return std::unexpected(
                                      QStringLiteral("Refusing to rename to unsafe path: %1").arg(*newPath));
                              }
                              if (!entryExists(entries, indexByPath, *oldPath)) {
                                  return std::unexpected(QStringLiteral("Entry not found in archive: %1").arg(*oldPath));
                              }
                              if (entryExists(entries, indexByPath, *newPath)) {
                                  return std::unexpected(
                                      QStringLiteral("Entry already exists in archive: %1").arg(*newPath));
                              }
                              // No ancestor of the new path may be a file entry.
                              QString ancestor = *newPath;
                              while (true) {
                                  const qsizetype slash = ancestor.lastIndexOf(u'/');
                                  if (slash < 0) {
                                      break;
                                  }
                                  ancestor = ancestor.left(slash);
                                  const auto it = indexByPath.constFind(ancestor);
                                  if (it != indexByPath.cend() &&
                                      !entries[static_cast<size_t>(it.value())].isDirectory) {
                                      return std::unexpected(QStringLiteral(
                                                                   "Cannot rename to %1: %2 is a file")
                                                                   .arg(*newPath, ancestor));
                                  }
                              }
                              const QString stagingParent =
                                  QFileInfo(extractDir + u'/' + *newPath).absolutePath();
                              if (!QDir().mkpath(stagingParent)) {
                                  return std::unexpected(QStringLiteral("Cannot create directory: %1").arg(stagingParent));
                              }
                              if (!QDir(extractDir).rename(*oldPath, *newPath)) {
                                return std::unexpected(QStringLiteral("Cannot rename %1 to %2").arg(*oldPath, *newPath));
                              }
                              return std::expected<void, QString>{};
                          },
                          cancel, progress);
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

    // Portable layout: staging under <exe>/temp via fpfsTempDirectory(),
    // never the system temp. Removed on every exit path by the guard.
    auto tempRoot = fpfsTempDirectory();
    if (!tempRoot)
    {
        return std::unexpected(tempRoot.error());
    }
    struct RepackStagingGuard
    {
        QString path;
        ~RepackStagingGuard() { removeTreeQuietImpl(path); }
    };
    const QString stagingDir = *tempRoot + QStringLiteral("/fpfs-repack-") + uniqueSuffix();
    const RepackStagingGuard stagingGuard{stagingDir};
    Q_UNUSED(stagingGuard);
    const QString extractDir = stagingDir + QStringLiteral("/extract");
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
    const QString repackedPath = stagingDir + QStringLiteral("/repacked.") + suffix;
    if (auto created = createArchive(repackedPath, sources, options); !created)
    {
        return created;
    }

    // Close the provider (backend handles) before swapping files, then use
    // the shared backup/rollback replace (rename, or copy + rollback when
    // the exe/temp staging is on another volume than the archive).
    provider.reset();
    return atomicReplaceFile(repackedPath, QDir::cleanPath(QFileInfo(archivePath).absoluteFilePath()));
}

}  // namespace fc
