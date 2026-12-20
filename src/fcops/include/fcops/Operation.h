#pragma once

#include "fccore/CancelToken.h"
#include "fcwin/FileOps.h"

#include <QHash>
#include <QList>
#include <QObject>
#include <QPair>
#include <QSet>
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

// A path that an operation replaced: the previous entry was renamed aside to
// backupPath so undo can put it back instead of deleting the new content.
struct UndoBackupRecord
{
    QString originalPath; // path written by the operation
    QString backupPath;   // where the previous entry was moved
};

enum class UndoBackupResult
{
    Restored,
    BackupMissing,
    Failed
};

// Puts the backup back at originalPath (displacing the current entry, which
// is removed only after the backup was restored successfully).
[[nodiscard]] UndoBackupResult restoreUndoBackup(const UndoBackupRecord& record, QString* error = nullptr);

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

// Availability of free space on a target volume. Unknown means the volume
// could not be queried (empty path, unresolvable/unready volume, negative
// availability): it is neither a yes nor a no, so callers decide explicitly
// (the preflight fails, the cross-volume move fallback still tries).
enum class FreeSpaceStatus
{
    Enough,
    NotEnough,
    Unknown,
};

// Tri-state free-space query for `directory`: a zero need is always Enough;
// an empty path or an unqueryable volume is Unknown; otherwise Enough or
// NotEnough against `neededBytes`.
[[nodiscard]] FreeSpaceStatus checkFreeSpace(std::uint64_t neededBytes, const QString& directory);

// Backwards-compatible wrapper: true only when checkFreeSpace() is Enough
// (a zero need succeeds; an unknown volume counts as not enough).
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
    // Individual tree entries (files/directories below a top-level source)
    // that finished in a previous run. Restored operations skip these so a
    // resumed copy/delete does not redo them (e.g. under an auto-renamed
    // "name (2)" target). Persisted by OperationQueue alongside
    // completedSources(); old snapshots simply have no elements.
    [[nodiscard]] QStringList completedElements() const;
    void setCompletedElements(QStringList elements); // restored by OperationQueue
    // Resolved destination per (source, target directory), persisted so a
    // resumed operation continues in the same partial target instead of
    // auto-renaming the whole tree to "name (2)".
    [[nodiscard]] QHash<QString, QString> resolvedTargets() const;
    void setResolvedTargets(QHash<QString, QString> targets);
    // Snapshot of operations/speedLimitBytesPerSec (alias
    // operations/speedLimitBytesPerSecond); 0 = unlimited.
    [[nodiscard]] std::uint64_t speedLimitBytesPerSecond() const noexcept;
    [[nodiscard]] QList<OperationErrorInfo> structuredErrors() const;
    // Seconds spent in Running state (paused time excluded); frozen once finished.
    [[nodiscard]] double activeElapsedSeconds() const;
    // processedBytes() / activeElapsedSeconds(), or 0 while nothing is measurable.
    [[nodiscard]] double bytesPerSecond() const;
    [[nodiscard]] int effectiveMaxRetries() const noexcept;
    [[nodiscard]] int retryDelayMs() const noexcept;
    [[nodiscard]] int priority() const noexcept; // atomic: UI may change it while queued/running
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
    [[nodiscard]] QList<UndoBackupRecord> undoBackupRecords() const;
    [[nodiscard]] bool undoConsumed() const noexcept;
    void markUndoConsumed();

    // Replaces the undo journal and error list; used by OperationQueue when a
    // persisted snapshot is restored, before the operation is started.
    void restoreUndoJournal(const QStringList& createdTargets,
                            const QList<QPair<QString, QString>>& movedPairs,
                            const QStringList& createdDirectories,
                            const QList<UndoRecycleRecord>& recycleRecords,
                            const QList<UndoAttributeRecord>& attributeRecords,
                            const QList<UndoBackupRecord>& backupRecords = {});
    void restoreErrors(const QList<OperationErrorInfo>& errors);

    // True once the worker function returned (after the final finished
    // signal). The queue must not delete an operation before that.
    [[nodiscard]] bool hasRunReturned() const noexcept;
    void markRunReturned() noexcept;

    // Marks an operation that carries an undo journal collected elsewhere
    // (e.g. the UI's direct archive extraction) as finished successfully
    // without ever running it. No finished() signal is emitted.
    void markAdoptedAsFinished();

    void requestCancel();
    void setPaused(bool paused);

    // Runs on a worker thread.
    void run();

    // Last-resort handler used by OperationQueue when run() throws: records
    // the error and finishes the operation so the queue cannot wedge.
    void failAfterException(const QString& message);

signals:
    void progressChanged();
    void statusChanged();
    void finished();
    // A top-level source was completed and journaled. Tree elements are
    // journaled too, but without a per-element signal: the queue persists
    // them with its snapshots (taken on status changes and at finish).
    void elementCompleted();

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

    // Scan-ahead pass over the sources before work starts: walks the trees
    // (cancellable, pause-aware) accumulating the byte total and publishing
    // it progressively. nullopt when cancelled mid-scan.
    std::optional<std::uint64_t> scanAheadTotalSize();
    // Byte size of a source tree, listed through win::listDirectory. Listing
    // failures are recorded as structured errors (never treated as empty).
    [[nodiscard]] std::uint64_t treeSize(const QString& path);
    // Outcome of conflict resolution for one source/target pair. An empty
    // `target` with failed == false means "skipped by the conflict policy";
    // failed == true means the target could not be resolved (AutoRename ran
    // out of names, a VFS probe failed) and must be recorded as an error,
    // never silently treated as a policy skip.
    struct TargetResolution
    {
        QString target;
        bool failed = false;
        QString error; // failure detail; empty when already reported elsewhere
        unsigned long errorCode = 0;

        [[nodiscard]] static TargetResolution success(const QString& path)
        {
            return TargetResolution{path, false, {}, 0};
        }
        [[nodiscard]] static TargetResolution skip() { return TargetResolution{{}, false, {}, 0}; }
        [[nodiscard]] static TargetResolution failure(const QString& message, unsigned long code = 0)
        {
            return TargetResolution{{}, true, message, code};
        }
    };
    TargetResolution resolveTarget(const QString& source, const QFileInfo& info, const QString& targetDirectory) const;
    TargetResolution resolveTargetForCandidate(const QString& source, const QFileInfo& info, const QString& candidate,
                                               const QString& fallbackDirectory) const;
    void copyOneFile(const QString& source, const QString& target, bool topLevel = true,
                     std::optional<std::uint64_t> knownSourceSize = std::nullopt, bool throttleMove = false,
                     bool targetKnownNew = false);
    void copyTree(const QString& sourceDirectory, const QString& targetDirectory, bool trackElements = true,
                  bool throttleNestedMoves = false, bool targetIsFresh = false);
    // Hashes source and target (SHA-256). On mismatch/unreadable target the
    // bad target is removed (renamed to "<target>.fcbad" when removal fails)
    // and a structured error is recorded; returns false then, and also when
    // cancelled mid-verification. True only when the hashes match.
    bool verifyCopy(const QString& source, const QString& target);
    // Blocks (pause- and cancel-aware) until `bytes` fits in the process-wide
    // rate-limit bucket. Used by the transfers that do not go through
    // win::copyFileStreamed (VFS whole-file copies, cross-volume moves,
    // Split/Combine), so the configured total cap holds for them too and
    // parallel operations share it. Returns false when cancelled.
    bool waitForSpeedLimit(std::uint64_t bytes);
    // Deletes a local tree element by element (post-order) in one pass,
    // checking pause/cancel before every entry and journaling each removed
    // element when `honorCompletedElements` is set. Directories are listed
    // once (win::listDirectory) and every entry is removed non-recursively
    // (win::deleteEntry) using the attributes/size from that listing.
    // `doneBytes` is advanced per removed file and reported on top of `base`
    // when `accountProgress` is set (not set when the bytes were already
    // counted, e.g. after a copy-then-delete move). When `discoveredBytes` is
    // given, the regular-file bytes found while walking are added to it (and
    // to m_total when accounting progress), so Delete needs no scan-ahead.
    // True only when the whole tree - including the root - was removed.
    // `honorCompletedElements` is false for the delete phase of a
    // copy-then-delete move, whose copy phase already journaled the same
    // source paths as elements - those must not skip the remaining dirs, and
    // there is nothing left to resume, so nothing new is journaled either.
    bool deleteTreeChecked(const QString& source, std::uint64_t base, std::uint64_t& doneBytes,
                           bool accountProgress = true, bool honorCompletedElements = true,
                           std::uint64_t* discoveredBytes = nullptr);
    void recordCreatedTarget(const QString& path);
    void recordMovedPair(const QString& source, const QString& target);
    void recordCreatedDirectory(const QString& path);
    void recordUndoRecycleRecord(const UndoRecycleRecord& record);
    void recordUndoAttributeRecord(const UndoAttributeRecord& record);
    void recordUndoBackupRecord(const UndoBackupRecord& record);
    void removeUndoBackupRecord(const QString& originalPath);
    void recordCompletedSource(const QString& source);
    [[nodiscard]] bool isCompletedSource(const QString& source) const;
    void recordCompletedElement(const QString& source);
    [[nodiscard]] bool isCompletedElement(const QString& source) const;
    void runCopyOrMove();
    void runDelete(bool recycle);
    void runCreateDirectory();
    // Transfers involving a VFS location (either side) or an archive://
    // source. Downloads and archive entries stream chunk by chunk;
    // uploads go through a spool file plus the provider's whole-file
    // writeFile() (see runVfsCopyOrMove). The local-only paths above keep
    // their streaming/progress machinery.
    [[nodiscard]] bool involvesVfs() const;
    [[nodiscard]] bool involvesArchive() const;
    void runVfsCopyOrMove();
    // `recycle` comes from a Recycle operation involving a VFS location:
    // remote entries are then refused with a structured error instead of
    // being permanently deleted, while local entries are really recycled.
    void runVfsDelete(bool recycle);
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
    std::atomic<int> m_priority{0};
    std::atomic<bool> m_cancel{false};
    std::atomic<bool> m_runReturned{false};
    CancelSource m_cancelSource;
    std::atomic<bool> m_pause{false};
    std::atomic<bool> m_undoConsumedValue{false};
    // A Move copied its sources but could not delete them: undoing by
    // recycling the copy would lose the already-deleted source files.
    std::atomic<bool> m_undoUnsafe{false};
    mutable std::mutex m_textMutex;
    QString m_currentFile;
    QStringList m_errors;
    QList<OperationErrorInfo> m_structuredErrors;
    std::atomic<qsizetype> m_errorCount{0}; // lock-free errorCount()
    std::mutex m_pauseMutex;
    std::condition_variable m_pauseCondition;
    mutable std::mutex m_journalMutex;
    QStringList m_undoCreatedTargets;
    QList<QPair<QString, QString>> m_undoMovedPairs;
    QStringList m_undoCreatedDirectories;
    QList<UndoRecycleRecord> m_undoRecycleRecords;
    QList<UndoAttributeRecord> m_undoAttributeRecords;
    QList<UndoBackupRecord> m_undoBackupRecords;
    mutable std::mutex m_completedMutex; // guards the lists and their lookup sets
    QStringList m_completedSources;
    QSet<QString> m_completedSourceSet;
    mutable QStringList m_completedElements;
    QSet<QString> m_completedElementSet;
    // Elements recorded during this run are grouped by their top-level
    // source so completing a source drops them in O(k) instead of scanning
    // every recorded element. Restored elements have no recorded owner and
    // live in m_ungroupedElements (checked by path only when present).
    QHash<QString, QStringList> m_completedElementGroups;
    QStringList m_ungroupedElements;
    mutable bool m_completedElementsStale = false;
    QString m_currentRootSource; // worker thread only: top-level source being processed
    mutable std::mutex m_resolvedTargetsMutex;
    QHash<QString, QString> m_resolvedTargets; // "source\ntargetDirectory" -> target
    // Conflict-policy skips in the current run (worker thread only). A Move
    // must never delete its source when anything below it was skipped: the
    // skipped item would then exist nowhere.
    qsizetype m_skippedElements = 0;
    mutable std::mutex m_timeMutex;
    std::chrono::steady_clock::time_point m_startTime{};
    std::chrono::steady_clock::time_point m_finishTime{};
    std::chrono::steady_clock::time_point m_pauseStarted{};
    std::chrono::steady_clock::time_point m_lastProgressEmit{}; // worker thread only
    std::chrono::steady_clock::time_point m_lastCurrentFileEmit{}; // worker thread only
    bool m_started = false;
    bool m_finished = false;
    bool m_pauseIntervalActive = false;
    double m_accumulatedPausedSeconds = 0.0;
    bool m_verifyAfterCopy = false; // snapshotted from settings when enqueued
    std::uint64_t m_speedLimitBytesPerSecond = 0; // snapshotted; 0 = unlimited
    bool m_resumeCopies = false;                  // snapshotted; opt-in resumable streamed copies
    bool m_copyAcl = false;                       // snapshotted
    int m_maxRetries = 0; // snapshotted when enqueued
    int m_retryDelayMs = 500; // snapshotted when enqueued
    QHash<QString, bool> m_sameVolumeToTarget;       // worker thread only; "source\ntarget" -> same volume
    QHash<QString, std::uint64_t> m_scannedSourceSizes; // filled by scanAheadTotalSize (raw bytes per source)
};

} // namespace fc
