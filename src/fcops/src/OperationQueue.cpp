#include "fcops/OperationQueue.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

#include <mutex>

namespace fc {
namespace {

constexpr qsizetype maxHistoryLines = 2000;

QString operationTypeName(OperationType type)
{
    switch (type)
    {
    case OperationType::Copy:
        return QStringLiteral("Copy");
    case OperationType::Move:
        return QStringLiteral("Move");
    case OperationType::Delete:
        return QStringLiteral("Delete");
    case OperationType::Recycle:
        return QStringLiteral("Recycle");
    case OperationType::CreateDirectory:
        return QStringLiteral("CreateDirectory");
    case OperationType::Wipe:
        return QStringLiteral("Wipe");
    case OperationType::Split:
        return QStringLiteral("Split");
    case OperationType::Combine:
        return QStringLiteral("Combine");
    }
    return {};
}

QString operationStatusName(OperationStatus status)
{
    switch (status)
    {
    case OperationStatus::Queued:
        return QStringLiteral("Queued");
    case OperationStatus::Running:
        return QStringLiteral("Running");
    case OperationStatus::Paused:
        return QStringLiteral("Paused");
    case OperationStatus::Cancelled:
        return QStringLiteral("Cancelled");
    case OperationStatus::Succeeded:
        return QStringLiteral("Succeeded");
    case OperationStatus::Failed:
        return QStringLiteral("Failed");
    }
    return {};
}

// Serializes history writes: operations can finish on several worker threads.
std::mutex& historyMutex()
{
    static std::mutex mutex;
    return mutex;
}

// Cached line count of the history file; -1 until the file is first inspected.
qsizetype& historyLineCount()
{
    static qsizetype count = -1;
    return count;
}

qsizetype countHistoryLines(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return 0;
    }
    return file.readAll().count('\n');
}

void trimHistoryFile(const QString& path)
{
    QFile input(path);
    if (!input.open(QIODevice::ReadOnly))
    {
        historyLineCount() = 0;
        return;
    }
    QList<QByteArray> lines = input.readAll().split('\n');
    input.close();
    lines.removeAll(QByteArray());
    while (lines.size() > maxHistoryLines)
    {
        lines.removeFirst();
    }

    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly))
    {
        historyLineCount() = lines.size();
        return;
    }
    for (const QByteArray& line : lines)
    {
        output.write(line);
        output.write("\n");
    }
    output.commit();
    historyLineCount() = lines.size();
}

// Runs on the worker thread that finished the operation, so the UI thread
// never touches the log file.
void appendHistoryRecord(const Operation* operation)
{
    QJsonObject record;
    record.insert(QStringLiteral("timestamp"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    record.insert(QStringLiteral("type"), operationTypeName(operation->request().type));
    record.insert(QStringLiteral("title"), operation->title());
    record.insert(QStringLiteral("status"), operationStatusName(operation->status()));
    record.insert(QStringLiteral("errors"), static_cast<int>(operation->errors().size()));
    record.insert(QStringLiteral("sources"), static_cast<int>(operation->request().sources.size()));

    const std::lock_guard lock(historyMutex());
    const QString path = OperationQueue::historyFilePath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append))
    {
        return;
    }
    QByteArray line = QJsonDocument(record).toJson(QJsonDocument::Compact);
    line.append('\n');
    file.write(line);
    file.close();

    if (historyLineCount() < 0)
    {
        historyLineCount() = countHistoryLines(path);
    }
    ++historyLineCount();
    if (historyLineCount() > maxHistoryLines)
    {
        trimHistoryFile(path);
    }
}

bool isFinishedStatus(OperationStatus status) noexcept
{
    return status == OperationStatus::Succeeded || status == OperationStatus::Failed ||
           status == OperationStatus::Cancelled;
}

} // namespace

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

    // Direct connection: the history record is written on the worker thread
    // before the UI thread handles the finished signal.
    connect(operation, &Operation::finished, operation, [operation] { appendHistoryRecord(operation); },
            Qt::DirectConnection);
    connect(operation, &Operation::progressChanged, this, [this, operation] { emit operationUpdated(operation); });
    connect(operation, &Operation::finished, this, [this, operation] {
        emit operationFinished(operation);
        pruneFinished();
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

Operation* OperationQueue::lastUndoable() const
{
    for (auto it = m_operations.crbegin(); it != m_operations.crend(); ++it)
    {
        Operation* operation = *it;
        if (isFinishedStatus(operation->status()) && operation->canUndo())
        {
            return operation;
        }
    }
    return nullptr;
}

void OperationQueue::clearFinished()
{
    for (qsizetype index = m_operations.size() - 1; index >= 0; --index)
    {
        if (isFinishedStatus(m_operations.at(index)->status()))
        {
            m_operations.at(index)->deleteLater();
            m_operations.removeAt(index);
        }
    }
    emit operationsCleared();
}

QString OperationQueue::historyFilePath()
{
    const QString directory = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return QDir(directory).filePath(QStringLiteral("operations-history.jsonl"));
}

void OperationQueue::pruneFinished()
{
    qsizetype finished = 0;
    for (const Operation* operation : m_operations)
    {
        if (isFinishedStatus(operation->status()))
        {
            ++finished;
        }
    }
    if (finished <= maxFinishedOperations)
    {
        return;
    }

    bool removed = false;
    for (qsizetype index = 0; index < m_operations.size() && finished > maxFinishedOperations;)
    {
        if (isFinishedStatus(m_operations.at(index)->status()))
        {
            m_operations.at(index)->deleteLater();
            m_operations.removeAt(index);
            --finished;
            removed = true;
        }
        else
        {
            ++index;
        }
    }
    if (removed)
    {
        emit operationsCleared();
    }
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
