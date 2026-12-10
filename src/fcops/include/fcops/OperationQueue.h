#pragma once

#include "fcops/Operation.h"

#include <QList>
#include <QObject>
#include <QThreadPool>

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

    // Most recent finished operation whose undo journal is not empty.
    [[nodiscard]] Operation* lastUndoable() const;

    void clearFinished();

    // JSONL log with one record per finished operation.
    [[nodiscard]] static QString historyFilePath();

signals:
    void operationAdded(Operation* operation);
    void operationUpdated(Operation* operation);
    void operationFinished(Operation* operation);

    // Emitted when finished operations are removed from the queue (explicit
    // clear or automatic pruning); holders must drop their Operation pointers.
    void operationsCleared();

private:
    void startQueued();
    void pruneFinished();

    static constexpr qsizetype maxFinishedOperations = 50;

    QThreadPool m_pool;
    QList<Operation*> m_operations;
};

} // namespace fc
