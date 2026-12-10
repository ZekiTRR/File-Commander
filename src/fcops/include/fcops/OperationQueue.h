#pragma once

#include "fcops/Operation.h"

#include <QList>
#include <QObject>
#include <QThreadPool>

namespace fc {

// Owns operations, runs them on a bounded pool and keeps their lifetime safe.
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
    void clearFinished();

signals:
    void operationAdded(Operation* operation);
    void operationUpdated(Operation* operation);
    void operationFinished(Operation* operation);
    void operationsCleared();

private:
    void startQueued();

    QThreadPool m_pool;
    QList<Operation*> m_operations;
};

} // namespace fc
