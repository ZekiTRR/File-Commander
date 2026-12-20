#include "fcui/OperationsModel.h"

#include "fcops/Operation.h"
#include "fcops/OperationQueue.h"

#include <QFileInfo>

#include <algorithm>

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
    if (bytesPerSecond < 1024.0 * 1024.0 * 1024.0)
    {
        return QStringLiteral("%1 MB/s").arg(QString::number(bytesPerSecond / (1024.0 * 1024.0), 'f', 1));
    }
    return QStringLiteral("%1 GB/s").arg(QString::number(bytesPerSecond / (1024.0 * 1024.0 * 1024.0), 'f', 1));
}

QString formatEta(double seconds)
{
    const auto totalSeconds = static_cast<qint64>(std::max(0.0, seconds) + 0.5);
    const qint64 hours = totalSeconds / 3600;
    const qint64 minutes = (totalSeconds % 3600) / 60;
    const qint64 secs = totalSeconds % 60;
    if (hours > 0)
    {
        return QStringLiteral("%1:%2:%3").arg(hours).arg(minutes, 2, 10, QLatin1Char('0')).arg(
            secs, 2, 10, QLatin1Char('0'));
    }
    if (minutes > 0)
    {
        return QStringLiteral("%1:%2").arg(minutes, 2, 10, QLatin1Char('0')).arg(secs, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1 s").arg(secs);
}

} // namespace

OperationsModel::OperationsModel(OperationQueue* queue, QObject* parent)
    : QAbstractTableModel(parent)
    , m_queue(queue)
{
    m_flushTimer.setSingleShot(true);
    m_flushTimer.setInterval(flushIntervalMs);
    connect(&m_flushTimer, &QTimer::timeout, this, &OperationsModel::flushUpdates);

    // Seed with operations enqueued before this model was created (e.g.
    // restored from the queue snapshot during startup).
    m_operations = queue->operations();
    for (Operation* operation : m_operations)
    {
        m_samples.insert(operation, Sample{operation->processedBytes(), std::chrono::steady_clock::now(), 0.0});
    }

    connect(m_queue, &OperationQueue::operationAdded, this, &OperationsModel::onOperationAdded);
    connect(m_queue, &OperationQueue::operationUpdated, this, &OperationsModel::onOperationUpdated);
    connect(m_queue, &OperationQueue::operationFinished, this, &OperationsModel::onOperationUpdated);
    connect(m_queue, &OperationQueue::operationReordered, this, &OperationsModel::onOperationUpdated);
    connect(m_queue, &OperationQueue::operationsCleared, this, [this] {
        beginResetModel();
        m_operations = m_queue->operations();
        m_samples.clear();
        m_dirty.clear();
        m_cachedFileNames.clear();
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
    case PriorityColumn:
        return operation->request().priority;
    case FileColumn:
    {
        const QString current = operation->currentFile();
        if (current.isEmpty())
        {
            return {};
        }
        // QFileInfo is only built when the operation's current file changes;
        // repaints for the same file reuse the memoized leaf name.
        Operation* const key = const_cast<Operation*>(operation);
        QString fileName;
        const auto cached = m_cachedFileNames.constFind(key);
        if (cached != m_cachedFileNames.constEnd() && cached->sourcePath == current)
        {
            fileName = cached->fileName;
        }
        else
        {
            fileName = QFileInfo(current).fileName();
            m_cachedFileNames.insert(key, CachedFileName{current, fileName});
        }
        QString text = fileName;
        if (operation->currentFileCount() > 0)
        {
            text.prepend(QStringLiteral("[%1/%2] ").arg(operation->currentFileIndex() + 1).arg(operation->currentFileCount()));
        }
        if (operation->currentFileTotal() > 0)
        {
            const auto percent = static_cast<int>(operation->currentFileDone() * 100 / operation->currentFileTotal());
            text += QStringLiteral(" — %1%").arg(percent);
        }
        return text;
    }
    case EtaColumn:
    {
        const auto sample = m_samples.constFind(const_cast<Operation*>(operation));
        const std::uint64_t total = operation->totalBytes();
        const std::uint64_t processed = operation->processedBytes();
        if (sample == m_samples.constEnd() || operation->status() != OperationStatus::Running || sample->speed <= 0.0 ||
            total == 0 || processed >= total)
        {
            return {};
        }
        return formatEta(static_cast<double>(total - processed) / sample->speed);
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
    case PriorityColumn:
        return tr("Priority");
    case FileColumn:
        return tr("Current File");
    case EtaColumn:
        return tr("Remaining");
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
        Sample& sample = m_samples[operation];
        const OperationStatus status = operation->status();
        const std::uint64_t bytes = operation->processedBytes();
        if (status == OperationStatus::Running && sample.lastStatus == OperationStatus::Running)
        {
            const double seconds = std::chrono::duration<double>(now - sample.time).count();
            if (seconds > 0.0 && bytes >= sample.bytes)
            {
                const double instant = static_cast<double>(bytes - sample.bytes) / seconds;
                // Exponential smoothing keeps speed/ETA readable on bursty I/O.
                sample.speed = sample.speed <= 0.0 ? instant : 0.7 * sample.speed + 0.3 * instant;
            }
        }
        // Re-baseline while not running (paused/queued) so the first sample
        // after a resume is not skewed by the paused duration.
        sample.bytes = bytes;
        sample.time = now;
        sample.lastStatus = status;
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
