#include "fcops/Operation.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fcwin/FileOps.h"
#include "fcwin/Hash.h"
#include "fcwin/VfsProvider.h"
#include "fpfs/ArchivePath.h"
#include "fpfs/ArchiveProvider.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QStorageInfo>
#include <QUuid>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <optional>
#include <vector>

namespace fc {
namespace {

constexpr char verifyAfterCopyKey[] = "operations/verifyAfterCopy";
constexpr char retryCountKey[] = "operations/retryCount";
constexpr char retryDelayMsKey[] = "operations/retryDelayMs";
constexpr char speedLimitKey[] = "operations/speedLimitBytesPerSecond";
// Task-spec name; when present it takes precedence over the legacy key
// above (which the settings UI still writes), so either spelling works.
constexpr char speedLimitAliasKey[] = "operations/speedLimitBytesPerSec";
constexpr char resumeCopiesKey[] = "operations/resumeCopies";
constexpr char copyAclKey[] = "operations/copyAcl";
constexpr char verificationAlgorithm[] = "SHA256";
// Resumable streamed copies are opt-in (operations/resumeCopies defaults to
// false): their per-file flush/hash/journal work costs far more than it can
// ever save for normal copies. When enabled, files below this size still skip
// journaling; a speed limit or ACL copy uses the streamed writer without it.
constexpr std::uint64_t resumeJournalMinFileBytes = 4ull * 1024 * 1024;
// Win32 ERROR_FILE_EXISTS: AutoRename ran out of unique candidate names.
constexpr unsigned long errorFileExists = 80;
// AutoRename tries "name (2)" .. "name (9999)": 9998 candidates.
constexpr int autoRenameLimit = 10000;

int settingInt(const char* key, int fallback, int low, int high)
{
    const int value = Settings::instance().value(QLatin1String(key), fallback).toInt();
    return std::clamp(value, low, high);
}

std::uint64_t settingSpeedLimitBytesPerSecond()
{
    const auto parseLimit = [](const QVariant& variant) -> std::uint64_t {
        bool ok = false;
        const qlonglong value = variant.toLongLong(&ok);
        return ok && value > 0 ? static_cast<std::uint64_t>(value) : 0;
    };
    const QVariant alias = Settings::instance().value(QLatin1String(speedLimitAliasKey));
    if (alias.isValid())
    {
        return parseLimit(alias);
    }
    return parseLimit(Settings::instance().value(QLatin1String(speedLimitKey), 0));
}

// Process-wide token bucket for the transfers implemented in fcops itself
// (VFS whole-file copies, cross-volume moves, Split/Combine). Streamed local
// copies have their own shared bucket in fcwin::copyFileStreamed; keeping a
// single bucket here means parallel operations share one total cap instead
// of each getting the full configured rate.
struct SharedRateLimiter
{
    std::mutex mutex;
    double tokens = 0.0;
    std::chrono::steady_clock::time_point lastRefill{};
    bool initialized = false;
};

SharedRateLimiter& sharedRateLimiter()
{
    static SharedRateLimiter limiter;
    return limiter;
}

// Canonical volume root for a path: the single source of truth shared by the
// rename fast path and the free-space preflight. QStorageInfo resolves drive
// letters, mount points and UNC shares consistently; the string fallback only
// covers paths it cannot resolve yet (e.g. a target directory not created).
QString volumeRootOf(const QString& path)
{
    if (path.isEmpty())
    {
        return {};
    }
    QStorageInfo storage(path);
    if (!storage.isValid() || !storage.isReady())
    {
        // QStorageInfo needs an existing path to determine the volume; walk up
        // to the closest existing ancestor (same rule as hasEnoughFreeSpace).
        QString existing = path;
        while (!existing.isEmpty() && !QFileInfo::exists(existing))
        {
            const QString parent = QFileInfo(existing).absolutePath();
            if (parent == existing)
            {
                break;
            }
            existing = parent;
        }
        storage.setPath(existing);
    }
    if (storage.isValid() && !storage.rootPath().isEmpty())
    {
        return QDir::cleanPath(storage.rootPath());
    }
    return QDir::cleanPath(rootPathOf(path));
}

bool sameVolume(const QString& left, const QString& right)
{
    const QString leftRoot = volumeRootOf(left);
    const QString rightRoot = volumeRootOf(right);
    return leftRoot.isEmpty() || rightRoot.isEmpty() || leftRoot.compare(rightRoot, Qt::CaseInsensitive) == 0;
}

bool sameAbsolutePath(const QString& left, const QString& right)
{
    const QString leftPath = QDir::cleanPath(QFileInfo(left).absoluteFilePath());
    const QString rightPath = QDir::cleanPath(QFileInfo(right).absoluteFilePath());
    return leftPath.compare(rightPath, Qt::CaseInsensitive) == 0;
}

// A listing entry name may come from a remote server or an archive and is
// untrusted. Reduce it to one harmless Windows path component; an empty
// result means "refuse" (the caller reports an error). Without this a name
// like "..\..\Startup\evil.exe" would escape the destination directory when
// joined and opened through Win32.
QString safeLeafComponent(const QString& rawName){
    if (rawName.contains(u'/') || rawName.contains(u'\\'))
    {
        return {};
    }
    QString name = rawName;
    // Win32 strips trailing dots and spaces, so ".. " would become "..".
    while (!name.isEmpty() && (name.endsWith(u'.') || name.endsWith(u' ')))
    {
        name.chop(1);
    }
    if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral("..") || name.contains(u':'))
    {
        return {}; // empty, relative, or an NTFS alternate data stream / drive
    }
    const QString stem = name.section(u'.', 0, 0).toUpper();
    static const QSet<QString> reservedNames = {
        QStringLiteral("CON"),  QStringLiteral("PRN"),   QStringLiteral("AUX"),  QStringLiteral("NUL"),
        QStringLiteral("CONIN$"), QStringLiteral("CONOUT$"), QStringLiteral("COM1"), QStringLiteral("COM2"),
        QStringLiteral("COM3"), QStringLiteral("COM4"),  QStringLiteral("COM5"), QStringLiteral("COM6"),
        QStringLiteral("COM7"), QStringLiteral("COM8"),  QStringLiteral("COM9"), QStringLiteral("LPT1"),
        QStringLiteral("LPT2"), QStringLiteral("LPT3"),  QStringLiteral("LPT4"), QStringLiteral("LPT5"),
        QStringLiteral("LPT6"), QStringLiteral("LPT7"),  QStringLiteral("LPT8"), QStringLiteral("LPT9")};
    if (reservedNames.contains(stem))
    {
        return {};
    }
    return name;
}

// Win32 FILE_ATTRIBUTE_* bits used by the local tree walks (kept as plain
// constants so this file does not pull in <windows.h>).
constexpr std::uint32_t win32DirectoryAttribute = 0x00000010;
constexpr std::uint32_t win32ReparsePointAttribute = 0x00000400;

// True for a directory that may be entered safely. Qt reports junctions (and
// other reparse-point directories) as directories with isSymLink() false, so
// isDir() alone would follow them out of the tree - and a self-referencing
// junction would loop forever.
bool isTraversableDirectory(const QFileInfo& info)
{
    return info.isDir() && !info.isSymLink() && !info.isJunction();
}

// The same decision from a Win32 listing entry (no extra stat): a directory
// that is not a reparse point (junction/symlink/other).
bool isTraversableDirectoryAttributes(std::uint32_t attributes)
{
    return (attributes & win32DirectoryAttribute) != 0 && (attributes & win32ReparsePointAttribute) == 0;
}

// Any non-directory entry is counted as a file for progress/preflight sizing,
// including reparse-point files (symlinks, cloud placeholders, WOF): copyTree
// hands those to copyOneFile as files too. Reparse-point directories are
// directories (not counted, not entered).
bool isFileAttributes(std::uint32_t attributes)
{
    return (attributes & win32DirectoryAttribute) == 0;
}

// True when an entry is still at `path`. A symlink/junction is present even
// when its target is gone, which QFileInfo::exists() alone reports as missing.
bool entryPresent(const QString& path)
{
    const QFileInfo info(path);
    return info.exists() || info.isSymLink() || info.isJunction();
}

QStringList effectiveTargetDirectories(const OperationRequest& request)
{
    if (request.type == OperationType::Copy && !request.targetDirectories.isEmpty())
    {
        return request.targetDirectories;
    }
    return {request.targetDirectory};
}

QString statusToTarget(const OperationRequest& request)
{
    return effectiveTargetDirectories(request).value(0);
}

// Chunk size for the streamed VFS/archive transfers in runVfsCopyOrMove.
constexpr std::uint64_t vfsChunkBytes = 1024ull * 1024ull;

// Bound for the one direction that must stay whole-file: uploading to a
// VFS provider goes through writeFile(QByteArray), which has no streaming
// variant in the provider interface, so a single upload is held in memory
// up to this cap (the same bound the providers enforce for their reads).
// Downloads (VFS -> local) and archive entries stream chunk by chunk and
// are NOT subject to this cap.
constexpr std::uint64_t vfsWholeFileWriteCapBytes = 512ull * 1024ull * 1024ull;

// RAII removal of a spool file (see makeSpoolPath).
struct SpoolGuard
{
    QString path;
    ~SpoolGuard()
    {
        if (!path.isEmpty())
        {
            QFile::remove(toWin32Path(path));
        }
    }
};

// Sibling name for the previous contents of a path that an operation is
// about to replace; recorded in the undo journal so Ctrl+Z can put it back.
QString undoBackupPathFor(const QString& path)
{
    return path + QStringLiteral(".fcundo-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
}

// Creates the path for a transfer spool file under
// <Settings::dataDirectory()>/temp (the executable directory - service
// files never go to the system temp/AppData). The caller owns cleanup via
// SpoolGuard. The file itself is created by the caller's QFile.
std::expected<QString, QString> makeSpoolPath()
{
    const QString directory = QDir(Settings::dataDirectory()).filePath(QStringLiteral("temp"));
    if (!QDir().mkpath(directory))
    {
        return std::unexpected(QStringLiteral("Cannot create temporary directory: %1").arg(directory));
    }
    return QDir(directory).filePath(QStringLiteral("fcops-") + QUuid::createUuid().toString(QUuid::WithoutBraces));
}

std::int64_t fileTimeTicksFromDateTime(const QDateTime& time)
{
    return (time.toUTC().toMSecsSinceEpoch() + 11644473600000LL) * 10000LL;
}

QString partPath(const QString& base, int index)
{
    return QStringLiteral("%1.%2").arg(base).arg(index, 3, 10, QLatin1Char('0'));
}

std::uint64_t partsTotalSize(const QString& firstPart)
{
    if (!firstPart.endsWith(QStringLiteral(".001"), Qt::CaseInsensitive))
    {
        return 0;
    }
    const QString base = firstPart.left(firstPart.size() - 4);
    std::uint64_t total = 0;
    for (int index = 1;; ++index)
    {
        const QFileInfo info(partPath(base, index));
        if (!info.exists())
        {
            break;
        }
        total += static_cast<std::uint64_t>(info.size());
    }
    return total;
}

// Maps an operation conflict policy to the extractor's conflict policy.
// Ask has no UI in the extraction path, so it renames like the copy engine's
// "ask" fallback; Newer/Older compare the archive entry and destination
// timestamps (when either timestamp is unknown the existing destination is
// kept: an unknown timestamp must not silently overwrite it).
ExtractConflictPolicy extractPolicyFor(ConflictPolicy policy, const ExtractConflict& conflict)
{
    switch (policy)
    {
    case ConflictPolicy::Overwrite:
        return ExtractConflictPolicy::Overwrite;
    case ConflictPolicy::Skip:
        return ExtractConflictPolicy::Skip;
    case ConflictPolicy::AutoRename:
    case ConflictPolicy::Ask:
        return ExtractConflictPolicy::AutoRename;
    case ConflictPolicy::Newer:
    case ConflictPolicy::Older:
        if (conflict.entryModifiedTicks <= 0 || conflict.destinationModifiedTicks <= 0)
        {
            return ExtractConflictPolicy::Skip;
        }
        if (policy == ConflictPolicy::Newer)
        {
            return conflict.entryModifiedTicks > conflict.destinationModifiedTicks ? ExtractConflictPolicy::Overwrite
                                                                                    : ExtractConflictPolicy::Skip;
        }
        return conflict.entryModifiedTicks < conflict.destinationModifiedTicks ? ExtractConflictPolicy::Overwrite
                                                                                : ExtractConflictPolicy::Skip;
    }
    return ExtractConflictPolicy::Overwrite;
}

// Default extract policy before any conflict is known (resolveConflict is
// consulted for every actual conflict and overrides it).
ExtractConflictPolicy defaultExtractPolicy(ConflictPolicy policy)
{
    switch (policy)
    {
    case ConflictPolicy::Skip:
        return ExtractConflictPolicy::Skip;
    case ConflictPolicy::AutoRename:
    case ConflictPolicy::Ask:
        return ExtractConflictPolicy::AutoRename;
    default:
        return ExtractConflictPolicy::Overwrite;
    }
}

} // namespace

FreeSpaceStatus checkFreeSpace(std::uint64_t neededBytes, const QString& directory)
{
    if (neededBytes == 0)
    {
        return FreeSpaceStatus::Enough;
    }
    if (directory.isEmpty())
    {
        return FreeSpaceStatus::Unknown;
    }

    // QStorageInfo needs an existing path to determine the volume; walk up to
    // the closest existing ancestor for not-yet-created target directories.
    QString path = directory;
    while (!path.isEmpty() && !QFileInfo::exists(path))
    {
        const QString parent = QFileInfo(path).absolutePath();
        if (parent == path)
        {
            break;
        }
        path = parent;
    }

    const QStorageInfo info(path);
    if (!info.isValid() || !info.isReady())
    {
        return FreeSpaceStatus::Unknown;
    }
    const qint64 available = info.bytesAvailable();
    if (available < 0)
    {
        return FreeSpaceStatus::Unknown;
    }
    return static_cast<std::uint64_t>(available) >= neededBytes ? FreeSpaceStatus::Enough
                                                                : FreeSpaceStatus::NotEnough;
}

bool hasEnoughFreeSpace(std::uint64_t neededBytes, const QString& directory)
{
    return checkFreeSpace(neededBytes, directory) == FreeSpaceStatus::Enough;
}

Operation::Operation(OperationRequest request, QObject* parent)
    : QObject(parent)
    , m_request(std::move(request))
    , m_verifyAfterCopy(Settings::instance().value(QLatin1String(verifyAfterCopyKey), false).toBool())
{
    m_priority.store(m_request.priority, std::memory_order_relaxed);
    m_speedLimitBytesPerSecond = settingSpeedLimitBytesPerSecond();
    m_resumeCopies = Settings::instance().value(QLatin1String(resumeCopiesKey), false).toBool();
    m_copyAcl = Settings::instance().value(QLatin1String(copyAclKey), false).toBool();
    m_retryDelayMs = settingInt(retryDelayMsKey, 500, 0, 60000);
    m_maxRetries = m_request.maxRetries < 0 ? settingInt(retryCountKey, 2, 0, 10) : m_request.maxRetries;
}

const OperationRequest& Operation::request() const noexcept
{
    return m_request;
}

QString Operation::title() const
{
    switch (m_request.type)
    {
    case OperationType::Copy:
        if (effectiveTargetDirectories(m_request).size() > 1)
        {
            return tr("Copy %1 item(s) to %2 targets").arg(m_request.sources.size()).arg(effectiveTargetDirectories(m_request).size());
        }
        return tr("Copy %1 item(s) to %2").arg(m_request.sources.size()).arg(QDir::toNativeSeparators(statusToTarget(m_request)));
    case OperationType::Move:
        return tr("Move %1 item(s) to %2").arg(m_request.sources.size()).arg(QDir::toNativeSeparators(statusToTarget(m_request)));
    case OperationType::Delete:
        return tr("Delete %1 item(s)").arg(m_request.sources.size());
    case OperationType::Recycle:
        return tr("Recycle %1 item(s)").arg(m_request.sources.size());
    case OperationType::CreateDirectory:
        return tr("Create folder");
    case OperationType::Wipe:
        return tr("Wipe %1 item(s)").arg(m_request.sources.size());
    case OperationType::Split:
        return tr("Split file");
    case OperationType::Combine:
        return tr("Combine parts");
    case OperationType::Extract:
        return tr("Extract %1 item(s)").arg(m_request.sources.size());
    case OperationType::SetAttributes:
        return tr("Set attributes %1 item(s)").arg(m_request.sources.size());
    }
    return {};
}

OperationStatus Operation::status() const noexcept
{
    return m_status.load(std::memory_order_relaxed);
}

std::uint64_t Operation::processedBytes() const noexcept
{
    return m_processed.load(std::memory_order_relaxed);
}

std::uint64_t Operation::totalBytes() const noexcept
{
    return m_total.load(std::memory_order_relaxed);
}

QString Operation::currentFile() const
{
    const std::lock_guard lock(m_textMutex);
    return m_currentFile;
}

QStringList Operation::errors() const
{
    const std::lock_guard lock(m_textMutex);
    return m_errors;
}

bool Operation::isCancelled() const noexcept
{
    return m_cancel.load(std::memory_order_relaxed);
}

qint64 Operation::sequenceNumber() const noexcept
{
    return m_sequenceNumber.load(std::memory_order_relaxed);
}

void Operation::setSequenceNumber(qint64 sequence) noexcept
{
    m_sequenceNumber.store(sequence, std::memory_order_relaxed);
}

std::uint64_t Operation::currentFileDone() const noexcept
{
    return m_currentFileDone.load(std::memory_order_relaxed);
}

std::uint64_t Operation::currentFileTotal() const noexcept
{
    return m_currentFileTotal.load(std::memory_order_relaxed);
}

int Operation::currentFileIndex() const noexcept
{
    return m_currentFileIndex.load(std::memory_order_relaxed);
}

int Operation::currentFileCount() const noexcept
{
    return static_cast<int>(m_request.sources.size());
}

QStringList Operation::completedSources() const
{
    const std::lock_guard lock(m_completedMutex);
    return m_completedSources;
}

void Operation::setCompletedSources(QStringList sources)
{
    const std::lock_guard lock(m_completedMutex);
    m_completedSources = std::move(sources);
    m_completedSourceSet = QSet<QString>(m_completedSources.cbegin(), m_completedSources.cend());
}

QStringList Operation::completedElements() const
{
    const std::lock_guard lock(m_completedMutex);
    if (m_completedElementsStale)
    {
        QStringList live;
        live.reserve(m_completedElements.size());
        for (const QString& element : m_completedElements)
        {
            if (m_completedElementSet.contains(element))
            {
                live.append(element);
            }
        }
        m_completedElements = std::move(live);
        m_completedElementsStale = false;
    }
    return m_completedElements;
}

void Operation::setCompletedElements(QStringList elements)
{
    const std::lock_guard lock(m_completedMutex);
    m_completedElements = std::move(elements);
    m_completedElementSet = QSet<QString>(m_completedElements.cbegin(), m_completedElements.cend());
    // Restored elements carry no top-level owner yet; they are matched by
    // path when their source completes (only present on resumed runs).
    m_completedElementGroups.clear();
    m_ungroupedElements = m_completedElements;
    m_completedElementsStale = false;
}

QHash<QString, QString> Operation::resolvedTargets() const
{
    const std::lock_guard lock(m_resolvedTargetsMutex);
    return m_resolvedTargets;
}

void Operation::setResolvedTargets(QHash<QString, QString> targets)
{
    const std::lock_guard lock(m_resolvedTargetsMutex);
    m_resolvedTargets = std::move(targets);
}

std::uint64_t Operation::speedLimitBytesPerSecond() const noexcept
{
    return m_speedLimitBytesPerSecond;
}

QList<OperationErrorInfo> Operation::structuredErrors() const
{
    const std::lock_guard lock(m_textMutex);
    return m_structuredErrors;
}

double Operation::activeElapsedSeconds() const
{
    const std::lock_guard lock(m_timeMutex);
    if (!m_started)
    {
        return 0.0;
    }
    const auto end = m_finished ? m_finishTime : std::chrono::steady_clock::now();
    double active = std::chrono::duration<double>(end - m_startTime).count() - m_accumulatedPausedSeconds;
    if (m_pauseIntervalActive)
    {
        active -= std::chrono::duration<double>(end - m_pauseStarted).count();
    }
    return std::max(0.0, active);
}

double Operation::bytesPerSecond() const
{
    const double elapsed = activeElapsedSeconds();
    if (elapsed <= 0.0)
    {
        return 0.0;
    }
    return static_cast<double>(processedBytes()) / elapsed;
}

int Operation::effectiveMaxRetries() const noexcept
{
    return m_maxRetries;
}

int Operation::retryDelayMs() const noexcept
{
    return m_retryDelayMs;
}

int Operation::priority() const noexcept
{
    return m_priority.load(std::memory_order_relaxed);
}

void Operation::setPriority(int priority)
{
    // Keep the request untouched: the worker serializes it (history) while
    // this may run on the UI thread.
    m_priority.store(priority, std::memory_order_relaxed);
}

bool Operation::canUndo() const
{
    if (m_request.isUndo || m_undoConsumedValue.load(std::memory_order_relaxed)
        || m_undoUnsafe.load(std::memory_order_relaxed))
    {
        return false;
    }
    const std::lock_guard lock(m_journalMutex);
    return !m_undoCreatedTargets.isEmpty() || !m_undoMovedPairs.isEmpty() || !m_undoCreatedDirectories.isEmpty() ||
           !m_undoRecycleRecords.isEmpty() || !m_undoAttributeRecords.isEmpty() || !m_undoBackupRecords.isEmpty();
}

QStringList Operation::undoCreatedTargets() const
{
    const std::lock_guard lock(m_journalMutex);
    return m_undoCreatedTargets;
}

QList<QPair<QString, QString>> Operation::undoMovedPairs() const
{
    const std::lock_guard lock(m_journalMutex);
    return m_undoMovedPairs;
}

QStringList Operation::undoCreatedDirectories() const
{
    const std::lock_guard lock(m_journalMutex);
    return m_undoCreatedDirectories;
}

QList<UndoRecycleRecord> Operation::undoRecycleRecords() const
{
    const std::lock_guard lock(m_journalMutex);
    return m_undoRecycleRecords;
}

QList<UndoAttributeRecord> Operation::undoAttributeRecords() const
{
    const std::lock_guard lock(m_journalMutex);
    return m_undoAttributeRecords;
}

QList<UndoBackupRecord> Operation::undoBackupRecords() const
{
    const std::lock_guard lock(m_journalMutex);
    return m_undoBackupRecords;
}

bool Operation::undoConsumed() const noexcept
{
    return m_undoConsumedValue.load(std::memory_order_relaxed);
}

void Operation::markUndoConsumed()
{
    m_undoConsumedValue.store(true, std::memory_order_relaxed);
}

void Operation::restoreUndoJournal(const QStringList& createdTargets,
                                   const QList<QPair<QString, QString>>& movedPairs,
                                   const QStringList& createdDirectories,
                                   const QList<UndoRecycleRecord>& recycleRecords,
                                   const QList<UndoAttributeRecord>& attributeRecords,
                                   const QList<UndoBackupRecord>& backupRecords)
{
    {
        const std::lock_guard lock(m_journalMutex);
        m_undoCreatedTargets = createdTargets;
        m_undoMovedPairs = movedPairs;
        m_undoCreatedDirectories = createdDirectories;
        m_undoRecycleRecords = recycleRecords;
        m_undoAttributeRecords = attributeRecords;
        m_undoBackupRecords = backupRecords;
    }
    emit progressChanged();
}

void Operation::restoreErrors(const QList<OperationErrorInfo>& errors)
{
    {
        const std::lock_guard lock(m_textMutex);
        for (const OperationErrorInfo& error : errors)
        {
            m_structuredErrors.append(error);
            if (!error.message.isEmpty())
            {
                m_errors.append(error.message);
            }
        }
        m_errorCount.store(m_errors.size(), std::memory_order_relaxed);
    }
    emit progressChanged();
}

void Operation::recordCreatedTarget(const QString& path)
{
    const std::lock_guard lock(m_journalMutex);
    m_undoCreatedTargets.append(path);
}

void Operation::recordMovedPair(const QString& source, const QString& target)
{
    const std::lock_guard lock(m_journalMutex);
    m_undoMovedPairs.append(qMakePair(source, target));
}

void Operation::recordCreatedDirectory(const QString& path)
{
    const std::lock_guard lock(m_journalMutex);
    m_undoCreatedDirectories.append(path);
}

void Operation::recordUndoRecycleRecord(const UndoRecycleRecord& record)
{
    const std::lock_guard lock(m_journalMutex);
    m_undoRecycleRecords.append(record);
}

void Operation::recordUndoAttributeRecord(const UndoAttributeRecord& record)
{
    const std::lock_guard lock(m_journalMutex);
    m_undoAttributeRecords.append(record);
}

void Operation::recordUndoBackupRecord(const UndoBackupRecord& record)
{
    const std::lock_guard lock(m_journalMutex);
    m_undoBackupRecords.append(record);
}

void Operation::removeUndoBackupRecord(const QString& originalPath)
{
    const std::lock_guard lock(m_journalMutex);
    for (qsizetype index = m_undoBackupRecords.size() - 1; index >= 0; --index)
    {
        if (m_undoBackupRecords.at(index).originalPath == originalPath)
        {
            m_undoBackupRecords.removeAt(index);
            return;
        }
    }
}

void Operation::recordCompletedSource(const QString& source)
{
    {
        const std::lock_guard lock(m_completedMutex);
        if (!m_completedSourceSet.contains(source))
        {
            m_completedSourceSet.insert(source);
            m_completedSources.append(source);
        }
        // The source is skipped as a whole from now on; its per-element
        // entries are dead weight in every later snapshot. Elements recorded
        // during this run are indexed by their top-level root, so dropping
        // them is O(k) for this source instead of scanning every element.
        if (auto group = m_completedElementGroups.find(source); group != m_completedElementGroups.end())
        {
            bool removedAny = false;
            for (const QString& element : group.value())
            {
                removedAny = m_completedElementSet.remove(element) || removedAny;
            }
            m_completedElementGroups.erase(group);
            if (removedAny)
            {
                m_completedElementsStale = true;
            }
        }
        // Restored elements (resume) have no recorded root: only when such
        // elements exist do we fall back to the path-prefix check.
        if (!m_ungroupedElements.isEmpty())
        {
            for (auto it = m_ungroupedElements.begin(); it != m_ungroupedElements.end();)
            {
                if (isPathInsideOrEqual(*it, source))
                {
                    m_completedElementSet.remove(*it);
                    it = m_ungroupedElements.erase(it);
                    m_completedElementsStale = true;
                }
                else
                {
                    ++it;
                }
            }
        }
    }
    emit elementCompleted();
}

bool Operation::isCompletedSource(const QString& source) const
{
    const std::lock_guard lock(m_completedMutex);
    return m_completedSourceSet.contains(source);
}

void Operation::recordCompletedElement(const QString& source)
{
    const std::lock_guard lock(m_completedMutex);
    if (m_completedElementSet.contains(source))
    {
        return;
    }
    const QString& root = m_currentRootSource;
    if (!root.isEmpty())
    {
        if (source == root)
        {
            // The top-level source itself is tracked by completedSources();
            // keeping it here too would be dead weight in every snapshot.
            return;
        }
    }
    m_completedElementSet.insert(source);
    m_completedElements.append(source);
    if (root.isEmpty())
    {
        m_ungroupedElements.append(source);
    }
    else
    {
        m_completedElementGroups[root].append(source);
    }
    // No elementCompleted() here: the queue persists snapshots from
    // progressChanged()/statusChanged(), so a signal per element would only be
    // overhead on the hot path.
}

bool Operation::isCompletedElement(const QString& source) const
{
    const std::lock_guard lock(m_completedMutex);
    return m_completedElementSet.contains(source);
}

bool Operation::waitForSpeedLimit(std::uint64_t bytes)
{
    if (m_cancel.load(std::memory_order_relaxed))
    {
        return false;
    }
    const std::uint64_t limit = m_speedLimitBytesPerSecond;
    if (limit == 0 || bytes == 0)
    {
        waitWhilePaused();
        return !m_cancel.load(std::memory_order_relaxed);
    }

    SharedRateLimiter& limiter = sharedRateLimiter();
    for (;;)
    {
        std::uint64_t waitMs = 0;
        {
            const std::lock_guard lock(limiter.mutex);
            const auto now = std::chrono::steady_clock::now();
            const double cap = std::max(static_cast<double>(limit), static_cast<double>(bytes));
            if (!limiter.initialized)
            {
                limiter.initialized = true;
                limiter.tokens = cap;
                limiter.lastRefill = now;
            }
            const double elapsed = std::chrono::duration<double>(now - limiter.lastRefill).count();
            limiter.lastRefill = now;
            limiter.tokens = std::min(limiter.tokens + elapsed * static_cast<double>(limit), cap);
            if (limiter.tokens >= static_cast<double>(bytes))
            {
                limiter.tokens -= static_cast<double>(bytes);
                break;
            }
            const double deficitSeconds =
                (static_cast<double>(bytes) - limiter.tokens) / static_cast<double>(limit);
            waitMs = static_cast<std::uint64_t>(std::ceil(deficitSeconds * 1000.0));
        }
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return false;
        }
        // Sleep in slices so token rechecks (and competing operations) stay
        // responsive; waitWhilePaused excludes paused time and wakes at once
        // on cancellation.
        const int sliceMs = static_cast<int>(std::clamp<std::uint64_t>(waitMs == 0 ? 1 : waitMs, 1, 100));
        if (!waitWhilePaused(sliceMs) || m_cancel.load(std::memory_order_relaxed))
        {
            return false;
        }
    }
    waitWhilePaused();
    return !m_cancel.load(std::memory_order_relaxed);
}

void Operation::requestCancel()
{
    m_cancel.store(true, std::memory_order_relaxed);
    m_cancelSource.cancel();
    {
        const std::lock_guard lock(m_pauseMutex);
    }
    m_pauseCondition.notify_all();
}

bool Operation::hasRunReturned() const noexcept
{
    return m_runReturned.load(std::memory_order_relaxed);
}

void Operation::markRunReturned() noexcept
{
    m_runReturned.store(true, std::memory_order_relaxed);
}

void Operation::markAdoptedAsFinished()
{
    noteRunStarted();
    noteRunFinished();
    m_runReturned.store(true, std::memory_order_relaxed);
    setStatus(OperationStatus::Succeeded);
    emit progressChanged();
}

void Operation::setPaused(bool paused)
{
    const bool wasPaused = m_pause.exchange(paused, std::memory_order_relaxed);
    if (paused && !wasPaused)
    {
        beginPauseInterval();
    }
    else if (!paused && wasPaused)
    {
        endPauseInterval();
    }
    {
        const std::lock_guard lock(m_pauseMutex);
    }
    m_pauseCondition.notify_all();

    if (paused)
    {
        if (m_status.load(std::memory_order_relaxed) == OperationStatus::Running)
        {
            setStatus(OperationStatus::Paused);
        }
    }
    else if (m_status.load(std::memory_order_relaxed) == OperationStatus::Paused)
    {
        setStatus(OperationStatus::Running);
    }
    emit progressChanged();
}

void Operation::setStatus(OperationStatus status)
{
    if (m_status.exchange(status, std::memory_order_relaxed) == status)
    {
        return;
    }
    emit statusChanged();
}

void Operation::report(std::uint64_t processedBytes)
{
    m_processed.store(processedBytes, std::memory_order_relaxed);
    // CopyFileExW calls its progress routine for every internal chunk; the
    // GUI only needs a few updates per second. The atomic above is always
    // current, so a skipped emission loses no data, only a repaint.
    const auto now = std::chrono::steady_clock::now();
    if (m_lastProgressEmit.time_since_epoch().count() != 0
        && now - m_lastProgressEmit < std::chrono::milliseconds(50))
    {
        return;
    }
    m_lastProgressEmit = now;
    emit progressChanged();
}

void Operation::setCurrentFile(const QString& path)
{
    {
        const std::lock_guard lock(m_textMutex);
        m_currentFile = path;
    }
    // Same 50 ms gate as report() (its own timestamp, so a file change never
    // swallows the first byte-progress update): the stored value is always
    // current, the GUI only needs a few repaints per second. run() emits one
    // final progressChanged() when the operation ends, so nothing is lost.
    const auto now = std::chrono::steady_clock::now();
    if (m_lastCurrentFileEmit.time_since_epoch().count() != 0
        && now - m_lastCurrentFileEmit < std::chrono::milliseconds(50))
    {
        return;
    }
    m_lastCurrentFileEmit = now;
    emit progressChanged();
}

void Operation::addError(const QString& message)
{
    addStructuredError(OperationErrorInfo{{}, message, 0, 1});
}

void Operation::addStructuredError(const OperationErrorInfo& error)
{
    {
        const std::lock_guard lock(m_textMutex);
        m_structuredErrors.append(error);
        m_errors.append(error.message);
    }
    m_errorCount.fetch_add(1, std::memory_order_relaxed);
    emit progressChanged();
}

qsizetype Operation::errorCount() const
{
    return m_errorCount.load(std::memory_order_relaxed);
}

void Operation::waitWhilePaused()
{
    if (!m_pause.load(std::memory_order_relaxed))
    {
        return;
    }
    std::unique_lock lock(m_pauseMutex);
    m_pauseCondition.wait(lock, [this] {
        return !m_pause.load(std::memory_order_relaxed) || m_cancel.load(std::memory_order_relaxed);
    });
}

bool Operation::waitWhilePaused(int timeoutMs)
{
    if (timeoutMs <= 0)
    {
        waitWhilePaused();
        return !m_cancel.load(std::memory_order_relaxed);
    }

    auto remaining = std::chrono::milliseconds(timeoutMs);
    std::unique_lock lock(m_pauseMutex);
    while (remaining.count() > 0 && !m_cancel.load(std::memory_order_relaxed))
    {
        if (m_pause.load(std::memory_order_relaxed))
        {
            m_pauseCondition.wait(lock, [this] {
                return !m_pause.load(std::memory_order_relaxed) || m_cancel.load(std::memory_order_relaxed);
            });
            continue;
        }
        const auto segmentStart = std::chrono::steady_clock::now();
        const bool interrupted = m_pauseCondition.wait_for(lock, remaining, [this] {
            return m_pause.load(std::memory_order_relaxed) || m_cancel.load(std::memory_order_relaxed);
        });
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - segmentStart);
        remaining -= elapsed;
        if (remaining < std::chrono::milliseconds(0))
        {
            remaining = std::chrono::milliseconds(0);
        }
        if (!interrupted)
        {
            break; // the unpaused part of the delay has elapsed
        }
    }
    return !m_cancel.load(std::memory_order_relaxed);
}

void Operation::waitPauseAware()
{
    waitWhilePaused();
}

void Operation::noteRunStarted()
{
    const std::lock_guard lock(m_timeMutex);
    m_startTime = std::chrono::steady_clock::now();
    m_started = true;
    m_finished = false;
    m_accumulatedPausedSeconds = 0.0;
    if (m_pause.load(std::memory_order_relaxed))
    {
        m_pauseStarted = m_startTime;
        m_pauseIntervalActive = true;
    }
    else
    {
        m_pauseIntervalActive = false;
    }
}

void Operation::noteRunFinished()
{
    const std::lock_guard lock(m_timeMutex);
    if (!m_started || m_finished)
    {
        return;
    }
    m_finishTime = std::chrono::steady_clock::now();
    m_finished = true;
    if (m_pauseIntervalActive)
    {
        const double paused = std::chrono::duration<double>(m_finishTime - m_pauseStarted).count();
        if (paused > 0.0)
        {
            m_accumulatedPausedSeconds += paused;
        }
        m_pauseIntervalActive = false;
    }
}

void Operation::beginPauseInterval()
{
    const std::lock_guard lock(m_timeMutex);
    if (m_pauseIntervalActive || m_finished)
    {
        return;
    }
    m_pauseStarted = std::chrono::steady_clock::now();
    m_pauseIntervalActive = true;
}

void Operation::endPauseInterval()
{
    const std::lock_guard lock(m_timeMutex);
    if (!m_pauseIntervalActive)
    {
        return;
    }
    if (m_started && !m_finished)
    {
        const double paused = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_pauseStarted).count();
        if (paused > 0.0)
        {
            m_accumulatedPausedSeconds += paused;
        }
    }
    // Before run() starts the interval is discarded (noteRunStarted re-bases
    // it); after finishing it has already been folded in by noteRunFinished.
    m_pauseIntervalActive = false;
}

std::uint64_t Operation::treeSize(const QString& path)
{
    const QFileInfo info(path);
    if (!isTraversableDirectory(info))
    {
        return static_cast<std::uint64_t>(std::max<qint64>(info.size(), 0));
    }
    // Depth-first walk of our own instead of QDirIterator::Subdirectories:
    // the iterator descends into junction targets on its own, which would
    // count (and could loop over) entries that are not below `path`. The
    // listing uses win::listDirectory, so an unreadable directory is recorded
    // as an error instead of silently counting as empty.
    std::uint64_t total = 0;
    QStringList pending{path};
    while (!pending.isEmpty())
    {
        const QString directory = pending.takeLast();
        auto listed = win::listDirectory(directory);
        if (!listed)
        {
            addStructuredError(OperationErrorInfo{directory, listed.error().message, listed.error().code, 1});
            continue;
        }
        for (const win::DirectoryEntry& entry : *listed)
        {
            if (isTraversableDirectoryAttributes(entry.attributes))
            {
                pending.append(joinPath(directory, entry.name));
            }
            else if (isFileAttributes(entry.attributes))
            {
                total += entry.size;
            }
        }
    }
    return total;
}

std::optional<std::uint64_t> Operation::scanAheadTotalSize()
{
    const std::uint64_t multiplier =
        (m_request.type == OperationType::Copy && !involvesVfs())
            ? static_cast<std::uint64_t>(qMax(1, effectiveTargetDirectories(m_request).size()))
            : 1;
    const QStringList completedList = completedSources();
    const QSet<QString> completed(completedList.begin(), completedList.end());
    const QStringList completedElementList = completedElements();
    const QSet<QString> completedElementPaths(completedElementList.begin(), completedElementList.end());

    m_scannedSourceSizes.clear();
    std::uint64_t total = 0;
    int entriesSinceCheck = 0;
    QElapsedTimer reportTimer;
    reportTimer.start();
    const auto publishProgress = [&] {
        // Provisional total (already scaled for multi-target copies) so the
        // progress UI shows a growing denominator during the scan itself.
        m_total.store(total * multiplier, std::memory_order_relaxed);
        emit progressChanged();
    };

    for (const QString& source : m_request.sources)
    {
        if (completed.contains(source))
        {
            continue; // already done in a previous (restored) run
        }
        const QFileInfo info(source);
        const std::uint64_t sourceStart = total;
        const auto accountEntry = [&](std::uint64_t size) -> bool {
            total += size;
            if (++entriesSinceCheck >= 1024)
            {
                entriesSinceCheck = 0;
                waitPauseAware();
                if (reportTimer.elapsed() >= 50)
                {
                    reportTimer.restart();
                    publishProgress();
                }
            }
            return !m_cancel.load(std::memory_order_relaxed);
        };

        if (isTraversableDirectory(info))
        {
            // Manual walk: QDirIterator::Subdirectories would follow junction
            // targets (and can loop on a self-referencing one). Listing goes
            // through win::listDirectory so an empty directory and a listing
            // failure (recorded as an error) are distinguished.
            QStringList pending{source};
            while (!pending.isEmpty())
            {
                const QString directory = pending.takeLast();
                auto listed = win::listDirectory(directory);
                if (!listed)
                {
                    addStructuredError(OperationErrorInfo{directory, listed.error().message,
                                                          listed.error().code, 1});
                    continue; // keep counting the rest; the operation will fail
                }
                for (const win::DirectoryEntry& entry : *listed)
                {
                    const QString entryPath = joinPath(directory, entry.name);
                    if (isTraversableDirectoryAttributes(entry.attributes))
                    {
                        pending.append(entryPath);
                        continue;
                    }
                    if (!isFileAttributes(entry.attributes))
                    {
                        continue; // non-traversable directory (reparse): neither counted nor entered
                    }
                    // Elements journaled by a previous run will be skipped by
                    // the worker, so they must not inflate the total either
                    // (accountEntry(0) still runs the periodic cancel check).
                    const std::uint64_t entrySize = completedElementPaths.contains(entryPath) ? 0 : entry.size;
                    if (!accountEntry(entrySize))
                    {
                        return std::nullopt;
                    }
                }
            }
        }
        else if (!accountEntry(completedElementPaths.contains(source)
                                   ? 0
                                   : static_cast<std::uint64_t>(std::max<qint64>(info.size(), 0))))
        {
            return std::nullopt;
        }
        // Per-source raw byte count for callers that need a source's size
        // without walking it again (cross-volume Move).
        m_scannedSourceSizes.insert(source, total - sourceStart);
    }
    publishProgress();
    return total * multiplier;
}

Operation::TargetResolution Operation::resolveTarget(const QString& source, const QFileInfo& info,
                                                     const QString& targetDirectory) const
{
    const QString candidate = joinPath(targetDirectory, info.fileName());
    return resolveTargetForCandidate(source, info, candidate, targetDirectory);
}

Operation::TargetResolution Operation::resolveTargetForCandidate(const QString& source, const QFileInfo& info,
                                                                 const QString& candidate,
                                                                 const QString& fallbackDirectory) const
{
    const bool hasPerSource = m_request.perSourcePolicies.contains(source);
    const ConflictPolicy policy = hasPerSource ? m_request.perSourcePolicies.value(source) : m_request.conflictPolicy;

    const auto autoRename = [&]() -> TargetResolution {
        const QFileInfo candidateInfo(candidate);
        QString directory = candidateInfo.absolutePath();
        if (directory.isEmpty())
        {
            directory = fallbackDirectory;
        }
        QString base = info.completeBaseName();
        QString suffix = info.suffix();
        if (base.isEmpty())
        {
            base = info.fileName();
            suffix.clear();
        }
        if (base.isEmpty())
        {
            base = candidateInfo.fileName();
        }
        const QString suffixPart = suffix.isEmpty() ? QString() : u'.' + suffix;
        for (int counter = 2; counter < autoRenameLimit; ++counter)
        {
            const QString renamed = QStringLiteral("%1 (%2)%3").arg(base).arg(counter).arg(suffixPart);
            const QString path = joinPath(directory, renamed);
            if (!entryPresent(path) && !sameAbsolutePath(path, source))
            {
                return TargetResolution::success(path);
            }
        }
        // Running out of names is a failure, not a skip: the caller records a
        // structured error so the operation cannot finish as Succeeded.
        return TargetResolution::failure(QStringLiteral("Could not find a unique name for %1 after %2 attempts")
                                             .arg(candidate)
                                             .arg(autoRenameLimit - 2),
                                         errorFileExists);
    };

    if (sameAbsolutePath(candidate, source))
    {
        // Moving a file onto itself (cut+paste or drop in the same folder,
        // or F6 into a panel showing the same folder) must be a no-op:
        // auto-renaming here would move it to "<name> (2)" and delete the
        // original. Explicit Copy keeps the duplicate-in-place behavior.
        if (m_request.type == OperationType::Move)
        {
            return TargetResolution::skip();
        }
        return autoRename();
    }
    if (!entryPresent(candidate))
    {
        return TargetResolution::success(candidate);
    }

    // A global policy does not stop whole folders from merging: conflicts of
    // the files inside are decided per file (see copyTree). An explicit
    // per-source decision for the folder itself is still honoured.
    if (!hasPerSource && isTraversableDirectory(info) && QFileInfo(candidate).isDir() &&
        (policy == ConflictPolicy::Skip || policy == ConflictPolicy::Newer || policy == ConflictPolicy::Older))
    {
        return TargetResolution::success(candidate);
    }

    switch (policy)
    {
    case ConflictPolicy::Overwrite:
        return TargetResolution::success(candidate);
    case ConflictPolicy::Skip:
        return TargetResolution::skip();
    case ConflictPolicy::AutoRename:
    case ConflictPolicy::Ask: // nobody can answer here; fall back to renaming
        return autoRename();
    case ConflictPolicy::Newer:
        return info.lastModified() > QFileInfo(candidate).lastModified() ? TargetResolution::success(candidate)
                                                                         : TargetResolution::skip();
    case ConflictPolicy::Older:
        return info.lastModified() < QFileInfo(candidate).lastModified() ? TargetResolution::success(candidate)
                                                                         : TargetResolution::skip();
    }
    return autoRename();
}

void Operation::copyOneFile(const QString& source, const QString& target, bool topLevel,
                            std::optional<std::uint64_t> knownSourceSize, bool throttleMove,
                            bool targetKnownNew)
{
    if (m_cancel.load(std::memory_order_relaxed))
    {
        return;
    }
    waitPauseAware();
    if (m_cancel.load(std::memory_order_relaxed))
    {
        return;
    }
    setCurrentFile(source);

    // Capture the size before the copy/move: after a move the source is gone.
    // Callers that already stat'ed the source (tree walk, top-level info) pass
    // it in, so a file is not stat'ed twice.
    const std::uint64_t sourceSize = knownSourceSize.value_or(
        static_cast<std::uint64_t>(std::max<qint64>(QFileInfo(source).size(), 0)));
    const std::uint64_t base = m_processed.load(std::memory_order_relaxed);
    const bool move = m_request.type == OperationType::Move;
    // A file inside a target directory created by this walk cannot exist yet;
    // skip the extra stat (callers still report a created target).
    const bool targetExisted = targetKnownNew ? false : entryPresent(target);
    m_currentFileDone.store(0, std::memory_order_relaxed);
    m_currentFileTotal.store(sourceSize, std::memory_order_relaxed);

    for (int attempt = 0;; ++attempt)
    {
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }

        // Cross-volume moves copy the file through copyFile/copyFileStreamed,
        // so throttle them here by the reported delta: every progress step
        // (CopyFile2 chunk or streamed chunk) goes through waitForSpeedLimit,
        // and win::moveFile is called with bytesPerSecond = 0 so the streamed
        // writer does not apply a second token bucket. Same-volume renames
        // move no data and stay instant. The volume decision is made once per
        // top-level source by the caller (a QStorageInfo query per file would
        // cost more than the rename).
        const bool throttle = move && throttleMove;
        std::uint64_t lastReported = 0;
        const auto progress = [this, base, sourceSize, throttle, &lastReported](std::uint64_t done,
                                                                                std::uint64_t total) {
            if (throttle && done > lastReported)
            {
                const std::uint64_t delta = done - lastReported;
                lastReported = done;
                if (!waitForSpeedLimit(delta))
                {
                    return false;
                }
            }
            else
            {
                lastReported = std::max(lastReported, done);
            }
            m_currentFileDone.store(done, std::memory_order_relaxed);
            m_currentFileTotal.store(total > 0 ? total : sourceSize, std::memory_order_relaxed);
            report(base + done);
            waitPauseAware();
            return !m_cancel.load(std::memory_order_relaxed);
        };

        std::expected<void, win::FileOpError> result;
        // Journal only when it can pay off: a speed limit needs the streamed
        // writer, resume needs a file large enough to amortise the
        // journal/fsync/hash cost, and ACL copying only exists there. Small
        // files go through CopyFile2 with atomic publication: it keeps
        // attributes and the write time but not creation/access time
        // (re-applying those would need another handle per file, exactly the
        // fixed cost this path removes). A cross-volume Move uses the same
        // pipeline (copy to target, then delete source) so cancellation
        // never loses the source or an existing target.
        const bool journaledCopy = m_resumeCopies && sourceSize >= resumeJournalMinFileBytes;
        if (move)
        {
            // bytesPerSecond = 0: the Move progress callback above is the only
            // speed limiter for this path (CopyFile2 and streamed alike).
            result = win::moveFile(source, target, progress,
                                   win::StreamedCopyOptions{0, journaledCopy, m_copyAcl});
        }
        else
        {
            if (m_speedLimitBytesPerSecond > 0 || journaledCopy || m_copyAcl)
            {
                result = win::copyFileStreamed(source, target, progress,
                                               win::StreamedCopyOptions{m_speedLimitBytesPerSecond, journaledCopy,
                                                                        m_copyAcl});
            }
            else
            {
                result = win::copyFile(source, target, progress);
            }
        }
        if (result)
        {
            m_currentFileDone.store(sourceSize, std::memory_order_relaxed);
            m_currentFileTotal.store(sourceSize, std::memory_order_relaxed);
            report(base + sourceSize);

            if (move)
            {
                if (topLevel)
                {
                    recordMovedPair(source, target);
                }
                return;
            }
            if (m_verifyAfterCopy && !verifyCopy(source, target))
            {
                // verifyCopy already disposed of the bad target (removed or
                // renamed) and recorded why; never journal it as a created
                // target an undo would later delete/keep silently.
                return;
            }
            if (!targetExisted)
            {
                recordCreatedTarget(target);
            }
            return;
        }

        const win::FileOpError error = result.error();
        const int triesMade = attempt + 1;
        if (!m_cancel.load(std::memory_order_relaxed) && attempt < m_maxRetries && win::isTransientError(error.code))
        {
            m_currentFileDone.store(0, std::memory_order_relaxed);
            if (!waitWhilePaused(m_retryDelayMs) || m_cancel.load(std::memory_order_relaxed))
            {
                return;
            }
            continue;
        }

        if (!m_cancel.load(std::memory_order_relaxed))
        {
            QString message = error.message;
            if (message.isEmpty())
            {
                message = source + QStringLiteral(": copy failed");
            }
            addStructuredError(OperationErrorInfo{source, message, error.code, triesMade});
        }
        return;
    }
}

bool Operation::verifyCopy(const QString& source, const QString& target)
{
    if (m_cancel.load(std::memory_order_relaxed))
    {
        return false;
    }
    waitPauseAware();
    if (m_cancel.load(std::memory_order_relaxed))
    {
        return false;
    }

    const auto sourceHash = win::hashFile(source, QLatin1String(verificationAlgorithm));
    if (!sourceHash)
    {
        // The target cannot be judged against an unreadable source. Surface
        // that explicitly (the operation fails) instead of deleting a copy
        // that may be perfectly good; a retry re-copies and re-verifies.
        if (!m_cancel.load(std::memory_order_relaxed))
        {
            addStructuredError(OperationErrorInfo{target,
                                                  QStringLiteral("Verification failed: could not hash source %1: %2")
                                                      .arg(source, sourceHash.error().message),
                                                  sourceHash.error().code, 1});
        }
        return false;
    }

    waitPauseAware();
    if (m_cancel.load(std::memory_order_relaxed))
    {
        return false;
    }

    const auto targetHash = win::hashFile(target, QLatin1String(verificationAlgorithm));
    QString problem;
    unsigned long problemCode = 0;
    if (!targetHash)
    {
        problem = QStringLiteral("could not hash target: %1").arg(targetHash.error().message);
        problemCode = targetHash.error().code;
    }
    else if (*sourceHash != *targetHash)
    {
        problem = QStringLiteral("%1 hash mismatch (source %2, target %3)")
                      .arg(QLatin1String(verificationAlgorithm), *sourceHash, *targetHash);
    }
    else
    {
        return true;
    }

    // Never leave a known-bad copy behind masquerading as a good one: remove
    // it, and when removal fails quarantine it under a ".fcbad" name so the
    // failure is visible instead of silent. Either way the error says which
    // disposition happened (verify-after-copy failures fail the operation).
    QString disposition;
    if (QFile::remove(target))
    {
        disposition = QStringLiteral("removed the unverified target");
    }
    else
    {
        QString badPath = target + QStringLiteral(".fcbad");
        for (int counter = 2; entryPresent(badPath); ++counter)
        {
            badPath = QStringLiteral("%1.fcbad.%2").arg(target).arg(counter);
        }
        disposition = QFile::rename(target, badPath)
                          ? QStringLiteral("renamed the unverified target to %1").arg(badPath)
                          : QStringLiteral("could not remove or rename the unverified target; it was left in place");
    }
    if (!m_cancel.load(std::memory_order_relaxed))
    {
        addStructuredError(OperationErrorInfo{target,
                                              QStringLiteral("Verification failed for %1: %2; %3")
                                                  .arg(target, problem, disposition),
                                              problemCode, 1});
    }
    return false;
}

void Operation::copyTree(const QString& sourceDirectory, const QString& targetDirectory, bool trackElements,
                         bool throttleNestedMoves, bool targetIsFresh)
{
    if (isPathInside(targetDirectory, sourceDirectory))
    {
        // Defence in depth: callers validate the top-level pair, but a tree
        // must never be copied into itself (infinite recursion followed by
        // deleting the source would lose the whole folder).
        addStructuredError(OperationErrorInfo{
            sourceDirectory,
            QStringLiteral("Cannot copy a folder into itself: %1").arg(sourceDirectory), 0, 1});
        return;
    }
    // Paths are visited once, so an element recorded during this run can never
    // be looked up again: one check for restored entries replaces a
    // mutex-guarded lookup per element.
    bool checkCompletedElements = false;
    if (trackElements)
    {
        const std::lock_guard lock(m_completedMutex);
        checkCompletedElements = !m_completedElementSet.isEmpty();
    }

    auto rootEntries = win::listDirectory(sourceDirectory);
    if (!rootEntries)
    {
        addStructuredError(OperationErrorInfo{sourceDirectory, rootEntries.error().message,
                                              rootEntries.error().code, 1});
        return;
    }
    // Manual depth-first walk instead of QDirIterator::Subdirectories: the
    // iterator descends into junction targets by itself (Qt does not report
    // junctions as symlinks), which would copy data from outside the tree.
    // Entries come from win::listDirectory (one Win32 listing pass) so an
    // unreadable directory is an error, not an empty directory.
    struct Frame
    {
        QString sourcePath;
        QString targetPath;
        bool targetFresh = false; // target dir created by this walk (cannot contain conflicts)
        std::vector<win::DirectoryEntry> entries;
        std::size_t next = 0;
    };
    QList<Frame> stack;
    stack.append(Frame{sourceDirectory, targetDirectory, targetIsFresh, std::move(*rootEntries), 0});
    while (!stack.isEmpty())
    {
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        Frame& frame = stack.last();
        if (frame.next >= frame.entries.size())
        {
            stack.removeLast();
            continue;
        }
        win::DirectoryEntry entry = std::move(frame.entries[frame.next++]);
        const QString sourcePath = joinPath(frame.sourcePath, entry.name);
        const QString targetPath = joinPath(frame.targetPath, entry.name);
        const bool frameTargetFresh = frame.targetFresh;
        if (isTraversableDirectoryAttributes(entry.attributes))
        {
            // In a target directory created by this walk the child cannot
            // exist yet, so a restored "completed directory" check does not
            // need to stat the target.
            const bool completedDirectory =
                checkCompletedElements && isCompletedElement(sourcePath)
                && (frameTargetFresh ? false : entryPresent(targetPath));
            bool childTargetFresh = false;
            if (!completedDirectory)
            {
                const auto made = win::createDirectory(targetPath);
                if (!made)
                {
                    addStructuredError(OperationErrorInfo{targetPath,
                                                          QStringLiteral("Cannot create directory: %1").arg(targetPath),
                                                          0, 1});
                    continue;
                }
                const bool created = *made;
                const bool existed = !created;
                childTargetFresh = !existed;
                if (!existed && m_request.type == OperationType::Copy)
                {
                    recordCreatedTarget(targetPath);
                }
                if (trackElements)
                {
                    recordCompletedElement(sourcePath);
                }
            }
            // A directory that cannot be listed is an error (never treated as
            // empty): its branch is skipped and a Move keeps the source.
            auto listed = win::listDirectory(sourcePath);
            if (!listed)
            {
                addStructuredError(OperationErrorInfo{sourcePath, listed.error().message, listed.error().code, 1});
                continue;
            }
            // Descend even for a completed directory: its children are
            // checked (and skipped) individually, as before.
            stack.append(Frame{sourcePath, targetPath, childTargetFresh, std::move(*listed), 0});
            continue;
        }

        if (checkCompletedElements && isCompletedElement(sourcePath))
        {
            // Finished by a previous run. Skipping before conflict
            // resolution is the point: resolving again under AutoRename
            // would copy a second "name (2)" next to the finished one.
            continue;
        }
        // Inner files go through the same conflict resolution as top-level
        // ones (keyed by their own source path) instead of silently
        // overwriting whatever is already at the target. When the target
        // directory was created by this walk (no merge) the candidate cannot
        // exist, so the stat-based resolution is skipped entirely.
        const qsizetype errorsBefore = errorCount();
        const QFileInfo info(sourcePath);
        const TargetResolution resolvedTarget =
            frameTargetFresh ? TargetResolution::success(targetPath)
                             : resolveTargetForCandidate(sourcePath, info, targetPath, targetDirectory);
        if (resolvedTarget.failed)
        {
            // Not a conflict-policy skip: the name could not be resolved, so
            // do not copy over anything and keep the parent incomplete (a Move
            // then keeps its source).
            if (!resolvedTarget.error.isEmpty())
            {
                addStructuredError(OperationErrorInfo{sourcePath, resolvedTarget.error,
                                                      resolvedTarget.errorCode, 1});
            }
            continue;
        }
        const QString resolved = resolvedTarget.target;
        if (resolved.isEmpty())
        {
            ++m_skippedElements;
            if (trackElements)
            {
                recordCompletedElement(sourcePath); // the skip decision is done
            }
            continue; // skipped by conflict policy
        }
        // The frame's target directory was created/existed before this file
        // (and AutoRename keeps the same parent), so no per-file mkpath.
        // The size comes from the listing entry: do not stat again.
        copyOneFile(sourcePath, resolved, false, entry.size, throttleNestedMoves, frameTargetFresh);
        if (trackElements && !m_cancel.load(std::memory_order_relaxed) && errorCount() == errorsBefore)
        {
            recordCompletedElement(sourcePath);
        }
    }
}

bool Operation::deleteTreeChecked(const QString& source, std::uint64_t base, std::uint64_t& doneBytes,
                                  bool accountProgress, bool honorCompletedElements,
                                  std::uint64_t* discoveredBytes)
{
    enum class EntryResult
    {
        Removed,
        Failed,
        Cancelled,
    };

    // Bytes of regular files discovered while walking: Delete no longer
    // pre-scans the tree, so this feeds the progress denominator and the
    // caller's per-source total as the listing reveals entries.
    std::uint64_t discovered = 0;

    // Deletes one already-enumerated entry (a leaf, or a directory whose
    // children are gone). Attributes and size come from the parent's listing,
    // so no per-entry stat is needed; only the root is stat'ed once.
    const auto removeEntry = [&](const QString& path, std::optional<std::uint32_t> attributes, bool regularFile,
                                 std::uint64_t size) -> EntryResult {
        setCurrentFile(path);
        const std::uint64_t elementSize = regularFile ? size : 0;
        if (elementSize > 0)
        {
            discovered += elementSize;
            if (discoveredBytes != nullptr)
            {
                *discoveredBytes += elementSize;
            }
            if (accountProgress)
            {
                m_currentFileTotal.store(discovered, std::memory_order_relaxed);
                m_total.fetch_add(elementSize, std::memory_order_relaxed);
            }
        }
        if (auto result = win::deleteEntry(path, attributes); !result)
        {
            if (m_cancel.load(std::memory_order_relaxed))
            {
                return EntryResult::Cancelled;
            }
            addStructuredError(OperationErrorInfo{path, result.error().message, result.error().code, 1});
            return EntryResult::Failed;
        }
        doneBytes += elementSize;
        if (accountProgress)
        {
            m_currentFileDone.store(doneBytes, std::memory_order_relaxed);
            report(base + doneBytes);
        }
        if (honorCompletedElements)
        {
            // Only the resumable walk needs the element journal; the delete
            // phase of a copy-then-delete move has nothing left to resume.
            recordCompletedElement(path);
        }
        return EntryResult::Removed;
    };

    // The point of walking the tree here (instead of one recursive call):
    // pause/cancel are honoured between elements and between nested
    // directories, not only inside a single file's transfer.
    const auto cancelled = [this]() -> bool {
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return true;
        }
        waitPauseAware();
        return m_cancel.load(std::memory_order_relaxed);
    };

    if (cancelled())
    {
        return false;
    }

    // Paths are visited once, so an element recorded during this run is never
    // looked up again: one snapshot replaces a mutex-guarded lookup per
    // element when there is nothing restored to skip.
    bool checkCompletedElements = false;
    if (honorCompletedElements)
    {
        const std::lock_guard lock(m_completedMutex);
        checkCompletedElements = !m_completedElementSet.isEmpty();
    }

    const QFileInfo rootInfo(source);
    if (!isTraversableDirectory(rootInfo))
    {
        if (checkCompletedElements && isCompletedElement(source))
        {
            return true; // removed by a previous (restored) run
        }
        // The root is the one entry whose attributes were not listed from a
        // parent; win::deleteEntry queries them once (nullopt).
        const bool rootIsLink = rootInfo.isSymLink() || rootInfo.isJunction();
        const bool rootRegularFile = !rootInfo.isDir() && !rootIsLink;
        const std::uint64_t rootSize = static_cast<std::uint64_t>(std::max<qint64>(rootInfo.size(), 0));
        return removeEntry(source, std::nullopt, rootRegularFile, rootSize) == EntryResult::Removed;
    }

    // Depth-first walk that deletes each directory after its children
    // (post-order) in a single pass: attributes and sizes come from one
    // FindFirstFileExW listing per directory, and win::deleteEntry removes an
    // entry non-recursively (reparse points are removed as links only,
    // exactly as the recursive remover in fcwin).
    struct Frame
    {
        QString path;
        std::uint32_t attributes = win32DirectoryAttribute;
        std::vector<win::DirectoryEntry> entries;
        std::size_t next = 0;
        bool childFailed = false;
    };
    auto rootEntries = win::listDirectory(source);
    if (!rootEntries)
    {
        setCurrentFile(source);
        addStructuredError(
            OperationErrorInfo{source, rootEntries.error().message, rootEntries.error().code, 1});
        return false;
    }
    QList<Frame> stack;
    stack.append(Frame{source, win32DirectoryAttribute, std::move(*rootEntries), 0, false});
    bool anyFailure = false;
    while (!stack.isEmpty())
    {
        if (cancelled())
        {
            return false;
        }
        Frame& frame = stack.last();
        if (frame.next < frame.entries.size())
        {
            win::DirectoryEntry entry = std::move(frame.entries[frame.next++]);
            const QString childPath = joinPath(frame.path, entry.name);
            const bool traversable =
                (entry.attributes & win32DirectoryAttribute) != 0
                && (entry.attributes & win32ReparsePointAttribute) == 0;
            if (traversable)
            {
                const bool completedDirectory = checkCompletedElements && isCompletedElement(childPath);
                auto listed = win::listDirectory(childPath);
                if (!listed)
                {
                    if (!completedDirectory)
                    {
                        setCurrentFile(childPath);
                        addStructuredError(OperationErrorInfo{childPath, listed.error().message,
                                                              listed.error().code, 1});
                        anyFailure = true;
                        frame.childFailed = true;
                    }
                    // A completed directory from a previous run may already be
                    // gone; either way its removal is skipped below.
                    continue;
                }
                stack.append(Frame{childPath, entry.attributes, std::move(*listed), 0, false});
                continue;
            }
            if (checkCompletedElements && isCompletedElement(childPath))
            {
                continue;
            }
            const bool regularFile =
                (entry.attributes & (win32DirectoryAttribute | win32ReparsePointAttribute)) == 0;
            switch (removeEntry(childPath, entry.attributes, regularFile, entry.size))
            {
            case EntryResult::Cancelled:
                return false;
            case EntryResult::Failed:
                anyFailure = true;
                frame.childFailed = true;
                break;
            case EntryResult::Removed:
                break;
            }
            continue;
        }

        // Children are processed: delete the directory itself, unless one of
        // them failed (then it is not empty and its ancestors must stay too).
        const QString directoryPath = frame.path;
        const std::uint32_t directoryAttributes = frame.attributes;
        const bool childFailed = frame.childFailed;
        stack.removeLast();
        if (childFailed)
        {
            anyFailure = true;
            if (!stack.isEmpty())
            {
                stack.last().childFailed = true;
            }
            continue;
        }
        if (checkCompletedElements && isCompletedElement(directoryPath))
        {
            continue; // removed by a previous (restored) run
        }
        switch (removeEntry(directoryPath, directoryAttributes, /*regularFile=*/false, 0))
        {
        case EntryResult::Cancelled:
            return false;
        case EntryResult::Failed:
            anyFailure = true;
            if (!stack.isEmpty())
            {
                stack.last().childFailed = true;
            }
            break;
        case EntryResult::Removed:
            break;
        }
    }
    return !anyFailure;
}

bool Operation::involvesVfs() const
{
    if (win::isVfsPath(m_request.targetDirectory))
    {
        return true;
    }
    for (const QString& target : m_request.targetDirectories)
    {
        if (win::isVfsPath(target))
        {
            return true;
        }
    }
    for (const QString& source : m_request.sources)
    {
        if (win::isVfsPath(source))
        {
            return true;
        }
    }
    return false;
}

bool Operation::involvesArchive() const
{
    const auto isArchive = [](const QString& path) { return parseArchivePath(path).isArchive; };
    if (isArchive(m_request.targetDirectory))
    {
        return true;
    }
    for (const QString& target : m_request.targetDirectories)
    {
        if (isArchive(target))
        {
            return true;
        }
    }
    for (const QString& source : m_request.sources)
    {
        if (isArchive(source))
        {
            return true;
        }
    }
    return false;
}

void Operation::runVfsCopyOrMove()
{
    const bool move = m_request.type == OperationType::Move;

    QHash<QString, std::shared_ptr<win::VfsProvider>> providers;
    const std::function<std::shared_ptr<win::VfsProvider>(const QString&)> providerFor =
        [this, &providers](const QString& path) -> std::shared_ptr<win::VfsProvider> {
        const auto [authority, remainder] = win::splitVfsPath(path);
        Q_UNUSED(remainder);
        if (const auto it = providers.constFind(authority); it != providers.constEnd())
        {
            return it.value();
        }
        // Stored/session credentials are resolved inside openVfsProvider;
        // no interactive prompt happens on this worker thread.
        auto opened = win::openVfsProvider(
            path, [](const QString&) { return std::optional<win::VfsCredentials>{}; });
        if (!opened)
        {
            addStructuredError(OperationErrorInfo{path, opened.error(), 0, 1});
            return nullptr;
        }
        std::shared_ptr<win::VfsProvider> provider = std::move(*opened);
        providers.insert(authority, provider);
        return provider;
    };

    QHash<QString, std::shared_ptr<ArchiveProvider>> archiveProviders;
    const std::function<std::shared_ptr<ArchiveProvider>(const QString&)> archiveProviderFor =
        [this, &archiveProviders](const QString& archiveFile) -> std::shared_ptr<ArchiveProvider> {
        if (const auto it = archiveProviders.constFind(archiveFile); it != archiveProviders.constEnd())
        {
            return it.value();
        }
        auto opened = ArchiveProvider::open(archiveFile);
        if (!opened)
        {
            addStructuredError(OperationErrorInfo{archiveFile, opened.error(), 0, 1});
            return nullptr;
        }
        std::shared_ptr<ArchiveProvider> provider = std::move(*opened);
        archiveProviders.insert(archiveFile, provider);
        return provider;
    };

    // The archive entry addressed by an archive:// path, if it is a real
    // entry (implicit directories have none).
    const auto archiveEntryAt = [&](const QString& path) -> std::optional<ArchiveEntry> {
        const ArchiveLocation location = parseArchivePath(path);
        if (!location.isArchive)
        {
            return std::nullopt;
        }
        const std::shared_ptr<ArchiveProvider> provider = archiveProviderFor(location.archiveFile);
        if (provider == nullptr)
        {
            return std::nullopt;
        }
        QString inner = location.inner;
        if (inner.endsWith(u'/'))
        {
            inner.chop(1);
        }
        for (const ArchiveEntry& entry : provider->entries())
        {
            QString entryPath = entry.path;
            if (entryPath.endsWith(u'/'))
            {
                entryPath.chop(1);
            }
            if (entryPath == inner)
            {
                return entry;
            }
        }
        return std::nullopt;
    };

    const auto leafName = [](const QString& path) -> QString {
        if (const ArchiveLocation location = parseArchivePath(path); location.isArchive)
        {
            if (location.inner.isEmpty())
            {
                return QFileInfo(location.archiveFile).completeBaseName();
            }
            QString inner = location.inner;
            if (inner.endsWith(u'/'))
            {
                inner.chop(1);
            }
            return inner.section(u'/', -1);
        }
        return win::isVfsPath(path) ? path.section(u'/', -1) : QFileInfo(path).fileName();
    };

    // Returns whether an entry occupies `path`. VFS listing failures are
    // returned as an error (never as "absent"); an empty message means the
    // error was already recorded by providerFor(). Local paths count a
    // dangling symlink/junction as occupying its name (entryPresent).
    const std::function<std::expected<bool, QString>(const QString&)> existsAt =
        [&](const QString& path) -> std::expected<bool, QString> {
        if (!win::isVfsPath(path))
        {
            return entryPresent(path);
        }
        const std::shared_ptr<win::VfsProvider> provider = providerFor(path);
        if (provider == nullptr)
        {
            return std::unexpected(QString{});
        }
        const auto [authority, remainder] = win::splitVfsPath(path);
        Q_UNUSED(authority);
        const QString parent = remainder.left(remainder.lastIndexOf(u'/'));
        auto listed = provider->listDirectory(parent.isEmpty() ? QStringLiteral("/") : parent);
        if (!listed)
        {
            return std::unexpected(listed.error());
        }
        const QString leaf = leafName(path);
        for (const win::VfsEntryInfo& entry : *listed)
        {
            if (entry.name.compare(leaf, Qt::CaseInsensitive) == 0)
            {
                return true;
            }
        }
        return false;
    };

    // Modification time in FILETIME ticks. VFS listing failures are returned
    // as an error instead of masquerading as "timestamp 0"; a missing entry
    // (or an archive entry without a timestamp) is still 0.
    const auto modifiedTicksAt = [&](const QString& path) -> std::expected<std::int64_t, QString> {
        if (parseArchivePath(path).isArchive)
        {
            if (const auto entry = archiveEntryAt(path))
            {
                return std::int64_t{entry->modifiedTicks};
            }
            return std::int64_t{0};
        }
        if (!win::isVfsPath(path))
        {
            return fileTimeTicksFromDateTime(QFileInfo(path).lastModified());
        }
        const std::shared_ptr<win::VfsProvider> provider = providerFor(path);
        if (provider == nullptr)
        {
            return std::unexpected(QString{});
        }
        const auto [authority, remainder] = win::splitVfsPath(path);
        Q_UNUSED(authority);
        const QString parent = remainder.left(remainder.lastIndexOf(u'/'));
        auto listed = provider->listDirectory(parent.isEmpty() ? QStringLiteral("/") : parent);
        if (!listed)
        {
            return std::unexpected(listed.error());
        }
        const QString leaf = leafName(path);
        for (const win::VfsEntryInfo& entry : *listed)
        {
            if (entry.name.compare(leaf, Qt::CaseInsensitive) == 0)
            {
                return std::int64_t{entry.modifiedTicks};
            }
        }
        return std::int64_t{0};
    };

    // Best-known size of a source file for progress totals and for the
    // whole-file upload cap check (0 = unknown until streamed). VFS listing
    // failures are returned as an error, not as size 0.
    const auto entrySizeAt = [&](const QString& path) -> std::expected<std::uint64_t, QString> {
        if (parseArchivePath(path).isArchive)
        {
            if (const auto entry = archiveEntryAt(path))
            {
                return std::uint64_t{entry->size};
            }
            return std::uint64_t{0};
        }
        if (!win::isVfsPath(path))
        {
            return static_cast<std::uint64_t>(std::max<qint64>(QFileInfo(path).size(), 0));
        }
        const std::shared_ptr<win::VfsProvider> provider = providerFor(path);
        if (provider == nullptr)
        {
            return std::unexpected(QString{});
        }
        const auto [authority, remainder] = win::splitVfsPath(path);
        Q_UNUSED(authority);
        const QString parent = remainder.left(remainder.lastIndexOf(u'/'));
        auto listed = provider->listDirectory(parent.isEmpty() ? QStringLiteral("/") : parent);
        if (!listed)
        {
            return std::unexpected(listed.error());
        }
        const QString leaf = leafName(path);
        for (const win::VfsEntryInfo& entry : *listed)
        {
            if (entry.name.compare(leaf, Qt::CaseInsensitive) == 0)
            {
                return std::uint64_t{entry.size};
            }
        }
        return std::uint64_t{0};
    };

    // Streams a remote file through forEachChunk() into `hasher` (used by
    // verify-after-copy for uploads; no whole-file re-read in memory).
    const auto hashRemoteFile = [&](const QString& path, QCryptographicHash& hasher) -> std::expected<void, QString> {
        const std::shared_ptr<win::VfsProvider> provider = providerFor(path);
        if (provider == nullptr)
        {
            return std::unexpected(QStringLiteral("No provider for %1").arg(path));
        }
        const auto [authority, remainder] = win::splitVfsPath(path);
        Q_UNUSED(authority);
        bool cancelled = false;
        auto streamed = provider->forEachChunk(remainder, 0, vfsChunkBytes, [&](const QByteArray& chunk) {
            waitPauseAware();
            if (m_cancel.load(std::memory_order_relaxed))
            {
                cancelled = true;
                return false;
            }
            hasher.addData(chunk);
            return true;
        });
        if (cancelled)
        {
            return std::unexpected(QStringLiteral("cancelled"));
        }
        return streamed;
    };

    const auto makeDirAt = [&](const QString& path) -> std::expected<void, QString> {
        if (win::isVfsPath(path))
        {
            const std::shared_ptr<win::VfsProvider> provider = providerFor(path);
            if (provider == nullptr)
            {
                return std::unexpected(QStringLiteral("No provider for %1").arg(path));
            }
            const auto [authority, remainder] = win::splitVfsPath(path);
            Q_UNUSED(authority);
            return provider->makeDirectory(remainder);
        }
        if (QDir().mkpath(path))
        {
            return {};
        }
        return std::unexpected(QStringLiteral("Could not create folder: %1").arg(path));
    };

    const auto removeAt = [&](const QString& path) -> std::expected<void, QString> {
        if (win::isVfsPath(path))
        {
            const std::shared_ptr<win::VfsProvider> provider = providerFor(path);
            if (provider == nullptr)
            {
                return std::unexpected(QStringLiteral("No provider for %1").arg(path));
            }
            const auto [authority, remainder] = win::splitVfsPath(path);
            Q_UNUSED(authority);
            return provider->removePath(remainder, true);
        }
        const QFileInfo info(path);
        // Never recurse through a junction/mount point: for a link remove the
        // link itself (win::deletePath is reparse-aware), only a real
        // directory is removed with its tree.
        if (isTraversableDirectory(info))
        {
            if (QDir(path).removeRecursively())
            {
                return {};
            }
            return std::unexpected(QStringLiteral("removeRecursively failed: %1").arg(path));
        }
        auto removed = win::deletePath(path, [](std::uint64_t, std::uint64_t) { return true; });
        if (!removed)
        {
            return std::unexpected(QStringLiteral("Could not delete: %1: %2 (code %3)")
                                       .arg(path, removed.error().message)
                                       .arg(removed.error().code));
        }
        return {};
    };

    // Disposes of a target that failed verification: remove it, or rename
    // it to "<path>.fcbad" when removal fails. Returns the disposition
    // wording for the structured error.
    const auto disposeBadTarget = [&](const QString& path) -> QString {
        if (removeAt(path))
        {
            return QStringLiteral("removed the unverified target");
        }
        bool renamed = false;
        if (win::isVfsPath(path))
        {
            const std::shared_ptr<win::VfsProvider> provider = providerFor(path);
            const auto [authority, remainder] = win::splitVfsPath(path);
            Q_UNUSED(authority);
            renamed = provider != nullptr && provider->renamePath(remainder, remainder + QStringLiteral(".fcbad"));
        }
        else
        {
            renamed = QFile::rename(path, path + QStringLiteral(".fcbad"));
        }
        return renamed ? QStringLiteral("renamed the unverified target to %1.fcbad").arg(path)
                       : QStringLiteral("could not remove or rename the unverified target; it was left in place");
    };

    const auto policyFor = [&](const QString& source) -> ConflictPolicy {
        return m_request.perSourcePolicies.value(source, m_request.conflictPolicy);
    };

    // Records a resolution failure as a structured error. An empty message
    // means the error was already recorded (providerFor() reports provider
    // open failures itself); the caller still treats resolution as failed.
    const auto reportResolutionError = [this](const QString& path, const TargetResolution& resolution) {
        if (resolution.failed && !resolution.error.isEmpty())
        {
            addStructuredError(OperationErrorInfo{path, resolution.error, resolution.errorCode, 1});
        }
    };

    // Resolves a destination candidate against the conflict policy.
    // An empty target with failed == false means "skip this entry by policy";
    // failed == true means resolution could not be decided (VFS probe failed,
    // AutoRename exhausted) and callers must skip the entry WITHOUT overwriting.
    const std::function<TargetResolution(const QString&, const QString&)> resolveDst =
        [&](const QString& sourcePath, const QString& candidate) -> TargetResolution {
        const auto existing = existsAt(candidate);
        if (!existing)
        {
            return TargetResolution::failure(existing.error());
        }
        if (!*existing)
        {
            return TargetResolution::success(candidate);
        }
        const ConflictPolicy policy = policyFor(sourcePath);
        switch (policy)
        {
        case ConflictPolicy::Overwrite:
            return TargetResolution::success(candidate);
        case ConflictPolicy::Skip:
            return TargetResolution::skip();
        case ConflictPolicy::Newer:
        case ConflictPolicy::Older: {
            const auto sourceTicks = modifiedTicksAt(sourcePath);
            if (!sourceTicks)
            {
                return TargetResolution::failure(sourceTicks.error());
            }
            const auto candidateTicks = modifiedTicksAt(candidate);
            if (!candidateTicks)
            {
                return TargetResolution::failure(candidateTicks.error());
            }
            const bool take = policy == ConflictPolicy::Newer ? *sourceTicks > *candidateTicks
                                                               : *sourceTicks < *candidateTicks;
            return take ? TargetResolution::success(candidate) : TargetResolution::skip();
        }
        case ConflictPolicy::AutoRename:
        case ConflictPolicy::Ask:
            break;
        }
        const QString leaf = leafName(candidate);
        const QString directory = candidate.left(candidate.size() - leaf.size());
        const QString base = QFileInfo(leaf).completeBaseName().isEmpty() ? leaf : QFileInfo(leaf).completeBaseName();
        const QString suffix = QFileInfo(leaf).suffix();
        const QString suffixPart = suffix.isEmpty() ? QString() : u'.' + suffix;
        for (int counter = 2; counter < autoRenameLimit; ++counter)
        {
            const QString renamed = joinPath(directory, QStringLiteral("%1 (%2)%3").arg(base).arg(counter).arg(suffixPart));
            const auto renamedExists = existsAt(renamed);
            if (!renamedExists)
            {
                return TargetResolution::failure(renamedExists.error());
            }
            if (!*renamedExists)
            {
                return TargetResolution::success(renamed);
            }
        }
        return TargetResolution::failure(QStringLiteral("Could not find a unique name for %1 after %2 attempts")
                                             .arg(candidate)
                                             .arg(autoRenameLimit - 2),
                                         errorFileExists);
    };

    const std::function<bool(const QString&, const QString&, std::uint64_t)> copyEntry =
        [&](const QString& source, const QString& target, std::uint64_t sourceSizeHint) -> bool {
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return false;
        }
        waitPauseAware();
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return false;
        }
        if (isCompletedElement(source))
        {
            return true; // finished by a previous run (a directory only records
                         // itself after its whole subtree finished)
        }
        setCurrentFile(source);

        const ArchiveLocation archiveLocation = parseArchivePath(source);
        const bool sourceIsArchive = archiveLocation.isArchive;
        const bool sourceIsVfs = !sourceIsArchive && win::isVfsPath(source);

        bool isDirectory = false;
        QList<QPair<QString, std::uint64_t>> children; // (child source path, size hint)
        if (sourceIsArchive)
        {
            const std::shared_ptr<ArchiveProvider> provider = archiveProviderFor(archiveLocation.archiveFile);
            if (provider == nullptr)
            {
                return false;
            }
            QString inner = archiveLocation.inner;
            if (inner.endsWith(u'/'))
            {
                inner.chop(1);
            }
            const QString prefix = inner.isEmpty() ? QString() : inner + u'/';
            bool found = false;
            QHash<QString, std::uint64_t> childSizes;
            QStringList childOrder;
            for (const ArchiveEntry& entry : provider->entries())
            {
                QString entryPath = entry.path;
                if (entryPath.endsWith(u'/'))
                {
                    entryPath.chop(1);
                }
                if (entryPath == inner)
                {
                    found = true;
                    if (entry.isDirectory)
                    {
                        isDirectory = true;
                    }
                    if (sourceSizeHint == 0)
                    {
                        sourceSizeHint = entry.size;
                    }
                    continue;
                }
                if (!prefix.isEmpty() && !entryPath.startsWith(prefix))
                {
                    continue;
                }
                const QString remainder = entryPath.mid(prefix.size());
                const QString first = remainder.section(u'/', 0, 0);
                const QString childInner = prefix + first;
                if (!childSizes.contains(childInner))
                {
                    childOrder.append(childInner);
                    childSizes.insert(childInner, remainder == first && !entry.isDirectory ? entry.size : 0);
                }
                else if (remainder == first && !entry.isDirectory)
                {
                    childSizes[childInner] = entry.size;
                }
            }
            if (!isDirectory && !childOrder.isEmpty())
            {
                isDirectory = true; // implicit directory (no explicit entry)
            }
            if (!found && !isDirectory)
            {
                addStructuredError(OperationErrorInfo{source, source + QStringLiteral(": not found in archive"), 2, 1});
                return false;
            }
            for (const QString& childInner : childOrder)
            {
                children.append(qMakePair(makeArchivePath(archiveLocation.archiveFile, childInner),
                                          childSizes.value(childInner)));
            }
        }
        else if (sourceIsVfs)
        {
            const std::shared_ptr<win::VfsProvider> provider = providerFor(source);
            if (provider == nullptr)
            {
                return false;
            }
            const auto [authority, remainder] = win::splitVfsPath(source);
            Q_UNUSED(authority);
            if (auto listed = provider->listDirectory(remainder))
            {
                isDirectory = true;
                for (const win::VfsEntryInfo& entry : *listed)
                {
                    children.append(qMakePair(joinPath(source, entry.name), entry.size));
                }
            }
        }
        else
        {
            const QFileInfo info(source);
            if (!entryPresent(source))
            {
                addStructuredError(OperationErrorInfo{source, source + QStringLiteral(": not found"), 2, 1});
                return false;
            }
            isDirectory = isTraversableDirectory(info);
            if (isDirectory)
            {
                for (const QString& name :
                     QDir(source).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
                {
                    const QString childPath = joinPath(source, name);
                    const QFileInfo childInfo(childPath);
                    children.append(qMakePair(childPath,
                                              childInfo.isDir() ? std::uint64_t{0}
                                                                : static_cast<std::uint64_t>(
                                                                      std::max<qint64>(childInfo.size(), 0))));
                }
            }
            else if (sourceSizeHint == 0)
            {
                sourceSizeHint = static_cast<std::uint64_t>(std::max<qint64>(info.size(), 0));
            }
        }

        if (isDirectory)
        {
            const auto targetExists = existsAt(target);
            if (!targetExists)
            {
                if (!targetExists.error().isEmpty())
                {
                    addStructuredError(OperationErrorInfo{target, targetExists.error(), 0, 1});
                }
                return false; // occupancy unknown: never treat as absent and overwrite
            }
            if (!*targetExists)
            {
                if (auto made = makeDirAt(target); !made)
                {
                    addStructuredError(OperationErrorInfo{target, made.error(), 0, 1});
                    return false;
                }
                recordCreatedTarget(target);
            }
            bool ok = true;
            for (const auto& [child, childSizeHint] : children)
            {
                if (m_cancel.load(std::memory_order_relaxed))
                {
                    return false;
                }
                if (isCompletedElement(child))
                {
                    continue; // finished by a previous run; do not resolve again
                }
                const QString childLeaf = safeLeafComponent(leafName(child));
                if (childLeaf.isEmpty())
                {
                    addStructuredError(OperationErrorInfo{
                        child,
                        QStringLiteral("Refusing to copy an entry with an unsafe name: %1").arg(child),
                        0, 1});
                    ok = false;
                    continue;
                }
                const TargetResolution childResolution = resolveDst(child, joinPath(target, childLeaf));
                if (childResolution.failed)
                {
                    // Not a policy skip: the destination could not be decided,
                    // so never overwrite; the directory stays incomplete.
                    reportResolutionError(child, childResolution);
                    ok = false;
                    continue;
                }
                const QString childTarget = childResolution.target;
                if (childTarget.isEmpty())
                {
                    ++m_skippedElements;
                    recordCompletedElement(child); // the skip decision is done
                    continue; // skipped by policy
                }
                if (!copyEntry(child, childTarget, childSizeHint))
                {
                    ok = false;
                }
            }
            if (ok && !m_cancel.load(std::memory_order_relaxed))
            {
                recordCompletedElement(source);
            }
            return ok;
        }

        // ---- File leaf: streamed in chunks, never held whole in memory --
        // Download/archive/local -> local writes chunks straight to the
        // target file. Anything -> VFS streams into an exe-local spool
        // file first (progress/cancel/throttle are honest during that
        // phase), then uploads through the provider's whole-file
        // writeFile(), which is the one remaining whole-file step and the
        // only place the size cap below applies.
        const bool targetIsVfs = win::isVfsPath(target);
        std::shared_ptr<win::VfsProvider> sourceProvider;
        std::shared_ptr<ArchiveProvider> sourceArchiveProvider;
        if (sourceIsArchive)
        {
            if (const auto entry = archiveEntryAt(source); entry && entry->isSymlink)
            {
                addStructuredError(OperationErrorInfo{
                    source,
                    QStringLiteral("Symbolic link entries cannot be copied as regular files: %1").arg(source),
                    0, 1});
                return false;
            }
            sourceArchiveProvider = archiveProviderFor(archiveLocation.archiveFile);
            if (sourceArchiveProvider == nullptr)
            {
                return false; // already reported by archiveProviderFor
            }
            if (sourceSizeHint == 0)
            {
                const auto size = entrySizeAt(source);
                if (!size)
                {
                    if (!size.error().isEmpty())
                    {
                        addStructuredError(OperationErrorInfo{source, size.error(), 0, 1});
                    }
                    return false; // size probe failed: do not guess 0
                }
                sourceSizeHint = *size;
            }
        }
        else if (sourceIsVfs)
        {
            sourceProvider = providerFor(source);
            if (sourceProvider == nullptr)
            {
                return false; // already reported by providerFor
            }
            if (sourceSizeHint == 0)
            {
                const auto size = entrySizeAt(source);
                if (!size)
                {
                    if (!size.error().isEmpty())
                    {
                        addStructuredError(OperationErrorInfo{source, size.error(), 0, 1});
                    }
                    return false; // size probe failed: do not guess 0
                }
                sourceSizeHint = *size;
            }
        }

        if (targetIsVfs && sourceSizeHint > vfsWholeFileWriteCapBytes)
        {
            addStructuredError(OperationErrorInfo{
                source,
                QStringLiteral("File too large for a whole-file upload to a remote location (%1 bytes exceeds "
                               "the %2 byte provider write limit): %3")
                    .arg(sourceSizeHint)
                    .arg(vfsWholeFileWriteCapBytes)
                    .arg(source),
                0, 1});
            return false;
        }

        const auto targetExists = existsAt(target);
        if (!targetExists)
        {
            if (!targetExists.error().isEmpty())
            {
                addStructuredError(OperationErrorInfo{target, targetExists.error(), 0, 1});
            }
            return false; // occupancy unknown: do not risk overwriting the target
        }
        const bool existed = *targetExists;
        const std::uint64_t base = m_processed.load(std::memory_order_relaxed);
        m_currentFileTotal.store(sourceSizeHint, std::memory_order_relaxed);
        m_currentFileDone.store(0, std::memory_order_relaxed);

        std::optional<SpoolGuard> spool;
        std::optional<SpoolGuard> localTemp;
        QString outputPath;
        if (targetIsVfs)
        {
            auto spoolPath = makeSpoolPath();
            if (!spoolPath)
            {
                addStructuredError(OperationErrorInfo{source, spoolPath.error(), 0, 1});
                return false;
            }
            spool.emplace();
            spool->path = *spoolPath;
            outputPath = *spoolPath;
        }
        else
        {
            // Never truncate the real target: write a unique sibling and
            // rename it into place only after the transfer (and optional
            // verification) succeeded. Cancel/failure leaves the old file.
            outputPath = target + QStringLiteral(".fcpartial-")
                + QUuid::createUuid().toString(QUuid::WithoutBraces);
            localTemp.emplace();
            localTemp->path = toWin32Path(outputPath);
            const QString parent = QFileInfo(target).absolutePath();
            if (!parent.isEmpty() && !QFileInfo(parent).isDir() && !QDir().mkpath(parent))
            {
                addStructuredError(OperationErrorInfo{target,
                                                      QStringLiteral("Cannot create directory for: %1").arg(target),
                                                      0, 1});
                return false;
            }
        }

        QFile output(toWin32Path(outputPath));
        if (!output.open(QIODevice::WriteOnly | QIODevice::Truncate))
        {
            addStructuredError(OperationErrorInfo{outputPath, output.errorString(), 0, 1});
            return false;
        }

        std::optional<QCryptographicHash> hasher;
        if (m_verifyAfterCopy)
        {
            hasher.emplace(QCryptographicHash::Sha256);
        }
        std::uint64_t doneBytes = 0;
        bool cancelled = false;
        QString transferError;
        const auto acceptChunk = [&](const QByteArray& chunk) -> bool {
            if (m_cancel.load(std::memory_order_relaxed))
            {
                cancelled = true;
                return false;
            }
            waitPauseAware();
            if (m_cancel.load(std::memory_order_relaxed) || !waitForSpeedLimit(static_cast<std::uint64_t>(chunk.size())))
            {
                cancelled = m_cancel.load(std::memory_order_relaxed);
                return false;
            }
            if (output.write(chunk) != chunk.size())
            {
                transferError = outputPath + QStringLiteral(": ") + output.errorString();
                return false;
            }
            if (hasher)
            {
                hasher->addData(chunk);
            }
            doneBytes += static_cast<std::uint64_t>(chunk.size());
            m_currentFileDone.store(doneBytes, std::memory_order_relaxed);
            report(base + doneBytes);
            return true;
        };

        bool streamOk = true;
        if (sourceIsArchive)
        {
            auto streamed = sourceArchiveProvider->streamFile(
                archiveLocation.inner,
                [&](const QByteArray& chunk) -> std::expected<void, QString> {
                    if (acceptChunk(chunk))
                    {
                        return std::expected<void, QString>{};
                    }
                    return std::unexpected(transferError.isEmpty() ? QStringLiteral("cancelled") : transferError);
                },
                m_cancelSource.token(), 0, -1, static_cast<std::size_t>(vfsChunkBytes));
            if (!streamed)
            {
                if (transferError.isEmpty())
                {
                    transferError = streamed.error();
                }
                streamOk = false;
            }
        }
        else if (sourceIsVfs)
        {
            const auto [authority, remainder] = win::splitVfsPath(source);
            Q_UNUSED(authority);
            auto streamed = sourceProvider->forEachChunk(remainder, 0, vfsChunkBytes, acceptChunk);
            if (!streamed)
            {
                if (transferError.isEmpty())
                {
                    transferError = streamed.error();
                }
                streamOk = false;
            }
        }
        else
        {
            QFile input(source);
            if (!input.open(QIODevice::ReadOnly))
            {
                transferError = input.errorString();
                streamOk = false;
            }
            else
            {
                QByteArray buffer(static_cast<qsizetype>(vfsChunkBytes), Qt::Uninitialized);
                while (streamOk)
                {
                    const qint64 read = input.read(buffer.data(), buffer.size());
                    if (read < 0)
                    {
                        transferError = input.errorString();
                        streamOk = false;
                        break;
                    }
                    if (read == 0)
                    {
                        break;
                    }
                    if (!acceptChunk(QByteArray(buffer.constData(), read)))
                    {
                        streamOk = false;
                    }
                }
            }
        }

        const bool flushed = output.flush();
        output.close();
        if (streamOk && !flushed)
        {
            transferError = outputPath + QStringLiteral(": ") + output.errorString();
            streamOk = false;
        }
        cancelled = cancelled || (!streamOk && m_cancel.load(std::memory_order_relaxed));
        if (!streamOk || cancelled)
        {
            if (!targetIsVfs && !existed)
            {
                QFile::remove(toWin32Path(outputPath)); // no partial target masquerading as a result
            }
            if (!cancelled && !m_cancel.load(std::memory_order_relaxed))
            {
                addStructuredError(OperationErrorInfo{
                    source, transferError.isEmpty() ? QStringLiteral("Transfer failed: %1").arg(source) : transferError,
                    0, 1});
            }
            return false; // spool (if any) is removed by its guard
        }

        if (targetIsVfs)
        {
            if (doneBytes > vfsWholeFileWriteCapBytes)
            {
                addStructuredError(OperationErrorInfo{
                    source,
                    QStringLiteral("File too large for a whole-file upload to a remote location (%1 bytes "
                                   "exceeds the %2 byte provider write limit): %3")
                        .arg(doneBytes)
                        .arg(vfsWholeFileWriteCapBytes)
                        .arg(source),
                    0, 1});
                return false;
            }
            std::shared_ptr<win::VfsProvider> targetProvider = providerFor(target);
            if (targetProvider == nullptr)
            {
                return false; // already reported by providerFor
            }
            const auto [authority, remainder] = win::splitVfsPath(target);
            Q_UNUSED(authority);
            QFile spoolFile(toWin32Path(outputPath));
            if (!spoolFile.open(QIODevice::ReadOnly))
            {
                addStructuredError(OperationErrorInfo{outputPath, spoolFile.errorString(), 0, 1});
                return false;
            }
            const QByteArray data = spoolFile.readAll(); // bounded by the cap check above
            spoolFile.close();
            if (auto written = targetProvider->writeFile(remainder, data); !written)
            {
                addStructuredError(OperationErrorInfo{target, written.error(), 0, 1});
                return false;
            }
        }

        if (m_verifyAfterCopy && hasher)
        {
            if (m_cancel.load(std::memory_order_relaxed))
            {
                return false;
            }
            const QString sourceDigest = QString::fromLatin1(hasher->result().toHex());
            QString problem;
            QCryptographicHash targetHasher(QCryptographicHash::Sha256);
            if (targetIsVfs)
            {
                if (auto hashed = hashRemoteFile(target, targetHasher); !hashed)
                {
                    if (m_cancel.load(std::memory_order_relaxed))
                    {
                        return false;
                    }
                    problem = QStringLiteral("could not re-read target: %1").arg(hashed.error());
                }
                else if (QString::fromLatin1(targetHasher.result().toHex()) != sourceDigest)
                {
                    problem = QStringLiteral("content hash mismatch");
                }
            }
            else
            {
                // Verify the temp file, not the target: a bad copy must not
                // have replaced the existing target yet.
                const QString hashPath = localTemp ? outputPath : target;
                const auto targetHash = win::hashFile(hashPath, QLatin1String(verificationAlgorithm));
                if (!targetHash)
                {
                    problem = QStringLiteral("could not hash target: %1").arg(targetHash.error().message);
                }
                else if (*targetHash != sourceDigest)
                {
                    problem = QStringLiteral("content hash mismatch");
                }
            }
            if (!problem.isEmpty())
            {
                if (m_cancel.load(std::memory_order_relaxed))
                {
                    return false;
                }
                addStructuredError(OperationErrorInfo{
                    target,
                    QStringLiteral("Verification failed for %1: %2; %3")
                        .arg(target, problem, localTemp ? tr("the existing target was left untouched")
                                                       : disposeBadTarget(target)),
                    0, 1});
                return false;
            }
        }

        if (localTemp)
        {
            // Commit only now: the whole transfer and its verification passed.
            if (auto moved = win::moveFile(outputPath, target, {}); !moved)
            {
                addStructuredError(OperationErrorInfo{target, moved.error().message, moved.error().code, 1});
                return false;
            }
            localTemp->path.clear(); // renamed away: nothing left to remove
        }

        if (!existed)
        {
            recordCreatedTarget(target);
        }
        m_currentFileTotal.store(doneBytes, std::memory_order_relaxed);
        m_currentFileDone.store(doneBytes, std::memory_order_relaxed);
        report(base + doneBytes);
        recordCompletedElement(source);
        return true;
    };

    for (qsizetype index = 0; index < m_request.sources.size(); ++index)
    {
        const QString& source = m_request.sources.at(index);
        m_currentFileIndex.store(static_cast<int>(index), std::memory_order_relaxed);
        m_currentRootSource = source;
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        if (isCompletedSource(source))
        {
            continue;
        }
        if (parseArchivePath(source).isArchive)
        {
            // Entries leave an archive by copying/extracting; deleting the
            // entry afterwards would rewrite the whole archive, which this
            // engine never does implicitly.
            if (move)
            {
                addStructuredError(OperationErrorInfo{
                    source,
                    QStringLiteral("Moving files out of an archive is not supported (copy or extract instead): %1")
                        .arg(source),
                    50 /*ERROR_NOT_SUPPORTED*/, 1});
                continue;
            }
            if (m_request.targetDirectories.size() > 1)
            {
                addStructuredError(OperationErrorInfo{
                    source,
                    QStringLiteral("Copying archive entries to multiple targets is not supported: %1").arg(source),
                    50 /*ERROR_NOT_SUPPORTED*/, 1});
                continue;
            }
        }

        const qsizetype errorsBefore = errorCount();
        const QString sourceLeaf = safeLeafComponent(leafName(source));
        if (sourceLeaf.isEmpty())
        {
            addStructuredError(OperationErrorInfo{
                source,
                QStringLiteral("Refusing to copy an entry with an unsafe name: %1").arg(source),
                0, 1});
            continue;
        }
        const QString candidate = joinPath(m_request.targetDirectory, sourceLeaf);
        // Moving onto itself (same folder) is a no-op, mirroring the local
        // path in resolveTargetForCandidate - never auto-rename + delete.
        const TargetResolution targetResolution =
            (move && QDir::cleanPath(candidate).compare(QDir::cleanPath(source), Qt::CaseInsensitive) == 0)
                ? TargetResolution::skip()
                : resolveDst(source, candidate);
        if (targetResolution.failed)
        {
            // Not a policy skip: resolution failed (probe error or AutoRename
            // exhausted). Record the error and leave both sides untouched.
            reportResolutionError(source, targetResolution);
            continue;
        }
        const QString target = targetResolution.target;
        if (target.isEmpty())
        {
            recordCompletedSource(source); // skipped by policy
            continue;
        }
        if (isPathInside(target, source))
        {
            addStructuredError(OperationErrorInfo{
                source,
                QStringLiteral("Cannot copy or move a folder into itself: %1").arg(source), 0, 1});
            continue;
        }
        const qsizetype skipsBefore = m_skippedElements;
        const bool copied = copyEntry(source, target, 0);
        if (copied && errorCount() == errorsBefore)
        {
            if (move)
            {
                if (m_skippedElements != skipsBefore)
                {
                    addStructuredError(OperationErrorInfo{
                        source,
                        QStringLiteral("Move source was not deleted because some items were skipped by the "
                                       "conflict policy"),
                        0, 1});
                }
                else if (auto removed = removeAt(source); !removed)
                {
                    m_undoUnsafe.store(true, std::memory_order_relaxed);
                    if (!m_cancel.load(std::memory_order_relaxed))
                    {
                        addStructuredError(OperationErrorInfo{source, removed.error(), 0, 1});
                    }
                }
                else
                {
                    recordMovedPair(source, target);
                }
            }
            if (errorCount() == errorsBefore)
            {
                recordCompletedSource(source);
            }
        }
    }
}

void Operation::runVfsDelete(bool recycle)
{
    // Remote locations have no Recycle Bin. A Recycle operation must never
    // silently become a permanent deletion there (and mixed local+remote
    // Recycle operations must not permanently delete the local entries
    // either), so remote entries are refused with a structured error and
    // local entries go through the real Recycle Bin. Permanent Delete
    // removes remote trees element by element (see deleteEntry below).
    QHash<QString, std::shared_ptr<win::VfsProvider>> providers;
    const auto providerFor = [&](const QString& path) -> std::shared_ptr<win::VfsProvider> {
        const auto [authority, remainder] = win::splitVfsPath(path);
        Q_UNUSED(remainder);
        if (const auto it = providers.constFind(authority); it != providers.constEnd())
        {
            return it.value();
        }
        auto opened = win::openVfsProvider(
            path, [](const QString&) { return std::optional<win::VfsCredentials>{}; });
        if (!opened)
        {
            addStructuredError(OperationErrorInfo{path, opened.error(), 0, 1});
            return nullptr;
        }
        std::shared_ptr<win::VfsProvider> provider = std::move(*opened);
        providers.insert(authority, provider);
        return provider;
    };

    // Element-by-element permanent removal of a remote tree: pause/cancel
    // are checked before every entry, each removed entry is journaled, and
    // directories are removed non-recursively only once empty - the
    // provider-side recursive removal is never used for a whole tree.
    const std::function<bool(const QString&, std::uint64_t)> deleteEntry =
        [&](const QString& path, std::uint64_t sizeHint) -> bool {
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return false;
        }
        waitPauseAware();
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return false;
        }
        if (isCompletedElement(path))
        {
            return true; // removed by a previous (restored) run
        }
        setCurrentFile(path);
        const std::shared_ptr<win::VfsProvider> provider = providerFor(path);
        if (provider == nullptr)
        {
            return false;
        }
        const auto [authority, remainder] = win::splitVfsPath(path);
        Q_UNUSED(authority);
        if (auto listed = provider->listDirectory(remainder))
        {
            bool ok = true;
            for (const win::VfsEntryInfo& entry : *listed)
            {
                if (m_cancel.load(std::memory_order_relaxed))
                {
                    return false;
                }
                if (!deleteEntry(joinPath(path, entry.name), entry.size))
                {
                    ok = false;
                }
            }
            if (m_cancel.load(std::memory_order_relaxed) || !ok)
            {
                return false;
            }
            if (auto removed = provider->removePath(remainder, false); !removed)
            {
                if (!m_cancel.load(std::memory_order_relaxed))
                {
                    addStructuredError(OperationErrorInfo{path, removed.error(), 0, 1});
                }
                return false;
            }
            recordCompletedElement(path);
            return true;
        }
        if (auto removed = provider->removePath(remainder, false); !removed)
        {
            if (!m_cancel.load(std::memory_order_relaxed))
            {
                addStructuredError(OperationErrorInfo{path, removed.error(), 0, 1});
            }
            return false;
        }
        recordCompletedElement(path);
        if (sizeHint > 0)
        {
            m_total.fetch_add(sizeHint, std::memory_order_relaxed);
            report(m_processed.fetch_add(sizeHint, std::memory_order_relaxed) + sizeHint);
        }
        return true;
    };

    if (recycle)
    {
        // Mixed local+remote Recycle: remote entries are refused (see the
        // comment at the top), local entries are sent to the Recycle Bin in
        // one IFileOperation. No treeSize/scan-ahead: the shell does the work
        // and the undo record stays the best-effort source-only form.
        const auto finishRecycled = [&](const QString& source) {
            recordCompletedSource(source);
            // Best-effort undo record (no bin diffing in this mixed path);
            // mirrors the fallback in runDelete(true).
            recordUndoRecycleRecord(UndoRecycleRecord{source, QString()});
        };

        QStringList localSources;
        for (qsizetype index = 0; index < m_request.sources.size(); ++index)
        {
            const QString& source = m_request.sources.at(index);
            m_currentFileIndex.store(static_cast<int>(index), std::memory_order_relaxed);
            m_currentRootSource = source;
            if (m_cancel.load(std::memory_order_relaxed))
            {
                return;
            }
            waitPauseAware();
            if (m_cancel.load(std::memory_order_relaxed))
            {
                return;
            }
            if (isCompletedSource(source))
            {
                continue;
            }
            setCurrentFile(source);
            if (win::isVfsPath(source))
            {
                // Safe default: refuse rather than permanently delete. The
                // entry is not journaled as completed, so a restored
                // operation reports this again instead of skipping it.
                if (!m_cancel.load(std::memory_order_relaxed))
                {
                    addStructuredError(OperationErrorInfo{
                        source,
                        QStringLiteral("Recycle Bin is not available for remote (VFS) files; refusing to "
                                         "permanently delete: %1")
                            .arg(source),
                        50 /*ERROR_NOT_SUPPORTED*/, 1});
                }
                continue;
            }
            if (entryPresent(source))
            {
                localSources.append(source);
                continue;
            }
            if (auto result = win::recyclePaths({source}); !result)
            {
                if (!m_cancel.load(std::memory_order_relaxed))
                {
                    addStructuredError(OperationErrorInfo{source, result.error().message, result.error().code, 1});
                }
                continue;
            }
            finishRecycled(source);
        }

        if (localSources.isEmpty() || m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        m_currentFileDone.store(0, std::memory_order_relaxed);
        m_currentFileTotal.store(0, std::memory_order_relaxed);
        if (auto result = win::recyclePaths(localSources); result)
        {
            for (const QString& source : localSources)
            {
                finishRecycled(source);
            }
        }
        else
        {
            // Attribute the failure per source and still recycle the rest.
            for (const QString& source : localSources)
            {
                if (isCompletedSource(source))
                {
                    continue;
                }
                if (m_cancel.load(std::memory_order_relaxed))
                {
                    return;
                }
                waitPauseAware();
                if (m_cancel.load(std::memory_order_relaxed))
                {
                    return;
                }
                if (!entryPresent(source))
                {
                    finishRecycled(source); // moved before the batch reported the failure
                    continue;
                }
                setCurrentFile(source);
                if (auto single = win::recyclePaths({source}); !single)
                {
                    if (!m_cancel.load(std::memory_order_relaxed))
                    {
                        addStructuredError(OperationErrorInfo{source, single.error().message, single.error().code, 1});
                    }
                    continue;
                }
                finishRecycled(source);
            }
        }
        return;
    }

    for (qsizetype index = 0; index < m_request.sources.size(); ++index)
    {
        const QString& source = m_request.sources.at(index);
        m_currentFileIndex.store(static_cast<int>(index), std::memory_order_relaxed);
        m_currentRootSource = source;
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        if (isCompletedSource(source))
        {
            continue;
        }
        setCurrentFile(source);
        if (win::isVfsPath(source))
        {
            if (deleteEntry(source, 0))
            {
                recordCompletedSource(source);
            }
        }
        else
        {
            const std::uint64_t base = m_processed.load(std::memory_order_relaxed);
            std::uint64_t doneBytes = 0;
            std::uint64_t discovered = 0;
            m_currentFileDone.store(0, std::memory_order_relaxed);
            m_currentFileTotal.store(0, std::memory_order_relaxed);
            const bool removed = deleteTreeChecked(source, base, doneBytes, /*accountProgress=*/true,
                                                   /*honorCompletedElements=*/true, &discovered);
            m_currentFileDone.store(doneBytes, std::memory_order_relaxed);
            m_currentFileTotal.store(discovered, std::memory_order_relaxed);
            if (removed)
            {
                recordCompletedSource(source);
                report(base + doneBytes);
            }
        }
    }
}

void Operation::runVfsCreateDirectory()
{
    // Sources are the full paths to create. The parent must already exist
    // (providers create a single level), which holds for panel-created
    // folders inside the directory being browsed.
    QHash<QString, std::shared_ptr<win::VfsProvider>> providers;
    for (qsizetype index = 0; index < m_request.sources.size(); ++index)
    {
        const QString& source = m_request.sources.at(index);
        m_currentFileIndex.store(static_cast<int>(index), std::memory_order_relaxed);
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        setCurrentFile(source);
        if (!win::isVfsPath(source))
        {
            const bool existed = entryPresent(source);
            if (!QDir().mkpath(source))
            {
                addStructuredError(
                    OperationErrorInfo{source, source + QStringLiteral(": could not create folder"), 0, 1});
                continue;
            }
            if (!existed)
            {
                recordCreatedDirectory(source);
            }
            continue;
        }

        const auto [authority, remainder] = win::splitVfsPath(source);
        std::shared_ptr<win::VfsProvider> provider;
        if (const auto it = providers.constFind(authority); it != providers.constEnd())
        {
            provider = it.value();
        }
        else
        {
            auto opened = win::openVfsProvider(
                source, [](const QString&) { return std::optional<win::VfsCredentials>{}; });
            if (!opened)
            {
                addStructuredError(OperationErrorInfo{source, opened.error(), 0, 1});
                continue;
            }
            provider = std::shared_ptr<win::VfsProvider>(std::move(*opened));
            providers.insert(authority, provider);
        }
        if (auto made = provider->makeDirectory(remainder); !made)
        {
            addStructuredError(OperationErrorInfo{source, made.error(), 0, 1});
            continue;
        }
        recordCreatedDirectory(source);
    }
}

void Operation::runCopyOrMove()
{
    for (qsizetype index = 0; index < m_request.sources.size(); ++index)
    {
        const QString& source = m_request.sources.at(index);
        m_currentFileIndex.store(static_cast<int>(index), std::memory_order_relaxed);
        m_currentRootSource = source;
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        if (isCompletedSource(source))
        {
            continue; // already done in a previous (restored) run
        }

        const qsizetype errorsBefore = errorCount();
        const QFileInfo info(source);
        if (!entryPresent(source))
        {
            // 2 == ERROR_FILE_NOT_FOUND
            addStructuredError(OperationErrorInfo{source, source + QStringLiteral(": not found"), 2, 1});
            continue;
        }
        // Element-level completion is keyed by source path alone, so it is
        // only sound with a single destination; multi-target copies keep
        // the top-level-only journaling.
        const bool trackElements =
            m_request.type != OperationType::Copy || effectiveTargetDirectories(m_request).size() <= 1;
        for (const QString& targetDirectory : effectiveTargetDirectories(m_request))
        {
        const TargetResolution targetResolution = resolveTarget(source, info, targetDirectory);
        if (targetResolution.failed)
        {
            // AutoRename exhausted its candidates (or resolution failed): this
            // is an error, not a policy skip. Do not copy or delete the source.
            if (!targetResolution.error.isEmpty())
            {
                addStructuredError(
                    OperationErrorInfo{source, targetResolution.error, targetResolution.errorCode, 1});
            }
            continue;
        }
        QString target = targetResolution.target;
        if (!target.isEmpty())
        {
            // Resume in the same partial target: the snapshot remembers the
            // destination resolved on the first run. Without this, the
            // existing partial tree makes AutoRename pick "name (2)" and the
            // element journal (keyed by source paths under the old target)
            // never matches again.
            const QString resumeKey = source + u'\n' + targetDirectory;
            QString persistedTarget;
            {
                const std::lock_guard lock(m_resolvedTargetsMutex);
                persistedTarget = m_resolvedTargets.value(resumeKey);
            }
            const QFileInfo persistedInfo(persistedTarget);
            const bool sourceIsDirectory = isTraversableDirectory(info);
            if (!persistedTarget.isEmpty() && entryPresent(persistedTarget)
                && persistedInfo.isDir() == sourceIsDirectory)
            {
                target = persistedTarget;
            }
            else
            {
                const std::lock_guard lock(m_resolvedTargetsMutex);
                m_resolvedTargets.insert(resumeKey, target);
            }
        }
        if (target.isEmpty())
        {
            continue; // skipped by policy for this target
        }

        // A directory can never be copied or moved into itself or into one
        // of its descendants: the copy would recurse into the directory it
        // is creating and the following source deletion would then destroy
        // both the original and the copy. Reject before touching the disk.
        if (isTraversableDirectory(info) && isPathInside(target, source))
        {
            addStructuredError(OperationErrorInfo{
                source,
                (m_request.type == OperationType::Move
                     ? QStringLiteral("Cannot move a folder into itself: %1")
                     : QStringLiteral("Cannot copy a folder into itself: %1"))
                    .arg(source),
                0, 1});
            continue;
        }

        // One volume query per top-level source/target pair (cached across
        // targets of the same source); everything inside the tree reuses the
        // decision instead of asking the volume per file.
        bool crossVolumeMove = false;
        if (m_request.type == OperationType::Move)
        {
            const QString volumeKey = source + u'\n' + target;
            const auto cached = m_sameVolumeToTarget.constFind(volumeKey);
            if (cached != m_sameVolumeToTarget.constEnd())
            {
                crossVolumeMove = !cached.value();
            }
            else
            {
                const bool same = sameVolume(source, target);
                m_sameVolumeToTarget.insert(volumeKey, same);
                crossVolumeMove = !same;
            }
        }

        if (isTraversableDirectory(info))
        {
            if (m_request.type == OperationType::Move)
            {
                setCurrentFile(source);
                // A same-volume move is a rename: do not walk the tree just to
                // learn its size. The size is only needed for a real copy
                // (progress and free-space preflight), which can happen after
                // the rename below fails.
                const bool renameOnly = !crossVolumeMove;
                // A cross-volume move already knows each source's raw byte
                // count from scanAheadTotalSize(); only fall back to a tree
                // walk when the size was not scanned (a same-volume move that
                // fails and becomes a real copy).
                const auto scannedSize = m_scannedSourceSizes.constFind(source);
                const bool haveScannedSize = scannedSize != m_scannedSourceSizes.constEnd();
                std::uint64_t sourceSize =
                    renameOnly ? 0 : (haveScannedSize ? scannedSize.value() : treeSize(source));
                const std::uint64_t base = m_processed.load(std::memory_order_relaxed);
                m_currentFileDone.store(0, std::memory_order_relaxed);
                m_currentFileTotal.store(sourceSize, std::memory_order_relaxed);
                const bool throttleMove = crossVolumeMove;
                std::uint64_t lastReported = 0;
                const auto progress = [this, base, sourceSize, throttleMove, &lastReported](std::uint64_t done,
                                                                                              std::uint64_t total) {
                    if (throttleMove && done > lastReported)
                    {
                        const std::uint64_t delta = done - lastReported;
                        lastReported = done;
                        if (!waitForSpeedLimit(delta))
                        {
                            return false;
                        }
                    }
                    else
                    {
                        lastReported = std::max(lastReported, done);
                    }
                    m_currentFileDone.store(done, std::memory_order_relaxed);
                    m_currentFileTotal.store(total > 0 ? total : sourceSize, std::memory_order_relaxed);
                    report(base + done);
                    waitPauseAware();
                    return !m_cancel.load(std::memory_order_relaxed);
                };
                if (auto result = win::moveFile(source, target, progress); !result)
                {
                    if (m_cancel.load(std::memory_order_relaxed))
                    {
                        return;
                    }
                    // The rename failed (cross-volume directory moves are not
                    // handled by the Win32 API, and a merge into an existing
                    // target also needs the fallback): only now pay for the
                    // scan and the free-space check that the fast path skipped.
                    if (sourceSize == 0)
                    {
                        // A same-volume move skipped the size (renameOnly);
                        // if its rename failed it becomes a real copy, so use
                        // the scanned size when available instead of walking
                        // the tree again.
                        sourceSize = haveScannedSize ? scannedSize.value() : treeSize(source);
                        m_currentFileTotal.store(sourceSize, std::memory_order_relaxed);
                    }
                    const FreeSpaceStatus freeSpace = checkFreeSpace(sourceSize, target);
                    if (freeSpace == FreeSpaceStatus::NotEnough)
                    {
                        addStructuredError(OperationErrorInfo{
                            target,
                            QStringLiteral("Not enough free space on target drive: %1 needs %2 bytes")
                                .arg(target)
                                .arg(sourceSize),
                            0, 1});
                        continue;
                    }
                    // Unknown availability (unready volume / negative query)
                    // does not block the fallback: the rename was already
                    // attempted and the copy still reports a real error if it
                    // runs out of space.
                    // Fall back to copy + delete.
                    const bool targetExisted = entryPresent(target);
                    if (!QDir().mkpath(target))
                    {
                        addStructuredError(OperationErrorInfo{target,
                                                              QStringLiteral("Cannot create directory: %1").arg(target),
                                                              0, 1});
                        continue;
                    }
                    const qsizetype copyErrorsBefore = errorCount();
                    const qsizetype skipsBefore = m_skippedElements;
                    copyTree(source, target, trackElements, crossVolumeMove, /*targetIsFresh=*/!targetExisted);
                    if (m_cancel.load(std::memory_order_relaxed))
                    {
                        return;
                    }
                    if (errorCount() != copyErrorsBefore || m_skippedElements != skipsBefore)
                    {
                        // The copy is incomplete (or conflict-skipped): deleting
                        // the source now would lose those files.
                        addStructuredError(OperationErrorInfo{
                            source,
                            QStringLiteral("Move source was not deleted because the copy to %1 was incomplete or "
                                           "some items were skipped")
                                .arg(target),
                            0, 1});
                        continue;
                    }
                    std::uint64_t deletedBytes = 0;
                    if (!deleteTreeChecked(source, 0, deletedBytes, /*accountProgress=*/false,
                                           /*honorCompletedElements=*/false))
                    {
                        // The copy exists but the source is partially gone:
                        // recycling the copy through undo would lose those
                        // already-deleted source files.
                        m_undoUnsafe.store(true, std::memory_order_relaxed);
                        if (!m_cancel.load(std::memory_order_relaxed))
                        {
                            addStructuredError(OperationErrorInfo{
                                source,
                                QStringLiteral("Copied to %1 but could not delete the source").arg(target),
                                0, 1});
                        }
                        if (m_cancel.load(std::memory_order_relaxed))
                        {
                            return;
                        }
                    }
                    else
                    {
                        recordMovedPair(source, target);
                    }
                }
                else
                {
                    recordMovedPair(source, target);
                    if (sourceSize > 0)
                    {
                        m_currentFileDone.store(sourceSize, std::memory_order_relaxed);
                        m_currentFileTotal.store(sourceSize, std::memory_order_relaxed);
                        report(base + sourceSize);
                    }
                }
            }
            else
            {
                const bool existed = entryPresent(target);
                if (!QDir().mkpath(target))
                {
                    // Previously swallowed here: for an empty source tree the
                    // operation then reported success with nothing created.
                    addStructuredError(OperationErrorInfo{target,
                                                          QStringLiteral("Cannot create directory: %1").arg(target),
                                                          0, 1});
                    continue; // next target directory, if any
                }
                if (!existed)
                {
                    recordCreatedTarget(target);
                }
                copyTree(source, target, trackElements, crossVolumeMove, /*targetIsFresh=*/!existed);
            }
        }
        else
        {
            copyOneFile(source, target, true,
                        static_cast<std::uint64_t>(std::max<qint64>(info.size(), 0)), crossVolumeMove);
        }
        } // effective targets

        if (!m_cancel.load(std::memory_order_relaxed) && errorCount() == errorsBefore)
        {
            recordCompletedSource(source);
        }
    }
}

void Operation::runDelete(bool recycle)
{
    if (recycle)
    {
        // Snapshot the bin first so the items this operation adds afterwards
        // can be matched for a later undo (best effort).
        const auto before = win::listRecycleBinItems();
        QSet<QString> beforeNames;
        if (before)
        {
            for (const win::RecycledItem& item : *before)
            {
                if (!item.parsingName.isEmpty())
                {
                    beforeNames.insert(item.parsingName);
                }
            }
        }

        // All sources go through one IFileOperation (one shell round trip)
        // instead of one per source; no treeSize and no scan-ahead, because
        // the post-call bin listing reports what was actually recycled and
        // its item sizes feed the final progress.
        QStringList presentSources;
        QStringList recycledSources;
        const auto markRecycled = [&](const QString& source) {
            recycledSources.append(source);
            recordCompletedSource(source);
        };

        for (qsizetype index = 0; index < m_request.sources.size(); ++index)
        {
            const QString& source = m_request.sources.at(index);
            m_currentFileIndex.store(static_cast<int>(index), std::memory_order_relaxed);
            if (m_cancel.load(std::memory_order_relaxed))
            {
                break;
            }
            waitPauseAware();
            if (m_cancel.load(std::memory_order_relaxed))
            {
                break;
            }
            if (isCompletedSource(source))
            {
                continue;
            }
            m_currentRootSource = source;
            setCurrentFile(source);
            if (entryPresent(source))
            {
                presentSources.append(source);
                continue;
            }
            // A missing source is reported on its own instead of spoiling the
            // batch for every other entry.
            if (auto result = win::recyclePaths({source}); !result)
            {
                if (!m_cancel.load(std::memory_order_relaxed))
                {
                    addStructuredError(OperationErrorInfo{source, result.error().message, result.error().code, 1});
                }
                continue;
            }
            markRecycled(source);
        }

        if (!presentSources.isEmpty() && !m_cancel.load(std::memory_order_relaxed))
        {
            m_currentFileDone.store(0, std::memory_order_relaxed);
            m_currentFileTotal.store(0, std::memory_order_relaxed);
            if (auto result = win::recyclePaths(presentSources); result)
            {
                for (const QString& source : presentSources)
                {
                    markRecycled(source);
                }
            }
            else
            {
                // An entry failed inside the batch (or the shell queued
                // nothing): retry per source so the failure is attributed and
                // the remaining entries still get recycled. Entries the batch
                // already moved are no longer present.
                for (const QString& source : presentSources)
                {
                    if (isCompletedSource(source))
                    {
                        continue;
                    }
                    if (m_cancel.load(std::memory_order_relaxed))
                    {
                        break;
                    }
                    waitPauseAware();
                    if (m_cancel.load(std::memory_order_relaxed))
                    {
                        break;
                    }
                    if (!entryPresent(source))
                    {
                        markRecycled(source);
                        continue;
                    }
                    setCurrentFile(source);
                    if (auto single = win::recyclePaths({source}); !single)
                    {
                        if (!m_cancel.load(std::memory_order_relaxed))
                        {
                            addStructuredError(
                                OperationErrorInfo{source, single.error().message, single.error().code, 1});
                        }
                        continue;
                    }
                    markRecycled(source);
                }
            }
        }

        if (!recycledSources.isEmpty())
        {
            QList<UndoRecycleRecord> records;
            std::uint64_t recycledBytes = 0;
            const auto after = win::listRecycleBinItems();
            if (before && after)
            {
                for (const win::RecycledItem& item : *after)
                {
                    if (!item.parsingName.isEmpty() && !beforeNames.contains(item.parsingName))
                    {
                        records.append(UndoRecycleRecord{item.originalPath, item.parsingName});
                        recycledBytes += item.size;
                    }
                }
            }
            if (records.isEmpty())
            {
                // Listing failed (or matched nothing): keep the source paths so
                // an undo can still look the items up by original location.
                for (const QString& source : recycledSources)
                {
                    records.append(UndoRecycleRecord{source, QString()});
                }
            }
            for (const UndoRecycleRecord& record : records)
            {
                recordUndoRecycleRecord(record);
            }
            if (!m_cancel.load(std::memory_order_relaxed))
            {
                m_total.store(recycledBytes, std::memory_order_relaxed);
                m_currentFileTotal.store(recycledBytes, std::memory_order_relaxed);
                m_currentFileDone.store(recycledBytes, std::memory_order_relaxed);
                report(recycledBytes);
            }
        }
        else if (!m_cancel.load(std::memory_order_relaxed))
        {
            report(m_total.load(std::memory_order_relaxed));
        }
        return;
    }

    for (qsizetype index = 0; index < m_request.sources.size(); ++index)
    {
        const QString& source = m_request.sources.at(index);
        m_currentFileIndex.store(static_cast<int>(index), std::memory_order_relaxed);
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        if (isCompletedSource(source))
        {
            continue;
        }
        m_currentRootSource = source;
        setCurrentFile(source);
        const std::uint64_t base = m_processed.load(std::memory_order_relaxed);
        std::uint64_t doneBytes = 0;
        std::uint64_t discovered = 0;
        m_currentFileDone.store(0, std::memory_order_relaxed);
        m_currentFileTotal.store(0, std::memory_order_relaxed);
        // Element-by-element: pause/cancel are honoured between entries and
        // nested directories (deleteTreeChecked), attributes/sizes come from
        // the listing instead of a separate treeSize/scan-ahead, and each
        // removed element is journaled for resume.
        const bool removed = deleteTreeChecked(source, base, doneBytes, /*accountProgress=*/true,
                                               /*honorCompletedElements=*/true, &discovered);
        m_currentFileDone.store(doneBytes, std::memory_order_relaxed);
        m_currentFileTotal.store(discovered, std::memory_order_relaxed);
        if (removed)
        {
            recordCompletedSource(source);
            report(base + doneBytes);
        }
    }
}

void Operation::runCreateDirectory()
{
    for (qsizetype index = 0; index < m_request.sources.size(); ++index)
    {
        const QString& source = m_request.sources.at(index);
        m_currentFileIndex.store(static_cast<int>(index), std::memory_order_relaxed);
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        setCurrentFile(source);
        const bool existed = entryPresent(source);
        if (!QDir().mkpath(source))
        {
            addStructuredError(OperationErrorInfo{source, source + QStringLiteral(": could not create folder"), 0, 1});
        }
        else if (!existed)
        {
            recordCreatedDirectory(source);
        }
    }
}

void Operation::runWipe()
{
    for (qsizetype index = 0; index < m_request.sources.size(); ++index)
    {
        const QString& source = m_request.sources.at(index);
        m_currentFileIndex.store(static_cast<int>(index), std::memory_order_relaxed);
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        setCurrentFile(source);
        const std::uint64_t sourceSize = static_cast<std::uint64_t>(std::max<qint64>(QFileInfo(source).size(), 0));
        const std::uint64_t base = m_processed.load(std::memory_order_relaxed);
        const auto progress = [this, base, sourceSize](std::uint64_t done, std::uint64_t total) {
            m_currentFileDone.store(done, std::memory_order_relaxed);
            m_currentFileTotal.store(total > 0 ? total : sourceSize, std::memory_order_relaxed);
            report(base + done);
            waitPauseAware();
            return !m_cancel.load(std::memory_order_relaxed);
        };
        m_currentFileDone.store(0, std::memory_order_relaxed);
        m_currentFileTotal.store(sourceSize, std::memory_order_relaxed);
        if (auto result = win::wipeFile(source, progress); !result)
        {
            if (!m_cancel.load(std::memory_order_relaxed))
            {
                addStructuredError(OperationErrorInfo{source, result.error().message, result.error().code, 1});
            }
        }
        else
        {
            m_currentFileDone.store(sourceSize, std::memory_order_relaxed);
            report(base + sourceSize);
        }
    }
}

void Operation::runSplit()
{
    const QString source = m_request.sources.value(0);
    const std::uint64_t partSize = m_request.option;
    if (source.isEmpty() || partSize == 0)
    {
        addError(tr("Split needs a file and a part size"));
        return;
    }
    QFile input(source);
    if (!input.open(QIODevice::ReadOnly))
    {
        addError(source + QStringLiteral(": ") + input.errorString());
        return;
    }
    setCurrentFile(source);
    m_currentFileTotal.store(m_total.load(std::memory_order_relaxed), std::memory_order_relaxed);

    constexpr std::uint64_t bufferSize = 1024 * 1024;
    QByteArray buffer(static_cast<qsizetype>(std::min(bufferSize, partSize)), Qt::Uninitialized);
    std::uint64_t written = 0;
    int partIndex = 1;
    while (!input.atEnd())
    {
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        const QString finalPath = partPath(source, partIndex);
        const bool partExisted = entryPresent(finalPath);
        if (partExisted && m_request.conflictPolicy != ConflictPolicy::Overwrite)
        {
            // Never leave a half-written or silently mixed part set behind.
            addStructuredError(OperationErrorInfo{
                finalPath, tr("Split part already exists: %1").arg(finalPath), 0, 1});
            return;
        }
        // Write to a unique temp and only rename it into place when complete:
        // cancelling must not leave an unjournaled partial part behind.
        const QString tempPath = finalPath + QStringLiteral(".fcpart-")
            + QUuid::createUuid().toString(QUuid::WithoutBraces);
        SpoolGuard tempGuard{tempPath};
        QFile part(toWin32Path(tempPath));
        if (!part.open(QIODevice::WriteOnly | QIODevice::Truncate))
        {
            addError(tempPath + QStringLiteral(": ") + part.errorString());
            return;
        }
        std::uint64_t partWritten = 0;
        while (partWritten < partSize && !input.atEnd())
        {
            if (m_cancel.load(std::memory_order_relaxed))
            {
                return;
            }
            waitPauseAware();
            const auto toRead = static_cast<qint64>(
                std::min(static_cast<std::uint64_t>(buffer.size()), partSize - partWritten));
            const qint64 read = input.read(buffer.data(), toRead);
            if (read <= 0)
            {
                break;
            }
            if (!waitForSpeedLimit(static_cast<std::uint64_t>(read)))
            {
                return; // cancelled while throttled: temp is removed by the guard
            }
            if (part.write(buffer.constData(), read) != read)
            {
                addError(tempPath + QStringLiteral(": write failed"));
                return;
            }
            partWritten += static_cast<std::uint64_t>(read);
            written += static_cast<std::uint64_t>(read);
            m_currentFileDone.store(written, std::memory_order_relaxed);
            report(written);
        }
        if (!part.flush() || part.error() != QFileDevice::NoError)
        {
            addError(tempPath + QStringLiteral(": ") + part.errorString());
            return;
        }
        part.close();

        QString backupPath;
        if (partExisted)
        {
            backupPath = undoBackupPathFor(finalPath);
            if (!QFile::rename(toWin32Path(finalPath), toWin32Path(backupPath)))
            {
                addError(finalPath + QStringLiteral(": cannot move the existing part aside"));
                return;
            }
            recordUndoBackupRecord({finalPath, backupPath});
        }
        if (!QFile::rename(toWin32Path(tempPath), toWin32Path(finalPath)))
        {
            if (!backupPath.isEmpty())
            {
                QFile::rename(toWin32Path(backupPath), toWin32Path(finalPath));
                removeUndoBackupRecord(finalPath);
            }
            addError(finalPath + QStringLiteral(": cannot commit the new part"));
            return;
        }
        tempGuard.path.clear();
        if (!partExisted)
        {
            recordCreatedTarget(finalPath);
        }
        ++partIndex;
    }
}

void Operation::runCombine()
{
    const QString firstPart = m_request.sources.value(0);
    if (!firstPart.endsWith(QStringLiteral(".001"), Qt::CaseInsensitive))
    {
        addError(tr("Select the first part (.001)"));
        return;
    }
    const QString base = firstPart.left(firstPart.size() - 4);
    QString target = base;
    if (entryPresent(target))
    {
        target = base + QStringLiteral(".combined");
    }
    const bool targetExisted = entryPresent(target);
    if (targetExisted && m_request.conflictPolicy != ConflictPolicy::Overwrite)
    {
        addStructuredError(OperationErrorInfo{
            target, tr("Combine target already exists: %1").arg(target), 0, 1});
        return;
    }
    // Assemble into a temp file: cancelling or running out of disk must not
    // truncate a pre-existing target (the old code opened it with WriteOnly).
    const QString tempPath = target + QStringLiteral(".fcpart-")
        + QUuid::createUuid().toString(QUuid::WithoutBraces);
    SpoolGuard tempGuard{tempPath};
    QFile output(toWin32Path(tempPath));
    if (!output.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        addError(tempPath + QStringLiteral(": ") + output.errorString());
        return;
    }
    setCurrentFile(target);
    m_currentFileTotal.store(m_total.load(std::memory_order_relaxed), std::memory_order_relaxed);

    std::uint64_t written = 0;
    for (int index = 1;; ++index)
    {
        QFile part(partPath(base, index));
        if (!part.open(QIODevice::ReadOnly))
        {
            break; // no more parts
        }
        while (!part.atEnd())
        {
            if (m_cancel.load(std::memory_order_relaxed))
            {
                return;
            }
            waitPauseAware();
            const QByteArray chunk = part.read(1024 * 1024);
            if (chunk.isEmpty())
            {
                break;
            }
            if (!waitForSpeedLimit(static_cast<std::uint64_t>(chunk.size())))
            {
                return; // cancelled while throttled
            }
            if (output.write(chunk) != chunk.size())
            {
                addError(tempPath + QStringLiteral(": write failed"));
                return;
            }
            written += static_cast<std::uint64_t>(chunk.size());
            m_currentFileDone.store(written, std::memory_order_relaxed);
            report(written);
        }
    }
    if (!output.flush() || output.error() != QFileDevice::NoError)
    {
        addError(tempPath + QStringLiteral(": ") + output.errorString());
        return;
    }
    output.close();

    QString backupPath;
    if (targetExisted)
    {
        backupPath = undoBackupPathFor(target);
        if (!QFile::rename(toWin32Path(target), toWin32Path(backupPath)))
        {
            addError(target + QStringLiteral(": cannot move the existing target aside"));
            return;
        }
        recordUndoBackupRecord({target, backupPath});
    }
    if (!QFile::rename(toWin32Path(tempPath), toWin32Path(target)))
    {
        if (!backupPath.isEmpty())
        {
            QFile::rename(toWin32Path(backupPath), toWin32Path(target));
            removeUndoBackupRecord(target);
        }
        addError(target + QStringLiteral(": cannot commit the combined file"));
        return;
    }
    tempGuard.path.clear();
    if (!targetExisted)
    {
        recordCreatedTarget(target);
    }
}

void Operation::runExtract()
{
    QString currentArchive;
    std::shared_ptr<ArchiveProvider> provider;
    for (const QString& source : m_request.sources)
    {
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        const ArchiveLocation location = parseArchivePath(source);
        if (!location.isArchive)
        {
            addError(source + QStringLiteral(": not an archive path"));
            continue;
        }
        if (location.archiveFile != currentArchive)
        {
            currentArchive = location.archiveFile;
            provider.reset();
            auto opened = ArchiveProvider::open(currentArchive);
            if (!opened)
            {
                addError(opened.error());
                continue;
            }
            provider = *opened;
        }
        if (provider == nullptr)
        {
            continue;
        }
        setCurrentFile(source);
        // Streaming extraction (no whole-entry memory cap in the provider):
        // progress arrives per chunk, so pause, cancellation (via the
        // cancel token) and the speed limit are honoured between chunks.
        ExtractOptions options;
        options.cancel = m_cancelSource.token();
        options.chunkSizeBytes = static_cast<std::size_t>(vfsChunkBytes);
        options.conflictPolicy = defaultExtractPolicy(m_request.conflictPolicy);
        // Per-source policies are keyed by the archive:// path of the selected
        // entry; a conflict deeper in the tree first tries its own path, then
        // the selected root it was extracted from.
        options.resolveConflict = [this, &location, &currentArchive](const ExtractConflict& conflict) {
            ConflictPolicy policy = m_request.conflictPolicy;
            const QString entryKey = makeArchivePath(currentArchive, conflict.entryPath);
            const auto entryPolicy = m_request.perSourcePolicies.constFind(entryKey);
            if (entryPolicy != m_request.perSourcePolicies.constEnd())
            {
                policy = entryPolicy.value();
            }
            else
            {
                const auto sourcePolicy =
                    m_request.perSourcePolicies.constFind(makeArchivePath(currentArchive, location.inner));
                if (sourcePolicy != m_request.perSourcePolicies.constEnd())
                {
                    policy = sourcePolicy.value();
                }
            }
            return extractPolicyFor(policy, conflict);
        };
        options.journal = [this](const ExtractJournalEntry& entry) {
            switch (entry.kind)
            {
            case ExtractJournalEntry::Kind::Created:
                if (entry.isDirectory)
                {
                    recordCreatedDirectory(entry.path);
                }
                else
                {
                    recordCreatedTarget(entry.path);
                }
                break;
            case ExtractJournalEntry::Kind::Replaced:
                recordUndoBackupRecord(UndoBackupRecord{entry.path, entry.backupPath});
                break;
            case ExtractJournalEntry::Kind::Restored:
                removeUndoBackupRecord(entry.path);
                break;
            }
        };
        const std::uint64_t processedBase = m_processed.load(std::memory_order_relaxed);
        std::uint64_t lastBytesDone = 0;
        options.progress = [this, processedBase, &lastBytesDone](const ArchiveProgress& progress) {
            if (!progress.currentPath.isEmpty())
            {
                setCurrentFile(progress.currentPath);
            }
            const std::uint64_t delta =
                progress.bytesDone >= lastBytesDone ? progress.bytesDone - lastBytesDone : 0;
            lastBytesDone = progress.bytesDone;
            if (delta > 0)
            {
                waitForSpeedLimit(delta);
            }
            else
            {
                waitPauseAware();
            }
            m_currentFileDone.store(progress.bytesDone, std::memory_order_relaxed);
            if (progress.bytesTotal > 0)
            {
                m_currentFileTotal.store(progress.bytesTotal, std::memory_order_relaxed);
            }
            report(processedBase + progress.bytesDone);
        };
        auto result = provider->extractWithReport(location.inner, m_request.targetDirectory, options);
        if (!result)
        {
            if (!m_cancel.load(std::memory_order_relaxed))
            {
                addError(result.error());
            }
            continue;
        }
        // Surface problems with the selected entries (open-time warnings
        // for unrelated entries are not this operation's failure).
        const QString innerPrefix = location.inner.isEmpty() ? QString() : location.inner + u'/';
        for (const ArchiveWarning& warning : result->warnings)
        {
            const QString warningPath = warning.path.endsWith(u'/') ? warning.path.left(warning.path.size() - 1)
                                                                     : warning.path;
            const bool inSelection =
                innerPrefix.isEmpty() || warningPath == location.inner || warningPath.startsWith(innerPrefix);
            const bool isSkipped = result->skippedPaths.contains(warning.path);
            if ((inSelection || isSkipped) && !m_cancel.load(std::memory_order_relaxed))
            {
                addStructuredError(OperationErrorInfo{warning.path, warning.reason, 0, 1});
            }
        }
        if (!result->skippedPaths.isEmpty() && result->warnings.empty()
            && !m_cancel.load(std::memory_order_relaxed))
        {
            addStructuredError(OperationErrorInfo{
                source,
                QStringLiteral("Extraction skipped %1 entr%2")
                    .arg(result->skippedPaths.size())
                    .arg(result->skippedPaths.size() == 1 ? QStringLiteral("y") : QStringLiteral("ies")),
                0, 1});
        }
    }
}

void Operation::runSetAttributes()
{
    const bool applyAttributes = m_request.attributeSetMask != 0 || m_request.attributeClearMask != 0;
    const bool applyTimes = m_request.times.created.has_value() || m_request.times.modified.has_value() ||
                            m_request.times.accessed.has_value();

    for (qsizetype index = 0; index < m_request.sources.size(); ++index)
    {
        const QString& source = m_request.sources.at(index);
        m_currentFileIndex.store(static_cast<int>(index), std::memory_order_relaxed);
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        if (isCompletedSource(source))
        {
            continue;
        }
        setCurrentFile(source);
        const std::uint64_t sourceSize = treeSize(source);
        m_currentFileDone.store(0, std::memory_order_relaxed);
        m_currentFileTotal.store(sourceSize, std::memory_order_relaxed);

        const auto current = win::getPathAttributes(source);
        if (!current)
        {
            if (!m_cancel.load(std::memory_order_relaxed))
            {
                addStructuredError(OperationErrorInfo{source, current.error().message, current.error().code, 1});
            }
            continue;
        }
        // Journal the previous state before touching anything, so an undo can
        // restore it exactly.
        recordUndoAttributeRecord(UndoAttributeRecord{source, current->attributes, current->times});

        bool ok = true;
        if (applyAttributes)
        {
            if (auto result = win::setFileAttributes(source, m_request.attributeSetMask, m_request.attributeClearMask);
                !result)
            {
                ok = false;
                if (!m_cancel.load(std::memory_order_relaxed))
                {
                    addStructuredError(OperationErrorInfo{source, result.error().message, result.error().code, 1});
                }
            }
        }
        if (applyTimes)
        {
            if (auto result = win::setFileTimes(source, m_request.times); !result)
            {
                ok = false;
                if (!m_cancel.load(std::memory_order_relaxed))
                {
                    addStructuredError(OperationErrorInfo{source, result.error().message, result.error().code, 1});
                }
            }
        }

        if (ok && !m_cancel.load(std::memory_order_relaxed))
        {
            recordCompletedSource(source);
            m_currentFileDone.store(sourceSize, std::memory_order_relaxed);
            report(m_processed.load(std::memory_order_relaxed) + sourceSize);
        }
    }
}

void Operation::failAfterException(const QString& message)
{
    const OperationStatus current = m_status.load(std::memory_order_relaxed);
    if (current == OperationStatus::Succeeded || current == OperationStatus::Failed
        || current == OperationStatus::Cancelled)
    {
        return; // run() already finished; never emit finished twice
    }
    addStructuredError(OperationErrorInfo{{}, QStringLiteral("Unexpected error: %1").arg(message), 0, 1});
    noteRunFinished();
    setStatus(OperationStatus::Failed);
    emit progressChanged();
    emit finished();
}

void Operation::run()
{
    noteRunStarted();
    setStatus(m_pause.load(std::memory_order_relaxed) ? OperationStatus::Paused : OperationStatus::Running);
    std::uint64_t total = 0;
    if (m_request.type == OperationType::Combine)
    {
        total = partsTotalSize(m_request.sources.value(0));
    }
    else
    {
        // A Move whose sources and target are on the same volume is a pure
        // rename: no bytes move, so the recursive scan-ahead (and its total)
        // would be wasted work. Its progress is indeterminate (total stays 0).
        const bool sameVolumeMove =
            m_request.type == OperationType::Move && !involvesVfs() && !involvesArchive()
            && !m_request.targetDirectory.isEmpty()
            && std::all_of(m_request.sources.cbegin(), m_request.sources.cend(), [this](const QString& source) {
                   return sameVolume(source, m_request.targetDirectory);
               });
        // Delete/Recycle discover the tree while removing it (the denominator
        // grows from the listing), so a whole-tree scan-ahead beforehand would
        // be a redundant second walk.
        const bool discoversWhileDeleting =
            m_request.type == OperationType::Delete || m_request.type == OperationType::Recycle;
        if (!sameVolumeMove && !discoversWhileDeleting)
        {
            // Scan ahead first: the total is known (and shown) before any byte
            // moves, and cancelling during the scan aborts cleanly.
            const std::optional<std::uint64_t> scanned = scanAheadTotalSize();
            if (!scanned)
            {
                noteRunFinished();
                setStatus(OperationStatus::Cancelled);
                emit progressChanged();
                emit finished();
                return;
            }
            total = *scanned;
        }
    }
    m_total.store(total, std::memory_order_relaxed);
    emit progressChanged();

    // Free-space preflight for the operations that create new bytes on the
    // target volume. Moves only need room when crossing volumes; extraction
    // sizes are not known upfront and are skipped.
    QList<QPair<QString, std::uint64_t>> spaceChecks;
    switch (m_request.type)
    {
    case OperationType::Copy: {
        const QStringList targets = effectiveTargetDirectories(m_request);
        const std::uint64_t perTargetBytes =
            targets.isEmpty() ? total : total / static_cast<std::uint64_t>(qMax(1, targets.size()));
        for (const QString& target : targets)
        {
            if (!target.isEmpty())
            {
                spaceChecks.append({target, perTargetBytes});
            }
        }
        break;
    }
    case OperationType::Split:
        if (!m_request.sources.isEmpty())
        {
            spaceChecks.append({QFileInfo(m_request.sources.constFirst()).absolutePath(), total});
        }
        break;
    case OperationType::Combine:
        if (!m_request.sources.isEmpty())
        {
            spaceChecks.append({QFileInfo(m_request.sources.constFirst()).absolutePath(), total});
        }
        break;
    case OperationType::Move:
        if (!m_request.targetDirectory.isEmpty())
        {
            // Same volume test as the rename fast path (QStorageInfo root):
            // crossing volumes is the only case that needs room on the target.
            const bool crossVolume =
                std::any_of(m_request.sources.cbegin(), m_request.sources.cend(), [this](const QString& source) {
                    return !sameVolume(source, m_request.targetDirectory);
                });
            if (crossVolume)
            {
                spaceChecks.append({m_request.targetDirectory, total});
            }
        }
        break;
    default:
        break;
    }

    if (!involvesVfs())
    {
        for (const auto& [neededDirectory, neededBytes] : spaceChecks)
        {
            if (neededBytes == 0 || neededDirectory.isEmpty())
            {
                continue;
            }
            const FreeSpaceStatus freeSpace = checkFreeSpace(neededBytes, neededDirectory);
            if (freeSpace == FreeSpaceStatus::Enough)
            {
                continue;
            }
            if (freeSpace == FreeSpaceStatus::NotEnough)
            {
                addStructuredError(OperationErrorInfo{neededDirectory,
                                                      QStringLiteral("Not enough free space on target drive: %1 needs %2 bytes")
                                                          .arg(neededDirectory)
                                                          .arg(neededBytes),
                                                      0, 1});
            }
            else
            {
                // Unknown is not a successful preflight: starting a copy on a
                // volume whose free space cannot be queried risks a partial
                // target after ERROR_DISK_FULL.
                addStructuredError(OperationErrorInfo{
                    neededDirectory,
                    QStringLiteral("Cannot determine free space on target drive (preflight failed): %1 needs %2 bytes")
                        .arg(neededDirectory)
                        .arg(neededBytes),
                    0, 1});
            }
            noteRunFinished();
            setStatus(OperationStatus::Failed);
            emit progressChanged();
            emit finished();
            return;
        }
    }

    if (involvesVfs() && m_request.type != OperationType::Copy && m_request.type != OperationType::Move
        && m_request.type != OperationType::Delete && m_request.type != OperationType::Recycle
        && m_request.type != OperationType::CreateDirectory)
    {
        addStructuredError(OperationErrorInfo{
            m_request.sources.isEmpty() ? m_request.targetDirectory : m_request.sources.constFirst(),
            QStringLiteral("This operation is not supported for remote files"), 0, 1});
    }
    else
    switch (m_request.type)
    {
    case OperationType::Copy:
    case OperationType::Move: {
        const auto targetIsArchive = [](const QString& path) { return parseArchivePath(path).isArchive; };
        QStringList archiveTargets;
        if (targetIsArchive(m_request.targetDirectory))
        {
            archiveTargets.append(m_request.targetDirectory);
        }
        for (const QString& target : m_request.targetDirectories)
        {
            if (targetIsArchive(target))
            {
                archiveTargets.append(target);
            }
        }
        if (!archiveTargets.isEmpty())
        {
            addStructuredError(OperationErrorInfo{
                archiveTargets.constFirst(),
                QStringLiteral("Cannot copy or move files into an archive: %1").arg(archiveTargets.constFirst()),
                50 /*ERROR_NOT_SUPPORTED*/, 1});
        }
        else if (involvesVfs() || involvesArchive())
        {
            // Streaming engine for VFS and archive:// sources (downloads,
            // archive entries and spools stream chunk by chunk).
            runVfsCopyOrMove();
        }
        else
        {
            runCopyOrMove();
        }
        break;
    }
    case OperationType::Delete:
        if (involvesVfs())
        {
            runVfsDelete(false);
        }
        else
        {
            runDelete(false);
        }
        break;
    case OperationType::Recycle:
        if (involvesVfs())
        {
            // runVfsDelete(true) refuses the remote entries (no Recycle Bin
            // there) instead of permanently deleting them, and recycles any
            // local entries for real.
            runVfsDelete(true);
        }
        else
        {
            runDelete(true);
        }
        break;
    case OperationType::CreateDirectory:
        if (involvesVfs())
        {
            runVfsCreateDirectory();
        }
        else
        {
            runCreateDirectory();
        }
        break;
    case OperationType::Wipe:
        runWipe();
        break;
    case OperationType::Split:
        runSplit();
        break;
    case OperationType::Combine:
        runCombine();
        break;
    case OperationType::Extract:
        runExtract();
        break;
    case OperationType::SetAttributes:
        runSetAttributes();
        break;
    }

    noteRunFinished();
    if (m_cancel.load(std::memory_order_relaxed))
    {
        setStatus(OperationStatus::Cancelled);
    }
    else if (!errors().isEmpty())
    {
        setStatus(OperationStatus::Failed);
    }
    else
    {
        setStatus(OperationStatus::Succeeded);
    }
    emit progressChanged();
    emit finished();
}

UndoBackupResult restoreUndoBackup(const UndoBackupRecord& record, QString* error)
{
    const auto fail = [error](const QString& message) {
        if (error != nullptr)
        {
            *error = message;
        }
        return UndoBackupResult::Failed;
    };
    const QFileInfo backupInfo(record.backupPath);
    if (record.backupPath.isEmpty()
        || (!backupInfo.exists() && !backupInfo.isSymLink() && !backupInfo.isJunction()))
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("The backup of %1 is missing: %2")
                         .arg(record.originalPath, record.backupPath);
        }
        return UndoBackupResult::BackupMissing;
    }

    const auto renameEntry = [](const QString& from, const QString& to) {
        const QFileInfo info(from);
        const QString winFrom = toWin32Path(from);
        const QString winTo = toWin32Path(to);
        return isTraversableDirectory(info) ? QDir().rename(winFrom, winTo) : QFile::rename(winFrom, winTo);
    };
    const auto removeEntry = [](const QString& path) -> bool {
        const QFileInfo info(path);
        if (isTraversableDirectory(info))
        {
            return QDir(toWin32Path(path)).removeRecursively();
        }
        // Files and links (junction/mount point/symlinked directory) go
        // through the Win32 remover: it never recurses through a reparse
        // point (removing only the link), and handles read-only entries.
        return win::deletePath(path, [](std::uint64_t, std::uint64_t) { return true; }).has_value();
    };

    QDir().mkpath(QFileInfo(record.originalPath).absolutePath());
    QString displaced;
    const QFileInfo originalInfo(record.originalPath);
    if (originalInfo.exists() || originalInfo.isSymLink() || originalInfo.isJunction())
    {
        displaced = record.originalPath + QStringLiteral(".fcdisplaced-")
            + QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (!renameEntry(record.originalPath, displaced))
        {
            return fail(QStringLiteral("Could not displace the current entry: %1").arg(record.originalPath));
        }
    }
    if (!renameEntry(record.backupPath, record.originalPath))
    {
        if (!displaced.isEmpty())
        {
            renameEntry(displaced, record.originalPath); // roll back
        }
        return fail(QStringLiteral("Could not restore the backup of %1").arg(record.originalPath));
    }
    if (!displaced.isEmpty() && !removeEntry(displaced))
    {
        // The backup itself is back at originalPath, but the undo is not
        // fully clean: the entry it displaced is still on disk. Report it
        // instead of silently leaking it.
        return fail(QStringLiteral("%1 was restored, but the entry it displaced could not be removed: %2")
                        .arg(record.originalPath, displaced));
    }
    return UndoBackupResult::Restored;
}

} // namespace fc
