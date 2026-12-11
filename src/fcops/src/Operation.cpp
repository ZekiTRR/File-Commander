#include "fcops/Operation.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fcwin/FileOps.h"
#include "fcwin/Hash.h"
#include "fpfs/ArchivePath.h"
#include "fpfs/ArchiveProvider.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QStorageInfo>

#include <algorithm>
#include <chrono>

namespace fc {
namespace {

constexpr char verifyAfterCopyKey[] = "operations/verifyAfterCopy";
constexpr char retryCountKey[] = "operations/retryCount";
constexpr char retryDelayMsKey[] = "operations/retryDelayMs";
constexpr char verificationAlgorithm[] = "SHA256";

int settingInt(const char* key, int fallback, int low, int high)
{
    const int value = Settings::instance().value(QLatin1String(key), fallback).toInt();
    return std::clamp(value, low, high);
}

bool sameAbsolutePath(const QString& left, const QString& right)
{
    const QString leftPath = QDir::cleanPath(QFileInfo(left).absoluteFilePath());
    const QString rightPath = QDir::cleanPath(QFileInfo(right).absoluteFilePath());
    return leftPath.compare(rightPath, Qt::CaseInsensitive) == 0;
}

std::uint64_t treeSize(const QString& path)
{
    const QFileInfo info(path);
    if (info.isDir() && !info.isSymLink())
    {
        std::uint64_t total = 0;
        QDirIterator iterator(path, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
        while (iterator.hasNext())
        {
            iterator.next();
            total += static_cast<std::uint64_t>(std::max<qint64>(iterator.fileInfo().size(), 0));
        }
        return total;
    }
    return static_cast<std::uint64_t>(std::max<qint64>(info.size(), 0));
}

QString statusToTarget(const OperationRequest& request)
{
    return request.targetDirectory;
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

} // namespace

bool hasEnoughFreeSpace(std::uint64_t neededBytes, const QString& directory)
{
    if (neededBytes == 0)
    {
        return true;
    }
    if (directory.isEmpty())
    {
        return false;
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
        return false;
    }
    const qint64 available = info.bytesAvailable();
    if (available < 0)
    {
        return true; // unknown availability must not block the operation
    }
    return static_cast<std::uint64_t>(available) >= neededBytes;
}

Operation::Operation(OperationRequest request, QObject* parent)
    : QObject(parent)
    , m_request(std::move(request))
    , m_verifyAfterCopy(Settings::instance().value(QLatin1String(verifyAfterCopyKey), false).toBool())
{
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

void Operation::setPriority(int priority)
{
    m_request.priority = priority;
}

bool Operation::canUndo() const
{
    if (m_request.isUndo || m_undoConsumedValue.load(std::memory_order_relaxed))
    {
        return false;
    }
    const std::lock_guard lock(m_journalMutex);
    return !m_undoCreatedTargets.isEmpty() || !m_undoMovedPairs.isEmpty() || !m_undoCreatedDirectories.isEmpty() ||
           !m_undoRecycleRecords.isEmpty() || !m_undoAttributeRecords.isEmpty();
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
                                   const QList<UndoAttributeRecord>& attributeRecords)
{
    {
        const std::lock_guard lock(m_journalMutex);
        m_undoCreatedTargets = createdTargets;
        m_undoMovedPairs = movedPairs;
        m_undoCreatedDirectories = createdDirectories;
        m_undoRecycleRecords = recycleRecords;
        m_undoAttributeRecords = attributeRecords;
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

void Operation::recordCompletedSource(const QString& source)
{
    const std::lock_guard lock(m_completedMutex);
    if (!m_completedSources.contains(source))
    {
        m_completedSources.append(source);
    }
}

bool Operation::isCompletedSource(const QString& source) const
{
    const std::lock_guard lock(m_completedMutex);
    return m_completedSources.contains(source);
}

void Operation::requestCancel()
{
    m_cancel.store(true, std::memory_order_relaxed);
    {
        const std::lock_guard lock(m_pauseMutex);
    }
    m_pauseCondition.notify_all();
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
    emit progressChanged();
}

void Operation::setCurrentFile(const QString& path)
{
    {
        const std::lock_guard lock(m_textMutex);
        m_currentFile = path;
    }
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
    emit progressChanged();
}

qsizetype Operation::errorCount() const
{
    const std::lock_guard lock(m_textMutex);
    return m_errors.size();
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

std::uint64_t Operation::computeTotalSize() const
{
    const QSet<QString> completed(completedSources().begin(), completedSources().end());
    std::uint64_t total = 0;
    for (const QString& source : m_request.sources)
    {
        if (m_cancel.load(std::memory_order_relaxed))
        {
            break;
        }
        if (completed.contains(source))
        {
            continue; // already done in a previous (restored) run
        }
        total += treeSize(source);
    }
    return total;
}

QString Operation::resolveTarget(const QString& source, const QFileInfo& info) const
{
    const QString candidate = joinPath(m_request.targetDirectory, info.fileName());
    return resolveTargetForCandidate(source, info, candidate);
}

QString Operation::resolveTargetForCandidate(const QString& source, const QFileInfo& info, const QString& candidate) const
{
    const bool hasPerSource = m_request.perSourcePolicies.contains(source);
    const ConflictPolicy policy = hasPerSource ? m_request.perSourcePolicies.value(source) : m_request.conflictPolicy;

    const auto autoRename = [&]() -> QString {
        const QFileInfo candidateInfo(candidate);
        QString directory = candidateInfo.absolutePath();
        if (directory.isEmpty())
        {
            directory = m_request.targetDirectory;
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
        for (int counter = 2; counter < 10000; ++counter)
        {
            const QString renamed = QStringLiteral("%1 (%2)%3").arg(base).arg(counter).arg(suffixPart);
            const QString path = joinPath(directory, renamed);
            if (!QFileInfo::exists(path) && !sameAbsolutePath(path, source))
            {
                return path;
            }
        }
        return {};
    };

    if (sameAbsolutePath(candidate, source))
    {
        return autoRename();
    }
    if (!QFileInfo::exists(candidate))
    {
        return candidate;
    }

    // A global policy does not stop whole folders from merging: conflicts of
    // the files inside are decided per file (see copyTree). An explicit
    // per-source decision for the folder itself is still honoured.
    if (!hasPerSource && info.isDir() && !info.isSymLink() && QFileInfo(candidate).isDir() &&
        (policy == ConflictPolicy::Skip || policy == ConflictPolicy::Newer || policy == ConflictPolicy::Older))
    {
        return candidate;
    }

    switch (policy)
    {
    case ConflictPolicy::Overwrite:
        return candidate;
    case ConflictPolicy::Skip:
        return {};
    case ConflictPolicy::AutoRename:
    case ConflictPolicy::Ask: // nobody can answer here; fall back to renaming
        return autoRename();
    case ConflictPolicy::Newer:
        return info.lastModified() > QFileInfo(candidate).lastModified() ? candidate : QString{};
    case ConflictPolicy::Older:
        return info.lastModified() < QFileInfo(candidate).lastModified() ? candidate : QString{};
    }
    return autoRename();
}

void Operation::copyOneFile(const QString& source, const QString& target, bool topLevel)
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
    const std::uint64_t sourceSize = static_cast<std::uint64_t>(std::max<qint64>(QFileInfo(source).size(), 0));
    const std::uint64_t base = m_processed.load(std::memory_order_relaxed);
    const bool move = m_request.type == OperationType::Move;
    const bool targetExisted = QFileInfo::exists(target);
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

        const auto progress = [this, base, sourceSize](std::uint64_t done, std::uint64_t total) {
            m_currentFileDone.store(done, std::memory_order_relaxed);
            m_currentFileTotal.store(total > 0 ? total : sourceSize, std::memory_order_relaxed);
            report(base + done);
            waitPauseAware();
            return !m_cancel.load(std::memory_order_relaxed);
        };

        auto result = move ? win::moveFile(source, target, progress) : win::copyFile(source, target, progress);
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
            if (!targetExisted)
            {
                recordCreatedTarget(target);
            }
            if (m_verifyAfterCopy)
            {
                verifyCopy(source, target);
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

void Operation::verifyCopy(const QString& source, const QString& target)
{
    const auto sourceHash = win::hashFile(source, QLatin1String(verificationAlgorithm));
    const auto targetHash = win::hashFile(target, QLatin1String(verificationAlgorithm));
    if (!sourceHash || !targetHash || *sourceHash != *targetHash)
    {
        addStructuredError(OperationErrorInfo{target, QStringLiteral("Verification failed: %1").arg(target), 0, 1});
    }
}

void Operation::copyTree(const QString& sourceDirectory, const QString& targetDirectory)
{
    QDirIterator iterator(sourceDirectory,
                          QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                          QDirIterator::Subdirectories);
    while (iterator.hasNext())
    {
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        const QString sourcePath = iterator.next();
        const QFileInfo info = iterator.fileInfo();
        const QString relative = sourcePath.mid(sourceDirectory.size() + 1);
        const QString targetPath = joinPath(targetDirectory, relative);
        if (info.isDir() && !info.isSymLink())
        {
            const bool existed = QFileInfo::exists(targetPath);
            QDir().mkpath(targetPath);
            if (!existed && m_request.type == OperationType::Copy)
            {
                recordCreatedTarget(targetPath);
            }
        }
        else
        {
            // Inner files go through the same conflict resolution as top-level
            // ones (keyed by their own source path) instead of silently
            // overwriting whatever is already at the target.
            const QString resolved = resolveTargetForCandidate(sourcePath, info, targetPath);
            if (resolved.isEmpty())
            {
                continue; // skipped by conflict policy
            }
            QDir().mkpath(QFileInfo(resolved).absolutePath());
            copyOneFile(sourcePath, resolved, false);
        }
    }
}

void Operation::runCopyOrMove()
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
        if (isCompletedSource(source))
        {
            continue; // already done in a previous (restored) run
        }

        const qsizetype errorsBefore = errorCount();
        const QFileInfo info(source);
        if (!info.exists())
        {
            // 2 == ERROR_FILE_NOT_FOUND
            addStructuredError(OperationErrorInfo{source, source + QStringLiteral(": not found"), 2, 1});
            continue;
        }
        const QString target = resolveTarget(source, info);
        if (target.isEmpty())
        {
            recordCompletedSource(source); // skipped by policy: nothing left to do
            continue;
        }

        if (info.isDir() && !info.isSymLink())
        {
            if (m_request.type == OperationType::Move)
            {
                setCurrentFile(source);
                const std::uint64_t sourceSize = treeSize(source);
                const std::uint64_t base = m_processed.load(std::memory_order_relaxed);
                const auto progress = [this, base, sourceSize](std::uint64_t done, std::uint64_t total) {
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
                    // Cross-volume directory moves are not handled by the Win32 API;
                    // fall back to copy + delete.
                    QDir().mkpath(target);
                    copyTree(source, target);
                    const auto deleted = win::deletePath(source, [this](std::uint64_t, std::uint64_t) {
                        waitPauseAware();
                        return !m_cancel.load(std::memory_order_relaxed);
                    });
                    if (!deleted)
                    {
                        if (!m_cancel.load(std::memory_order_relaxed))
                        {
                            addStructuredError(
                                OperationErrorInfo{source, deleted.error().message, deleted.error().code, 1});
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
                    m_currentFileDone.store(sourceSize, std::memory_order_relaxed);
                    m_currentFileTotal.store(sourceSize, std::memory_order_relaxed);
                    report(base + sourceSize);
                }
            }
            else
            {
                const bool existed = QFileInfo::exists(target);
                if (QDir().mkpath(target) && !existed)
                {
                    recordCreatedTarget(target);
                }
                copyTree(source, target);
            }
        }
        else
        {
            copyOneFile(source, target);
        }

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

        QStringList recycledSources;
        std::uint64_t recycledBytes = 0;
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
            setCurrentFile(source);
            const std::uint64_t sourceSize = treeSize(source);
            m_currentFileDone.store(0, std::memory_order_relaxed);
            m_currentFileTotal.store(sourceSize, std::memory_order_relaxed);
            if (auto result = win::recyclePaths({source}); !result)
            {
                if (!m_cancel.load(std::memory_order_relaxed))
                {
                    addStructuredError(OperationErrorInfo{source, result.error().message, result.error().code, 1});
                }
                continue;
            }
            recycledSources.append(source);
            recordCompletedSource(source);
            recycledBytes += sourceSize;
            m_currentFileDone.store(sourceSize, std::memory_order_relaxed);
            report(recycledBytes);
        }

        if (!recycledSources.isEmpty())
        {
            QList<UndoRecycleRecord> records;
            const auto after = win::listRecycleBinItems();
            if (before && after)
            {
                for (const win::RecycledItem& item : *after)
                {
                    if (!item.parsingName.isEmpty() && !beforeNames.contains(item.parsingName))
                    {
                        records.append(UndoRecycleRecord{item.originalPath, item.parsingName});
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
        }

        if (!m_cancel.load(std::memory_order_relaxed))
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
        setCurrentFile(source);
        const std::uint64_t sourceSize = treeSize(source);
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
        if (auto result = win::deletePath(source, progress); !result)
        {
            if (!m_cancel.load(std::memory_order_relaxed))
            {
                addStructuredError(OperationErrorInfo{source, result.error().message, result.error().code, 1});
            }
        }
        else
        {
            recordCompletedSource(source);
            m_currentFileDone.store(sourceSize, std::memory_order_relaxed);
            report(base + sourceSize);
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
        const bool existed = QFileInfo::exists(source);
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
        QFile part(partPath(source, partIndex));
        if (!part.open(QIODevice::WriteOnly))
        {
            addError(part.fileName() + QStringLiteral(": ") + part.errorString());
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
            if (part.write(buffer.constData(), read) != read)
            {
                addError(part.fileName() + QStringLiteral(": write failed"));
                return;
            }
            partWritten += static_cast<std::uint64_t>(read);
            written += static_cast<std::uint64_t>(read);
            m_currentFileDone.store(written, std::memory_order_relaxed);
            report(written);
        }
        recordCreatedTarget(part.fileName());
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
    if (QFileInfo::exists(target))
    {
        target = base + QStringLiteral(".combined");
    }
    const bool targetExisted = QFileInfo::exists(target);
    QFile output(target);
    if (!output.open(QIODevice::WriteOnly))
    {
        addError(target + QStringLiteral(": ") + output.errorString());
        return;
    }
    if (!targetExisted)
    {
        recordCreatedTarget(target);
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
            if (output.write(chunk) != chunk.size())
            {
                addError(target + QStringLiteral(": write failed"));
                return;
            }
            written += static_cast<std::uint64_t>(chunk.size());
            m_currentFileDone.store(written, std::memory_order_relaxed);
            report(written);
        }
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
        if (auto result = provider->extract(location.inner, m_request.targetDirectory); !result)
        {
            addError(result.error());
        }
    }
    m_processed.store(m_total.load(std::memory_order_relaxed), std::memory_order_relaxed);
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

void Operation::run()
{
    noteRunStarted();
    setStatus(m_pause.load(std::memory_order_relaxed) ? OperationStatus::Paused : OperationStatus::Running);
    std::uint64_t total = computeTotalSize();
    if (m_request.type == OperationType::Combine)
    {
        total = partsTotalSize(m_request.sources.value(0));
    }
    m_total.store(total, std::memory_order_relaxed);
    emit progressChanged();

    // Free-space preflight for the operations that create new bytes on the
    // target volume. Moves only need room when crossing volumes; extraction
    // sizes are not known upfront and are skipped.
    std::uint64_t neededBytes = 0;
    QString neededDirectory;
    switch (m_request.type)
    {
    case OperationType::Copy:
        neededBytes = total;
        neededDirectory = m_request.targetDirectory;
        break;
    case OperationType::Split:
        neededBytes = total;
        if (!m_request.sources.isEmpty())
        {
            neededDirectory = QFileInfo(m_request.sources.constFirst()).absolutePath();
        }
        break;
    case OperationType::Combine:
        neededBytes = total;
        if (!m_request.sources.isEmpty())
        {
            neededDirectory = QFileInfo(m_request.sources.constFirst()).absolutePath();
        }
        break;
    case OperationType::Move:
        if (!m_request.targetDirectory.isEmpty())
        {
            bool crossVolume = false;
            const QStorageInfo targetStorage(m_request.targetDirectory);
            const QString targetRoot = targetStorage.isValid() ? targetStorage.rootPath()
                                                               : rootPathOf(m_request.targetDirectory);
            for (const QString& source : m_request.sources)
            {
                const QStorageInfo sourceStorage(source);
                const QString sourceRoot = sourceStorage.isValid() ? sourceStorage.rootPath() : rootPathOf(source);
                if (!sourceRoot.isEmpty() && !targetRoot.isEmpty() &&
                    QDir::cleanPath(sourceRoot).compare(QDir::cleanPath(targetRoot), Qt::CaseInsensitive) != 0)
                {
                    crossVolume = true;
                    break;
                }
            }
            if (crossVolume)
            {
                neededBytes = total;
                neededDirectory = m_request.targetDirectory;
            }
        }
        break;
    default:
        break;
    }

    if (neededBytes > 0 && !neededDirectory.isEmpty() && !hasEnoughFreeSpace(neededBytes, neededDirectory))
    {
        addStructuredError(OperationErrorInfo{neededDirectory,
                                              QStringLiteral("Not enough free space on target drive: %1 needs %2 bytes")
                                                  .arg(neededDirectory)
                                                  .arg(neededBytes),
                                              0, 1});
        noteRunFinished();
        setStatus(OperationStatus::Failed);
        emit progressChanged();
        emit finished();
        return;
    }

    switch (m_request.type)
    {
    case OperationType::Copy:
    case OperationType::Move:
        runCopyOrMove();
        break;
    case OperationType::Delete:
        runDelete(false);
        break;
    case OperationType::Recycle:
        runDelete(true);
        break;
    case OperationType::CreateDirectory:
        runCreateDirectory();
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

} // namespace fc
