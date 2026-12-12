#pragma once

#include "fccore/CancelToken.h"
#include "fcwin/FileOps.h"

#include <QHash>
#include <QList>
#include <QObject>
#include <QPair>
#include <QString>
#include <QStringList>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

class QFileInfo;

namespace fc {

namespace win {
class VfsProvider;
} // namespace win

enum class OperationType
{
    Copy,
    Move,
    Delete,
    Recycle,
    CreateDirectory,
    Wipe,
    Split,
    Combine,
    Extract,
    SetAttributes,
};

enum class ConflictPolicy
{
    Overwrite,
    Skip,
    AutoRename,
    Ask,
    Newer,
    Older,
};

enum class OperationStatus
{
    Queued,
    Running,
    Paused,
    Cancelled,
    Succeeded,
    Failed,
};

struct OperationErrorInfo
{
    QString source;
    QString message;
    unsigned long code = 0;
    int attempts = 0;
};

struct UndoAttributeRecord
{
    QString path;
    std::uint32_t attributes = 0;
    win::FileTimesSpec times;
};

struct UndoRecycleRecord
{
    QString originalPath;
    QString parsingName;
};

struct OperationRequest
{
    OperationType type = OperationType::Copy;
    QStringList sources; // absolute paths (for CreateDirectory: the directories to create)
    QString targetDirectory; // destination for Copy/Move
    // Copy only: when non-empty, every source is copied to each of these
    // directories (targetDirectory is then ignored by the local engine).
    QStringList targetDirectories;
    ConflictPolicy conflictPolicy = ConflictPolicy::AutoRename;
    std::uint64_t option = 0; // operation-specific numeric option (Split: part size in bytes)
    int priority = 0; // higher runs first among queued operations
    int maxRetries = -1; // -1: take operations/retryCount from settings
    QHash<QString, ConflictPolicy> perSourcePolicies; // per-source conflict policy overrides
    bool isUndo = false; // inverse operations produced by undo are not undoable themselves
    std::uint32_t attributeSetMask = 0; // SetAttributes: bits to set
    std::uint32_t attributeClearMask = 0; // SetAttributes: bits to clear
    win::FileTimesSpec times; // SetAttributes: timestamps to apply (unset fields are kept)
};

// True when the volume holding `directory` reports at least `neededBytes`
// free. A zero need always succeeds; an unready/unavailable volume fails.
[[nodiscard]] bool hasEnoughFreeSpace(std::uint64_t neededBytes, const QString& directory);

// One queued file operation. run() executes on a worker thread; progress and
// status are read through atomics, signals are delivered to the UI thread.
class Operation final : public QObject
{
    Q_OBJECT

public:
    explicit Operation(OperationRequest request, QObject* parent = nullptr);

    [[nodiscard]] const OperationRequest& request() const noexcept;
    [[nodiscard]] QString title() const;
    [[nodiscard]] OperationStatus status() const noexcept;
    [[nodiscard]] std::uint64_t processedBytes() const noexcept;
    [[nodiscard]] std::uint64_t totalBytes() const noexcept;
    [[nodiscard]] QString currentFile() const;
    [[nodiscard]] QStringList errors() const;
    [[nodiscard]] bool isCancelled() const noexcept;

    [[nodiscard]] qint64 sequenceNumber() const noexcept;
    void setSequenceNumber(qint64 sequence) noexcept; // assigned by OperationQueue
    [[nodiscard]] std::uint64_t currentFileDone() const noexcept;
    [[nodiscard]] std::uint64_t currentFileTotal() const noexcept;
    // 0-based index of the current top-level source, and the number of sources.
    [[nodiscard]] int currentFileIndex() const noexcept;
    [[nodiscard]] int currentFileCount() const noexcept;
    [[nodiscard]] QStringList completedSources() const;
    void setCompletedSources(QStringList sources); // restored by OperationQueue
    [[nodiscard]] QList<OperationErrorInfo> structuredErrors() const;
    // Seconds spent in Running state (paused time excluded); frozen once finished.
    [[nodiscard]] double activeElapsedSeconds() const;
    // processedBytes() / activeElapsedSeconds(), or 0 while nothing is measurable.
    [[nodiscard]] double bytesPerSecond() const;
    [[nodiscard]] int effectiveMaxRetries() const noexcept;
    [[nodiscard]] int retryDelayMs() const noexcept;
    // Updates the scheduling priority. Intended for the UI thread; workers never
    // read the priority, only the queue does when picking the next operation.
    void setPriority(int priority);

    // Undo journal. It is filled on the worker thread while the operation runs
    // and is safe to read from any thread afterwards. Created entries are in
    // creation order, so an undo should remove them in reverse order.
    [[nodiscard]] bool canUndo() const;
    [[nodiscard]] QStringList undoCreatedTargets() const;
    [[nodiscard]] QList<QPair<QString, QString>> undoMovedPairs() const;
    [[nodiscard]] QStringList undoCreatedDirectories() const;
    [[nodiscard]] QList<UndoRecycleRecord> undoRecycleRecords() const;
    [[nodiscard]] QList<UndoAttributeRecord> undoAttributeRecords() const;
    [[nodiscard]] bool undoConsumed() const noexcept;
    void markUndoConsumed();

    // Replaces the undo journal and error list; used by OperationQueue when a
    // persisted snapshot is restored, before the operation is started.
    void restoreUndoJournal(const QStringList& createdTargets,
                            const QList<QPair<QString, QString>>& movedPairs,
                            const QStringList& createdDirectories,
                            const QList<UndoRecycleRecord>& recycleRecords,
                            const QList<UndoAttributeRecord>& attributeRecords);
    void restoreErrors(const QList<OperationErrorInfo>& errors);

    void requestCancel();
    void setPaused(bool paused);

    // Runs on a worker thread.
    void run();

signals:
    void progressChanged();
    void statusChanged();
    void finished();

private:
    void setStatus(OperationStatus status);
    void report(std::uint64_t processedBytes);
    void setCurrentFile(const QString& path);
    void addError(const QString& message);
    void addStructuredError(const OperationErrorInfo& error);
    [[nodiscard]] qsizetype errorCount() const;
    void waitWhilePaused();
    // Waits up to `timeoutMs` of unpaused time, returning early when cancelled
    // or when the operation becomes paused (the wait then resumes afterwards).
    bool waitWhilePaused(int timeoutMs);
    void waitPauseAware(); // pause check used from progress callbacks
    void noteRunStarted();
    void noteRunFinished();
    void beginPauseInterval();
    void endPauseInterval();

    std::uint64_t computeTotalSize() const;
    // Scan-ahead pass over the sources before work starts: walks the trees
    // (cancellable, pause-aware) accumulating the byte total and publishing
    // it progressively. nullopt when cancelled mid-scan.
    std::optional<std::uint64_t> scanAheadTotalSize();
    QString resolveTarget(const QString& source, const QFileInfo& info, const QString& targetDirectory) const;
    QString resolveTargetForCandidate(const QString& source, const QFileInfo& info, const QString& candidate,
                                      const QString& fallbackDirectory) const;
    void copyOneFile(const QString& source, const QString& target, bool topLevel = true);
    void copyTree(const QString& sourceDirectory, const QString& targetDirectory);
    void verifyCopy(const QString& source, const QString& target);
    void recordCreatedTarget(const QString& path);
    void recordMovedPair(const QString& source, const QString& target);
    void recordCreatedDirectory(const QString& path);
    void recordUndoRecycleRecord(const UndoRecycleRecord& record);
    void recordUndoAttributeRecord(const UndoAttributeRecord& record);
    void recordCompletedSource(const QString& source);
    [[nodiscard]] bool isCompletedSource(const QString& source) const;
    void runCopyOrMove();
    void runDelete(bool recycle);
    void runCreateDirectory();
    // Whole-file transfers involving a VFS location (either side). The
    // local-only paths above keep their streaming/progress machinery; VFS
    // transfers read and write complete files through the provider.
    [[nodiscard]] bool involvesVfs() const;
    void runVfsCopyOrMove();
    void runVfsDelete();
    void runVfsCreateDirectory();
    void runWipe();
    void runSplit();
    void runCombine();
    void runExtract();
    void runSetAttributes();

    OperationRequest m_request;
    std::atomic<OperationStatus> m_status{OperationStatus::Queued};
    std::atomic<std::uint64_t> m_processed{0};
    std::atomic<std::uint64_t> m_total{0};
    std::atomic<std::uint64_t> m_currentFileDone{0};
    std::atomic<std::uint64_t> m_currentFileTotal{0};
    std::atomic<int> m_currentFileIndex{0};
    std::atomic<qint64> m_sequenceNumber{0};
    std::atomic<bool> m_cancel{false};
    CancelSource m_cancelSource;
    std::atomic<bool> m_pause{false};
    std::atomic<bool> m_undoConsumedValue{false};
    mutable std::mutex m_textMutex;
    QString m_currentFile;
    QStringList m_errors;
    QList<OperationErrorInfo> m_structuredErrors;
    std::mutex m_pauseMutex;
    std::condition_variable m_pauseCondition;
    mutable std::mutex m_journalMutex;
    QStringList m_undoCreatedTargets;
    QList<QPair<QString, QString>> m_undoMovedPairs;
    QStringList m_undoCreatedDirectories;
    QList<UndoRecycleRecord> m_undoRecycleRecords;
    QList<UndoAttributeRecord> m_undoAttributeRecords;
    mutable std::mutex m_completedMutex;
    QStringList m_completedSources;
    mutable std::mutex m_timeMutex;
    std::chrono::steady_clock::time_point m_startTime{};
    std::chrono::steady_clock::time_point m_finishTime{};
    std::chrono::steady_clock::time_point m_pauseStarted{};
    bool m_started = false;
    bool m_finished = false;
    bool m_pauseIntervalActive = false;
    double m_accumulatedPausedSeconds = 0.0;
    bool m_verifyAfterCopy = false; // snapshotted from settings when enqueued
    std::uint64_t m_speedLimitBytesPerSecond = 0; // snapshotted; 0 = unlimited
    bool m_resumeCopies = true;                   // snapshotted
    bool m_copyAcl = false;                       // snapshotted
    int m_maxRetries = 0; // snapshotted when enqueued
    int m_retryDelayMs = 500; // snapshotted when enqueued
};

} // namespace fc
