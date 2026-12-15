#pragma once

#include "fcops/Operation.h"

#include <QFuture>
#include <QList>
#include <QObject>
#include <QSet>
#include <QThreadPool>

#include <atomic>
#include <functional>
#include <mutex>

class QTimer;

namespace fc {

// Owns operations, runs them on a bounded pool and keeps their lifetime safe.
// The last few finished operations are retained so their undo journal is still
// available; every finished operation is also appended to a JSONL history log.
class OperationQueue final : public QObject
{
    Q_OBJECT

public:
    explicit OperationQueue(QObject* parent = nullptr);
    ~OperationQueue() override;

    OperationQueue(const OperationQueue&) = delete;
    OperationQueue& operator=(const OperationQueue&) = delete;

    Operation* enqueue(OperationRequest request);
    [[nodiscard]] const QList<Operation*>& operations() const noexcept;

    // Registers an already-finished operation carrying an undo journal
    // collected outside the queue (e.g. the UI's direct archive extraction).
    // It never runs and is immediately Succeeded, so lastUndoable()/Ctrl+Z
    // can consume it; it is pruned like any other finished operation.
    Operation* adoptUndoRecord(OperationRequest request, const QStringList& createdTargets,
                               const QStringList& createdDirectories, const QList<UndoBackupRecord>& backups);

    // Most recent finished operation whose undo journal is not empty.
    [[nodiscard]] Operation* lastUndoable() const;

    // Redo stack: original requests of operations that were undone.
    // Enqueueing a fresh (non-undo) operation clears it, like editors do.
    void pushRedo(OperationRequest request);
    [[nodiscard]] bool canRedo() const;
    Operation* redoLastOperation();

    void clearFinished();

    // Parallelism for the pool, from operations/maxParallel (default 2, 1..16).
    [[nodiscard]] static int maxParallelFromSettings();
    void setMaxParallelOperations(int maxParallel);
    [[nodiscard]] int maxParallelOperations() const;

    // Re-prioritizes a queued operation and starts waiting work if a slot is free.
    void setOperationPriority(Operation* operation, int priority);
    // Enqueues a fresh copy of a failed operation (sources that still have a
    // recorded error and still exist are retried). Nullptr unless Failed.
    Operation* retryOperation(Operation* operation);

    // Queue snapshot persisted across restarts (unfinished operations only).
    [[nodiscard]] static QString queueSnapshotPath();
    // Overrides the snapshot location for this queue. An empty path disables
    // persistence for this instance (secondary windows must not own it).
    void setQueueSnapshotPath(QString path);
    // Explicit flush: waits for a debounced/background write and then writes
    // the current state synchronously, so the file is up to date on return.
    // Hot paths (enqueue/status/finish) use the debounced background writer
    // instead; call this on shutdown and when a caller needs the file now.
    // From a foreign thread it only schedules a save (m_operations cannot be
    // captured safely there) unless it can hand the flush to the queue thread.
    void saveQueueSnapshot() const;
    // Restores unfinished operations from the snapshot, paused, and returns
    // how many were restored. A missing or corrupt file restores nothing.
    int restoreQueueSnapshot();

    // JSONL log with one record per finished operation.
    [[nodiscard]] static QString historyFilePath();
    // Overrides the history location for this queue (empty restores the default).
    void setHistoryFilePath(QString path);

signals:
    void operationAdded(Operation* operation);
    void operationUpdated(Operation* operation);
    void operationFinished(Operation* operation);
    void operationReordered(Operation* operation);

    // Emitted when finished operations are removed from the queue (explicit
    // clear or automatic pruning); holders must drop their Operation pointers.
    void operationsCleared();
    void redoStackChanged();
    // Emitted on the queue's thread when the debounced snapshot write failed
    // (the error is also logged); the file on disk may then be stale.
    void queueSnapshotSaveFailed(const QString& error);

private:
    Operation* enqueueInternal(OperationRequest request,
                               const std::function<void(Operation*)>& configure = {},
                               bool pausedBeforeStart = false);
    void startQueued();
    void pruneFinished();
    // Marks the snapshot dirty and (re)starts the debounce timer. Cheap and
    // safe from any thread: foreign threads only post the request to the
    // queue's thread, they never touch m_operations.
    void scheduleQueueSnapshotSave();
    // Captures the operation state on the queue thread and hands the JSON
    // serialization + file write to a background thread (single writer).
    void startQueueSnapshotWrite();
    void onQueueSnapshotWriteFinished(quint64 epoch, bool success, const QString& error);
    // Writes the current state synchronously on the queue thread, first
    // waiting for an in-flight background write so the newest state wins.
    void flushQueueSnapshot();
    [[nodiscard]] QString effectiveSnapshotPath() const;
    [[nodiscard]] QString effectiveHistoryFilePath() const;

    static constexpr qsizetype maxFinishedOperations = 50;

    QThreadPool m_pool;
    QList<Operation*> m_operations;
    QList<OperationRequest> m_redoStack;
    // Operations handed to the pool (already Running/Paused, or dispatched but
    // not yet scheduled by a pool thread). Guards the concurrency limit.
    QSet<Operation*> m_dispatched;
    std::atomic<int> m_maxParallel{2};
    std::atomic<qint64> m_nextSequence{1};
    // Snapshot writer state. All accesses happen on the queue's thread (or
    // under the mutex from the destructor); the serialized payload itself is
    // owned by the background task, never by this object.
    mutable std::mutex m_snapshotMutex;
    mutable bool m_snapshotDirty = false;
    mutable bool m_snapshotWriting = false;
    // Generation of the newest write request: a completion callback from an
    // older write must not touch the writer state (its snapshot is stale and
    // could otherwise start a second writer next to the current one).
    mutable quint64 m_snapshotEpoch = 0;
    mutable QFuture<void> m_snapshotWrite;
    QTimer* m_snapshotTimer = nullptr; // debounces snapshot writes, queue thread
    // Set while restoreQueueSnapshot() is replaying entries: enqueueInternal
    // must not rewrite the snapshot after every restored operation (that is
    // quadratic and a crash would keep only the entries restored so far).
    bool m_suppressSnapshotSaves = false;
    mutable std::mutex m_overrideMutex;
    QString m_snapshotPathOverride;
    bool m_snapshotPathOverrideSet = false;
    QString m_historyFilePathOverride;
};

} // namespace fc
