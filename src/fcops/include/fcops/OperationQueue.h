#pragma once

#include "fcops/Operation.h"

#include <QList>
#include <QObject>
#include <QSet>
#include <QThreadPool>

#include <atomic>
#include <functional>
#include <mutex>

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

private:
    Operation* enqueueInternal(OperationRequest request,
                               const std::function<void(Operation*)>& configure = {},
                               bool pausedBeforeStart = false);
    void startQueued();
    void pruneFinished();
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
    mutable std::mutex m_snapshotMutex;
    mutable std::atomic<bool> m_savingSnapshot{false};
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
