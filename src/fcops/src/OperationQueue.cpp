#include "fcops/OperationQueue.h"

namespace fc {

OperationQueue::OperationQueue(QObject* parent)
    : QObject(parent)
{
    m_pool.setMaxThreadCount(2);
}

OperationQueue::~OperationQueue()
{
    for (Operation* operation : m_operations)
    {
        operation->requestCancel();
    }
    m_pool.clear();
    m_pool.waitForDone();
}

Operation* OperationQueue::enqueue(OperationRequest request)
{
    auto* operation = new Operation(std::move(request), this);

    connect(operation, &Operation::progressChanged, this, [this, operation] { emit operationUpdated(operation); });
    connect(operation, &Operation::finished, this, [this, operation] {
        emit operationFinished(operation);
        startQueued();
    });

    m_operations.append(operation);
    emit operationAdded(operation);
    startQueued();
    return operation;
}

const QList<Operation*>& OperationQueue::operations() const noexcept
{
    return m_operations;
}

void OperationQueue::clearFinished()
{
    const auto isFinished = [](const Operation* operation) {
        const OperationStatus status = operation->status();
        return status == OperationStatus::Succeeded || status == OperationStatus::Failed ||
               status == OperationStatus::Cancelled;
    };

    for (qsizetype index = m_operations.size() - 1; index >= 0; --index)
    {
        if (isFinished(m_operations.at(index)))
        {
            m_operations.at(index)->deleteLater();
            m_operations.removeAt(index);
        }
    }
    emit operationsCleared();
}

void OperationQueue::startQueued()
{
    int running = 0;
    for (const Operation* operation : m_operations)
    {
        if (operation->status() == OperationStatus::Running)
        {
            ++running;
        }
    }

    for (Operation* operation : m_operations)
    {
        if (running >= m_pool.maxThreadCount())
        {
            break;
        }
        if (operation->status() == OperationStatus::Queued)
        {
            ++running;
            m_pool.start([operation] { operation->run(); });
        }
    }
}

} // namespace fc
