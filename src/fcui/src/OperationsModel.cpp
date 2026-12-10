#include "fcui/OperationsModel.h"

#include "fcops/Operation.h"
#include "fcops/OperationQueue.h"

namespace fc {
namespace {

constexpr int flushIntervalMs = 200;

QString statusText(OperationStatus status)
{
    switch (status)
    {
    case OperationStatus::Queued:
        return OperationsModel::tr("Queued");
    case OperationStatus::Running:
        return OperationsModel::tr("Running");
    case OperationStatus::Paused:
        return OperationsModel::tr("Paused");
    case OperationStatus::Cancelled:
        return OperationsModel::tr("Cancelled");
    case OperationStatus::Succeeded:
        return OperationsModel::tr("Done");
    case OperationStatus::Failed:
        return OperationsModel::tr("Failed");
    }
    return {};
}

QString formatSpeed(double bytesPerSecond)
{
    if (bytesPerSecond < 1024.0)
    {
        return QStringLiteral("%1 B/s").arg(QString::number(bytesPerSecond, 'f', 0));
    }
    if (bytesPerSecond < 1024.0 * 1024.0)
    {
        return QStringLiteral("%1 KB/s").arg(QString::number(bytesPerSecond / 1024.0, 'f', 1));
    }
    return QStringLiteral("%1 MB/s").arg(QString::number(bytesPerSecond / (1024.0 * 1024.0), 'f', 1));
}

} // namespace

OperationsModel::OperationsModel(OperationQueue* queue, QObject* parent)
    : QAbstractTableModel(parent)
    , m_queue(queue)
{
    m_flushTimer.setSingleShot(true);
    m_flushTimer.setInterval(flushIntervalMs);
    connect(&m_flushTimer, &QTimer::timeout, this, &OperationsModel::flushUpdates);

    connect(m_queue, &OperationQueue::operationAdded, this, &OperationsModel::onOperationAdded);
    connect(m_queue, &OperationQueue::operationUpdated, this, &OperationsModel::onOperationUpdated);
    connect(m_queue, &OperationQueue::operationFinished, this, &OperationsModel::onOperationUpdated);
    connect(m_queue, &OperationQueue::operationsCleared, this, [this] {
        beginResetModel();
        m_operations = m_queue->operations();
        m_samples.clear();
        m_dirty.clear();
        endResetModel();
    });
}

int OperationsModel::rowCount(const QModelIndex& parent) const
{
    if (parent.isValid())
    {
        return 0;
    }
    return static_cast<int>(m_operations.size());
}

int OperationsModel::columnCount(const QModelIndex& parent) const
{
    if (parent.isValid())
    {
        return 0;
    }
    return ColumnCount;
}

int OperationsModel::rowOf(const Operation* operation) const
{
    const qsizetype row = m_operations.indexOf(const_cast<Operation*>(operation));
    return static_cast<int>(row);
}

QVariant OperationsModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() >= static_cast<int>(m_operations.size()))
    {
        return {};
    }
    const Operation* operation = m_operations.at(index.row());

    if (role == ProgressRole)
    {
        const std::uint64_t total = operation->totalBytes();
        const std::uint64_t processed = operation->processedBytes();
        if (operation->status() == OperationStatus::Succeeded)
        {
            return 100;
        }
        return total > 0 ? static_cast<int>(processed * 100 / total) : 0;
    }
    if (role != Qt::DisplayRole)
    {
        return {};
    }

    switch (index.column())
    {
    case TitleColumn:
        return operation->title();
    case ProgressColumn:
        return QString::number(data(index, ProgressRole).toInt()) + u'%';
    case StatusColumn:
        return statusText(operation->status());
    case SpeedColumn:
    {
        const auto sample = m_samples.constFind(const_cast<Operation*>(operation));
        if (sample == m_samples.constEnd() || operation->status() != OperationStatus::Running)
        {
            return {};
        }
        return formatSpeed(sample->speed);
    }
    default:
        return {};
    }
}

QVariant OperationsModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
    {
        return QAbstractTableModel::headerData(section, orientation, role);
    }
    switch (section)
    {
    case TitleColumn:
        return tr("Operation");
    case ProgressColumn:
        return tr("Progress");
    case StatusColumn:
        return tr("Status");
    case SpeedColumn:
        return tr("Speed");
    default:
        return {};
    }
}

void OperationsModel::onOperationAdded(Operation* operation)
{
    const int row = static_cast<int>(m_operations.size());
    beginInsertRows({}, row, row);
    m_operations.append(operation);
    m_samples.insert(operation, Sample{0, std::chrono::steady_clock::now(), 0.0});
    endInsertRows();
}

void OperationsModel::onOperationUpdated(Operation* operation)
{
    m_dirty.insert(operation);
    if (!m_flushTimer.isActive())
    {
        m_flushTimer.start();
    }
}

void OperationsModel::flushUpdates()
{
    const auto now = std::chrono::steady_clock::now();
    for (Operation* operation : m_dirty)
    {
        if (operation->status() == OperationStatus::Running)
        {
            Sample& sample = m_samples[operation];
            const std::uint64_t bytes = operation->processedBytes();
            const double seconds = std::chrono::duration<double>(now - sample.time).count();
            if (seconds > 0.0 && bytes >= sample.bytes)
            {
                sample.speed = static_cast<double>(bytes - sample.bytes) / seconds;
            }
            sample.bytes = bytes;
            sample.time = now;
        }
        const int row = rowOf(operation);
        if (row >= 0)
        {
            emit dataChanged(index(row, 0), index(row, ColumnCount - 1));
        }
    }
    m_dirty.clear();
}

void OperationsModel::clearFinished()
{
    m_queue->clearFinished();
}

Operation* OperationsModel::operationAt(int row) const
{
    if (row < 0 || row >= static_cast<int>(m_operations.size()))
    {
        return nullptr;
    }
    return m_operations.at(row);
}

} // namespace fc
