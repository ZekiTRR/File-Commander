#include "fcops/Operation.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fcwin/FileOps.h"
#include "fcwin/Hash.h"
#include "fcwin/VfsProvider.h"
#include "fpfs/ArchivePath.h"
#include "fpfs/ArchiveProvider.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QStorageInfo>

#include <algorithm>
#include <chrono>
#include <cmath>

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

bool sameVolume(const QString& left, const QString& right)
{
    const QString leftRoot = QDir::cleanPath(rootPathOf(left));
    const QString rightRoot = QDir::cleanPath(rootPathOf(right));
    return leftRoot.isEmpty() || rightRoot.isEmpty() || leftRoot.compare(rightRoot, Qt::CaseInsensitive) == 0;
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

// Whole-file VFS transfers cap a single file in memory at the same bound
// the providers enforce for their own reads.
constexpr std::uint64_t vfsTransferCapBytes = 512ull * 1024ull * 1024ull;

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
    m_speedLimitBytesPerSecond = settingSpeedLimitBytesPerSecond();
    m_resumeCopies = Settings::instance().value(QLatin1String(resumeCopiesKey), true).toBool();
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
}

QStringList Operation::completedElements() const
{
    const std::lock_guard lock(m_completedMutex);
    return m_completedElements;
}

void Operation::setCompletedElements(QStringList elements)
{
    const std::lock_guard lock(m_completedMutex);
    m_completedElements = std::move(elements);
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
    {
        const std::lock_guard lock(m_completedMutex);
        if (!m_completedSources.contains(source))
        {
            m_completedSources.append(source);
        }
    }
    emit elementCompleted();
}

bool Operation::isCompletedSource(const QString& source) const
{
    const std::lock_guard lock(m_completedMutex);
    return m_completedSources.contains(source);
}

void Operation::recordCompletedElement(const QString& source)
{
    {
        const std::lock_guard lock(m_completedMutex);
        if (!m_completedElements.contains(source))
        {
            m_completedElements.append(source);
        }
    }
    emit elementCompleted();
}

bool Operation::isCompletedElement(const QString& source) const
{
    const std::lock_guard lock(m_completedMutex);
    return m_completedElements.contains(source);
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
    const QStringList elements = completedElements();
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
        std::uint64_t sourceTotal = treeSize(source);
        // Individual elements finished by a previous run are not counted
        // again, matching scanAheadTotalSize().
        const QString sourcePrefix = QDir::cleanPath(source) + u'/';
        for (const QString& element : elements)
        {
            const QString cleanElement = QDir::cleanPath(element);
            if (cleanElement != QDir::cleanPath(source) && !cleanElement.startsWith(sourcePrefix, Qt::CaseInsensitive))
            {
                continue;
            }
            const QFileInfo elementInfo(element);
            if (!elementInfo.isDir())
            {
                sourceTotal = sourceTotal >= static_cast<std::uint64_t>(std::max<qint64>(elementInfo.size(), 0))
                                  ? sourceTotal - static_cast<std::uint64_t>(std::max<qint64>(elementInfo.size(), 0))
                                  : 0;
            }
        }
        total += sourceTotal;
    }
    if (m_request.type == OperationType::Copy && !involvesVfs())
    {
        total *= static_cast<std::uint64_t>(qMax(1, effectiveTargetDirectories(m_request).size()));
    }
    return total;
}

std::optional<std::uint64_t> Operation::scanAheadTotalSize()
{
    const std::uint64_t multiplier =
        (m_request.type == OperationType::Copy && !involvesVfs())
            ? static_cast<std::uint64_t>(qMax(1, effectiveTargetDirectories(m_request).size()))
            : 1;
    const QSet<QString> completed(completedSources().begin(), completedSources().end());
    const QSet<QString> completedElementPaths(completedElements().begin(), completedElements().end());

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

        if (info.isDir() && !info.isSymLink())
        {
            QDirIterator iterator(source, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
            while (iterator.hasNext())
            {
                const QString entryPath = iterator.next();
                // Elements journaled by a previous run will be skipped by
                // the worker, so they must not inflate the total either
                // (accountEntry(0) still runs the periodic cancel check).
                const std::uint64_t entrySize = completedElementPaths.contains(entryPath)
                                                    ? 0
                                                    : static_cast<std::uint64_t>(
                                                          std::max<qint64>(iterator.fileInfo().size(), 0));
                if (!accountEntry(entrySize))
                {
                    return std::nullopt;
                }
            }
        }
        else if (!accountEntry(completedElementPaths.contains(source)
                                   ? 0
                                   : static_cast<std::uint64_t>(std::max<qint64>(info.size(), 0))))
        {
            return std::nullopt;
        }
    }
    publishProgress();
    return total * multiplier;
}

QString Operation::resolveTarget(const QString& source, const QFileInfo& info, const QString& targetDirectory) const
{
    const QString candidate = joinPath(targetDirectory, info.fileName());
    return resolveTargetForCandidate(source, info, candidate, targetDirectory);
}

QString Operation::resolveTargetForCandidate(const QString& source, const QFileInfo& info, const QString& candidate,
                                             const QString& fallbackDirectory) const
{
    const bool hasPerSource = m_request.perSourcePolicies.contains(source);
    const ConflictPolicy policy = hasPerSource ? m_request.perSourcePolicies.value(source) : m_request.conflictPolicy;

    const auto autoRename = [&]() -> QString {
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
        // Moving a file onto itself (cut+paste or drop in the same folder,
        // or F6 into a panel showing the same folder) must be a no-op:
        // auto-renaming here would move it to "<name> (2)" and delete the
        // original. Explicit Copy keeps the duplicate-in-place behavior.
        if (m_request.type == OperationType::Move)
        {
            return {};
        }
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

        // Cross-volume moves copy bytes inside MoveFileWithProgressW and
        // bypass the streamed-copy limiter, so throttle them here by the
        // reported delta. Same-volume renames move no data and stay instant.
        const bool throttleMove = move && !sameVolume(source, target);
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

        std::expected<void, win::FileOpError> result;
        if (move)
        {
            result = win::moveFile(source, target, progress);
        }
        else if (m_speedLimitBytesPerSecond > 0 || m_resumeCopies)
        {
            // Streamed copies honor the process-wide rate limit and keep a
            // resumable partial/journal pair when interrupted.
            result = win::copyFileStreamed(source,
                                           target,
                                           progress,
                                           win::StreamedCopyOptions{m_speedLimitBytesPerSecond, m_resumeCopies,
                                                                    m_copyAcl});
        }
        else
        {
            result = win::copyFile(source, target, progress);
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
        for (int counter = 2; QFileInfo::exists(badPath); ++counter)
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

void Operation::copyTree(const QString& sourceDirectory, const QString& targetDirectory, bool trackElements)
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
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        const QString sourcePath = iterator.next();
        const QFileInfo info = iterator.fileInfo();
        const QString relative = sourcePath.mid(sourceDirectory.size() + 1);
        const QString targetPath = joinPath(targetDirectory, relative);
        if (info.isDir() && !info.isSymLink())
        {
            if (trackElements && isCompletedElement(sourcePath) && QFileInfo::exists(targetPath))
            {
                continue; // created by a previous run; children are still visited below
            }
            const bool existed = QFileInfo::exists(targetPath);
            if (!QDir().mkpath(targetPath))
            {
                addStructuredError(OperationErrorInfo{targetPath,
                                                      QStringLiteral("Cannot create directory: %1").arg(targetPath),
                                                      0, 1});
                continue;
            }
            if (!existed && m_request.type == OperationType::Copy)
            {
                recordCreatedTarget(targetPath);
            }
            if (trackElements)
            {
                recordCompletedElement(sourcePath);
            }
        }
        else
        {
            if (trackElements && isCompletedElement(sourcePath))
            {
                // Finished by a previous run. Skipping before conflict
                // resolution is the point: resolving again under AutoRename
                // would copy a second "name (2)" next to the finished one.
                continue;
            }
            // Inner files go through the same conflict resolution as top-level
            // ones (keyed by their own source path) instead of silently
            // overwriting whatever is already at the target.
            const qsizetype errorsBefore = errorCount();
            const QString resolved = resolveTargetForCandidate(sourcePath, info, targetPath, targetDirectory);
            if (resolved.isEmpty())
            {
                if (trackElements)
                {
                    recordCompletedElement(sourcePath); // the skip decision is done
                }
                continue; // skipped by conflict policy
            }
            if (!QDir().mkpath(QFileInfo(resolved).absolutePath()))
            {
                addStructuredError(OperationErrorInfo{resolved,
                                                      QStringLiteral("Cannot create directory for: %1").arg(resolved),
                                                      0, 1});
                continue;
            }
            copyOneFile(sourcePath, resolved, false);
            if (trackElements && !m_cancel.load(std::memory_order_relaxed) && errorCount() == errorsBefore)
            {
                recordCompletedElement(sourcePath);
            }
        }
    }
}

bool Operation::deleteTreeChecked(const QString& source, std::uint64_t base, std::uint64_t& doneBytes,
                                  bool accountProgress, bool honorCompletedElements)
{
    // Enumerate post-order without descending through symlinks/junctions:
    // a link is a leaf (win::deletePath removes the link itself), exactly as
    // the recursive remover in fcwin treats reparse points.
    QStringList ordered;
    {
        struct Frame
        {
            QString path;
            bool expanded;
        };
        QList<Frame> stack{{source, false}};
        while (!stack.isEmpty())
        {
            const Frame frame = stack.takeLast();
            if (frame.expanded)
            {
                ordered.append(frame.path);
                continue;
            }
            stack.append(Frame{frame.path, true});
            const QFileInfo info(frame.path);
            if (info.isDir() && !info.isSymLink())
            {
                const QStringList names =
                    QDir(frame.path).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
                for (qsizetype index = names.size() - 1; index >= 0; --index)
                {
                    stack.append(Frame{joinPath(frame.path, names.at(index)), false});
                }
            }
        }
    }

    QSet<QString> failedPaths;
    const auto hasFailedDescendant = [&failedPaths](const QString& directory) {
        const QString prefix = QDir::cleanPath(directory) + u'/';
        for (const QString& failed : failedPaths)
        {
            if (QDir::cleanPath(failed).startsWith(prefix, Qt::CaseInsensitive))
            {
                return true;
            }
        }
        return false;
    };

    const auto leafProgress = [this](std::uint64_t, std::uint64_t) {
        waitPauseAware();
        return !m_cancel.load(std::memory_order_relaxed);
    };

    for (const QString& path : ordered)
    {
        // The point of walking the tree here (instead of one recursive call):
        // pause/cancel are honoured between elements and between nested
        // directories, not only inside a single file's transfer.
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return false;
        }
        waitPauseAware();
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return false;
        }
        if (honorCompletedElements && isCompletedElement(path))
        {
            continue; // removed by a previous (restored) run
        }
        const QFileInfo info(path);
        if (info.isDir() && !info.isSymLink() && hasFailedDescendant(path))
        {
            continue; // a child could not be removed; leave this directory too
        }

        setCurrentFile(path);
        const std::uint64_t elementSize =
            info.isDir() ? 0 : static_cast<std::uint64_t>(std::max<qint64>(info.size(), 0));
        if (auto result = win::deletePath(path, leafProgress); !result)
        {
            if (m_cancel.load(std::memory_order_relaxed))
            {
                return false;
            }
            addStructuredError(OperationErrorInfo{path, result.error().message, result.error().code, 1});
            failedPaths.insert(path);
            continue;
        }
        doneBytes += elementSize;
        if (accountProgress)
        {
            m_currentFileDone.store(doneBytes, std::memory_order_relaxed);
            report(base + doneBytes);
        }
        recordCompletedElement(path);
    }
    return failedPaths.isEmpty();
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

    const auto leafName = [](const QString& path) -> QString {
        return win::isVfsPath(path) ? path.section(u'/', -1) : QFileInfo(path).fileName();
    };

    const std::function<bool(const QString&)> existsAt = [&](const QString& path) -> bool {
        if (!win::isVfsPath(path))
        {
            return QFileInfo::exists(path);
        }
        const std::shared_ptr<win::VfsProvider> provider = providerFor(path);
        if (provider == nullptr)
        {
            return false;
        }
        const auto [authority, remainder] = win::splitVfsPath(path);
        Q_UNUSED(authority);
        const QString parent = remainder.left(remainder.lastIndexOf(u'/'));
        auto listed = provider->listDirectory(parent.isEmpty() ? QStringLiteral("/") : parent);
        if (!listed)
        {
            return false;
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

    const auto modifiedTicksAt = [&](const QString& path) -> std::int64_t {
        if (!win::isVfsPath(path))
        {
            return fileTimeTicksFromDateTime(QFileInfo(path).lastModified());
        }
        const std::shared_ptr<win::VfsProvider> provider = providerFor(path);
        if (provider == nullptr)
        {
            return 0;
        }
        const auto [authority, remainder] = win::splitVfsPath(path);
        Q_UNUSED(authority);
        const QString parent = remainder.left(remainder.lastIndexOf(u'/'));
        auto listed = provider->listDirectory(parent.isEmpty() ? QStringLiteral("/") : parent);
        if (!listed)
        {
            return 0;
        }
        const QString leaf = leafName(path);
        for (const win::VfsEntryInfo& entry : *listed)
        {
            if (entry.name.compare(leaf, Qt::CaseInsensitive) == 0)
            {
                return entry.modifiedTicks;
            }
        }
        return 0;
    };

    const auto readAll = [&](const QString& path) -> std::expected<QByteArray, QString> {
        if (win::isVfsPath(path))
        {
            const std::shared_ptr<win::VfsProvider> provider = providerFor(path);
            if (provider == nullptr)
            {
                return std::unexpected(QStringLiteral("No provider for %1").arg(path));
            }
            const auto [authority, remainder] = win::splitVfsPath(path);
            Q_UNUSED(authority);
            return provider->readFile(remainder, vfsTransferCapBytes);
        }
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
        {
            return std::unexpected(file.errorString());
        }
        if (static_cast<std::uint64_t>(file.size()) > vfsTransferCapBytes)
        {
            return std::unexpected(QStringLiteral("File too large for a whole-file transfer: %1").arg(path));
        }
        return file.readAll();
    };

    const auto writeAll = [&](const QString& path, const QByteArray& data) -> std::expected<void, QString> {
        if (win::isVfsPath(path))
        {
            const std::shared_ptr<win::VfsProvider> provider = providerFor(path);
            if (provider == nullptr)
            {
                return std::unexpected(QStringLiteral("No provider for %1").arg(path));
            }
            const auto [authority, remainder] = win::splitVfsPath(path);
            Q_UNUSED(authority);
            return provider->writeFile(remainder, data);
        }
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        {
            return std::unexpected(file.errorString());
        }
        if (file.write(data) != data.size())
        {
            return std::unexpected(file.errorString());
        }
        return {};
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
        const bool removed = info.isDir() ? QDir(path).removeRecursively() : QFile::remove(path);
        return removed ? std::expected<void, QString>{}
                       : std::unexpected(QStringLiteral("Could not delete: %1").arg(path));
    };

    const auto policyFor = [&](const QString& source) -> ConflictPolicy {
        return m_request.perSourcePolicies.value(source, m_request.conflictPolicy);
    };

    // Resolves a destination candidate against the conflict policy.
    // Empty result means "skip this entry".
    const std::function<QString(const QString&, const QString&)> resolveDst =
        [&](const QString& sourcePath, const QString& candidate) -> QString {
        if (!existsAt(candidate))
        {
            return candidate;
        }
        switch (policyFor(sourcePath))
        {
        case ConflictPolicy::Overwrite:
            return candidate;
        case ConflictPolicy::Skip:
            return {};
        case ConflictPolicy::Newer:
            return modifiedTicksAt(sourcePath) > modifiedTicksAt(candidate) ? candidate : QString{};
        case ConflictPolicy::Older:
            return modifiedTicksAt(sourcePath) < modifiedTicksAt(candidate) ? candidate : QString{};
        case ConflictPolicy::AutoRename:
        case ConflictPolicy::Ask:
            break;
        }
        const QString leaf = leafName(candidate);
        const QString directory = candidate.left(candidate.size() - leaf.size());
        const QString base = QFileInfo(leaf).completeBaseName().isEmpty() ? leaf : QFileInfo(leaf).completeBaseName();
        const QString suffix = QFileInfo(leaf).suffix();
        const QString suffixPart = suffix.isEmpty() ? QString() : u'.' + suffix;
        for (int counter = 2; counter < 10000; ++counter)
        {
            const QString renamed = joinPath(directory, QStringLiteral("%1 (%2)%3").arg(base).arg(counter).arg(suffixPart));
            if (!existsAt(renamed))
            {
                return renamed;
            }
        }
        return {};
    };

    const std::function<bool(const QString&, const QString&)> copyEntry =
        [&](const QString& source, const QString& target) -> bool {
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

        bool isDirectory = false;
        QStringList children;
        if (win::isVfsPath(source))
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
                    children.append(joinPath(source, entry.name));
                }
            }
        }
        else
        {
            const QFileInfo info(source);
            if (!info.exists())
            {
                addStructuredError(OperationErrorInfo{source, source + QStringLiteral(": not found"), 2, 1});
                return false;
            }
            isDirectory = info.isDir() && !info.isSymLink();
            if (isDirectory)
            {
                for (const QString& name :
                     QDir(source).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
                {
                    children.append(joinPath(source, name));
                }
            }
        }

        if (isDirectory)
        {
            if (!existsAt(target))
            {
                if (auto made = makeDirAt(target); !made)
                {
                    addStructuredError(OperationErrorInfo{target, made.error(), 0, 1});
                    return false;
                }
                recordCreatedTarget(target);
            }
            bool ok = true;
            for (const QString& child : children)
            {
                if (m_cancel.load(std::memory_order_relaxed))
                {
                    return false;
                }
                if (isCompletedElement(child))
                {
                    continue; // finished by a previous run; do not resolve again
                }
                const QString childTarget = resolveDst(child, joinPath(target, leafName(child)));
                if (childTarget.isEmpty())
                {
                    recordCompletedElement(child); // the skip decision is done
                    continue; // skipped by policy
                }
                if (!copyEntry(child, childTarget))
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

        auto data = readAll(source);
        if (!data)
        {
            addStructuredError(OperationErrorInfo{source, data.error(), 0, 1});
            return false;
        }
        const std::uint64_t size = static_cast<std::uint64_t>(data->size());
        // Whole-file VFS transfers bypass the streamed-copy limiter in
        // fcwin, so acquire the bytes here - before anything is written,
        // hence a cancellation while throttled leaves no target behind.
        if (!waitForSpeedLimit(size))
        {
            return false;
        }
        const bool existed = existsAt(target);
        if (auto written = writeAll(target, *data); !written)
        {
            addStructuredError(OperationErrorInfo{target, written.error(), 0, 1});
            return false;
        }
        if (m_verifyAfterCopy)
        {
            // No hash API on providers: re-read the target and compare the
            // bytes (the file is already capped in memory above).
            auto reread = readAll(target);
            if (!reread || *reread != *data)
            {
                QString disposition;
                if (auto removed = removeAt(target); removed)
                {
                    disposition = QStringLiteral("removed the unverified target");
                }
                else if (win::isVfsPath(target))
                {
                    const std::shared_ptr<win::VfsProvider> provider = providerFor(target);
                    const auto [authority, remainder] = win::splitVfsPath(target);
                    Q_UNUSED(authority);
                    const bool renamed =
                        provider != nullptr && provider->renamePath(remainder, remainder + QStringLiteral(".fcbad"));
                    disposition = renamed ? QStringLiteral("renamed the unverified target to %1.fcbad").arg(target)
                                          : QStringLiteral("could not remove or rename the unverified target; "
                                                           "it was left in place");
                }
                else
                {
                    disposition = QFile::rename(target, target + QStringLiteral(".fcbad"))
                                      ? QStringLiteral("renamed the unverified target to %1.fcbad").arg(target)
                                      : QStringLiteral("could not remove or rename the unverified target; "
                                                       "it was left in place");
                }
                if (!m_cancel.load(std::memory_order_relaxed))
                {
                    addStructuredError(
                        OperationErrorInfo{target,
                                           QStringLiteral("Verification failed for %1: %2; %3")
                                               .arg(target,
                                                    reread ? QStringLiteral("content mismatch")
                                                           : QStringLiteral("could not re-read target: %1").arg(reread.error()),
                                                    disposition),
                                           0, 1});
                }
                return false;
            }
        }
        if (!existed)
        {
            recordCreatedTarget(target);
        }
        m_currentFileTotal.store(size, std::memory_order_relaxed);
        m_currentFileDone.store(size, std::memory_order_relaxed);
        report(m_processed.fetch_add(size, std::memory_order_relaxed) + size);
        recordCompletedElement(source);
        return true;
    };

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

        const qsizetype errorsBefore = errorCount();
        const QString candidate = joinPath(m_request.targetDirectory, leafName(source));
        // Moving onto itself (same folder) is a no-op, mirroring the local
        // path in resolveTargetForCandidate - never auto-rename + delete.
        const QString target =
            (move && QDir::cleanPath(candidate).compare(QDir::cleanPath(source), Qt::CaseInsensitive) == 0)
                ? QString{}
                : resolveDst(source, candidate);
        if (target.isEmpty())
        {
            recordCompletedSource(source); // skipped by policy
            continue;
        }
        const bool copied = copyEntry(source, target);
        if (copied && errorCount() == errorsBefore)
        {
            if (move)
            {
                if (auto removed = removeAt(source); !removed)
                {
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
            report(m_processed.fetch_add(sizeHint, std::memory_order_relaxed) + sizeHint);
        }
        return true;
    };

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
        if (win::isVfsPath(source))
        {
            if (recycle)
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
            if (deleteEntry(source, 0))
            {
                recordCompletedSource(source);
            }
        }
        else if (recycle)
        {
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
            recordCompletedSource(source);
            // Best-effort undo record (no bin diffing in this mixed path);
            // mirrors the fallback in runDelete(true).
            recordUndoRecycleRecord(UndoRecycleRecord{source, QString()});
            m_currentFileDone.store(sourceSize, std::memory_order_relaxed);
            report(m_processed.fetch_add(sourceSize, std::memory_order_relaxed) + sourceSize);
        }
        else
        {
            const std::uint64_t sourceSize = treeSize(source);
            const std::uint64_t base = m_processed.load(std::memory_order_relaxed);
            std::uint64_t doneBytes = 0;
            m_currentFileDone.store(0, std::memory_order_relaxed);
            m_currentFileTotal.store(sourceSize, std::memory_order_relaxed);
            if (deleteTreeChecked(source, base, doneBytes))
            {
                recordCompletedSource(source);
                m_currentFileDone.store(sourceSize, std::memory_order_relaxed);
                report(base + sourceSize);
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
            const bool existed = QFileInfo::exists(source);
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
        // Element-level completion is keyed by source path alone, so it is
        // only sound with a single destination; multi-target copies keep
        // the top-level-only journaling.
        const bool trackElements =
            m_request.type != OperationType::Copy || effectiveTargetDirectories(m_request).size() <= 1;
        for (const QString& targetDirectory : effectiveTargetDirectories(m_request))
        {
        const QString target = resolveTarget(source, info, targetDirectory);
        if (target.isEmpty())
        {
            continue; // skipped by policy for this target
        }

        if (info.isDir() && !info.isSymLink())
        {
            if (m_request.type == OperationType::Move)
            {
                setCurrentFile(source);
                const std::uint64_t sourceSize = treeSize(source);
                const std::uint64_t base = m_processed.load(std::memory_order_relaxed);
                const bool throttleMove = !sameVolume(source, target);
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
                    // Cross-volume directory moves are not handled by the Win32 API;
                    // fall back to copy + delete.
                    if (!QDir().mkpath(target))
                    {
                        addStructuredError(OperationErrorInfo{target,
                                                              QStringLiteral("Cannot create directory: %1").arg(target),
                                                              0, 1});
                        continue;
                    }
                    const qsizetype copyErrorsBefore = errorCount();
                    copyTree(source, target, trackElements);
                    if (m_cancel.load(std::memory_order_relaxed))
                    {
                        return;
                    }
                    if (errorCount() != copyErrorsBefore)
                    {
                        // The copy is incomplete: deleting the source now
                        // would lose the files that failed to copy.
                        addStructuredError(OperationErrorInfo{
                            source,
                            QStringLiteral("Move source was not deleted because the copy to %1 was incomplete")
                                .arg(target),
                            0, 1});
                        continue;
                    }
                    std::uint64_t deletedBytes = 0;
                    if (!deleteTreeChecked(source, 0, deletedBytes, /*accountProgress=*/false,
                                           /*honorCompletedElements=*/false))
                    {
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
                    m_currentFileDone.store(sourceSize, std::memory_order_relaxed);
                    m_currentFileTotal.store(sourceSize, std::memory_order_relaxed);
                    report(base + sourceSize);
                }
            }
            else
            {
                const bool existed = QFileInfo::exists(target);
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
                copyTree(source, target, trackElements);
            }
        }
        else
        {
            copyOneFile(source, target);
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
        std::uint64_t doneBytes = 0;
        m_currentFileDone.store(0, std::memory_order_relaxed);
        m_currentFileTotal.store(sourceSize, std::memory_order_relaxed);
        // Element-by-element: pause/cancel are honoured between entries and
        // nested directories (deleteTreeChecked), and each removed element
        // is journaled for resume, instead of one opaque recursive call.
        if (deleteTreeChecked(source, base, doneBytes))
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
            if (!waitForSpeedLimit(static_cast<std::uint64_t>(read)))
            {
                return; // cancelled while throttled (partial part stays, as on cancel)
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
            if (!waitForSpeedLimit(static_cast<std::uint64_t>(chunk.size())))
            {
                return; // cancelled while throttled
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
        if (auto result = provider->extract(location.inner, m_request.targetDirectory, m_cancelSource.token()); !result)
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
    std::uint64_t total = 0;
    if (m_request.type == OperationType::Combine)
    {
        total = partsTotalSize(m_request.sources.value(0));
    }
    else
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
    case OperationType::Move:
        if (involvesVfs())
        {
            runVfsCopyOrMove();
        }
        else
        {
            runCopyOrMove();
        }
        break;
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

} // namespace fc
