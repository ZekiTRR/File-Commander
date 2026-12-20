#include "fcops/OperationQueue.h"

#include "fccore/Settings.h"

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QPointer>
#include <QSaveFile>
#include <QThread>
#include <QTimeZone>
#include <QTimer>
#include <QtConcurrentRun>

#include <algorithm>
#include <exception>
#include <limits>
#include <mutex>
#include <optional>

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
    case OperationType::Extract:
        return QStringLiteral("Extract");
    case OperationType::SetAttributes:
        return QStringLiteral("SetAttributes");
    }
    return {};
}

std::optional<OperationType> operationTypeFromName(const QString& name)
{
    const std::pair<const char*, OperationType> entries[] = {
        {"Copy", OperationType::Copy},       {"Move", OperationType::Move},
        {"Delete", OperationType::Delete},   {"Recycle", OperationType::Recycle},
        {"CreateDirectory", OperationType::CreateDirectory}, {"Wipe", OperationType::Wipe},
        {"Split", OperationType::Split},     {"Combine", OperationType::Combine},
        {"Extract", OperationType::Extract}, {"SetAttributes", OperationType::SetAttributes},
    };
    for (const auto& [key, candidate] : entries)
    {
        if (name.compare(QLatin1String(key), Qt::CaseInsensitive) == 0)
        {
            return candidate;
        }
    }
    return std::nullopt;
}

QString conflictPolicyName(ConflictPolicy policy)
{
    switch (policy)
    {
    case ConflictPolicy::Overwrite:
        return QStringLiteral("Overwrite");
    case ConflictPolicy::Skip:
        return QStringLiteral("Skip");
    case ConflictPolicy::AutoRename:
        return QStringLiteral("AutoRename");
    case ConflictPolicy::Ask:
        return QStringLiteral("Ask");
    case ConflictPolicy::Newer:
        return QStringLiteral("Newer");
    case ConflictPolicy::Older:
        return QStringLiteral("Older");
    }
    return QStringLiteral("AutoRename");
}

std::optional<ConflictPolicy> conflictPolicyFromName(const QString& name)
{
    const std::pair<const char*, ConflictPolicy> entries[] = {
        {"Overwrite", ConflictPolicy::Overwrite}, {"Skip", ConflictPolicy::Skip},
        {"AutoRename", ConflictPolicy::AutoRename}, {"Rename", ConflictPolicy::AutoRename},
        {"Ask", ConflictPolicy::Ask},               {"Newer", ConflictPolicy::Newer},
        {"Older", ConflictPolicy::Older},
    };
    for (const auto& [key, candidate] : entries)
    {
        if (name.compare(QLatin1String(key), Qt::CaseInsensitive) == 0)
        {
            return candidate;
        }
    }
    return std::nullopt;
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

bool isFinishedStatus(OperationStatus status) noexcept
{
    return status == OperationStatus::Succeeded || status == OperationStatus::Failed ||
           status == OperationStatus::Cancelled;
}

QJsonObject timesToJson(const win::FileTimesSpec& times)
{
    const auto millis = [](const std::optional<QDateTime>& value) -> qint64 {
        return value.has_value() ? value->toMSecsSinceEpoch() : -1;
    };
    QJsonObject object;
    object.insert(QStringLiteral("createdMs"), millis(times.created));
    object.insert(QStringLiteral("modifiedMs"), millis(times.modified));
    object.insert(QStringLiteral("accessedMs"), millis(times.accessed));
    return object;
}

win::FileTimesSpec timesFromJson(const QJsonValue& value)
{
    win::FileTimesSpec times;
    if (!value.isObject())
    {
        return times;
    }
    const QJsonObject object = value.toObject();
    const auto fromMillis = [&object](const char* key) -> std::optional<QDateTime> {
        const auto it = object.find(QLatin1String(key));
        if (it == object.end())
        {
            return std::nullopt;
        }
        const qint64 millis = it.value().toVariant().toLongLong();
        if (millis == -1)
        {
            return std::nullopt;
        }
        const QDateTime dateTime = QDateTime::fromMSecsSinceEpoch(millis, QTimeZone::utc());
        if (!dateTime.isValid())
        {
            return std::nullopt;
        }
        return dateTime;
    };
    times.created = fromMillis("createdMs");
    times.modified = fromMillis("modifiedMs");
    times.accessed = fromMillis("accessedMs");
    return times;
}

QJsonArray jsonStringArray(const QStringList& values)
{
    QJsonArray array;
    for (const QString& value : values)
    {
        array.append(value);
    }
    return array;
}

QStringList stringListFromJson(const QJsonValue& value)
{
    QStringList result;
    if (value.isArray())
    {
        for (const QJsonValue& item : value.toArray())
        {
            if (item.isString())
            {
                result.append(item.toString());
            }
        }
    }
    else if (value.isString())
    {
        result.append(value.toString());
    }
    return result;
}

std::uint64_t jsonUInt64(const QJsonValue& value)
{
    if (value.isString())
    {
        return value.toString().toULongLong();
    }
    bool ok = false;
    const unsigned long long result = value.toVariant().toULongLong(&ok);
    return ok ? static_cast<std::uint64_t>(result) : 0;
}

QJsonObject requestToJson(const OperationRequest& request)
{
    QJsonObject object;
    object.insert(QStringLiteral("type"), operationTypeName(request.type));
    object.insert(QStringLiteral("sources"), jsonStringArray(request.sources));
    object.insert(QStringLiteral("targetDirectory"), request.targetDirectory);
    if (!request.targetDirectories.isEmpty())
    {
        object.insert(QStringLiteral("targetDirectories"), jsonStringArray(request.targetDirectories));
    }
    object.insert(QStringLiteral("conflictPolicy"), conflictPolicyName(request.conflictPolicy));

    QJsonObject perSource;
    for (auto it = request.perSourcePolicies.constBegin(); it != request.perSourcePolicies.constEnd(); ++it)
    {
        perSource.insert(it.key(), conflictPolicyName(it.value()));
    }
    object.insert(QStringLiteral("perSourcePolicies"), perSource);

    object.insert(QStringLiteral("priority"), request.priority);
    object.insert(QStringLiteral("maxRetries"), request.maxRetries);
    object.insert(QStringLiteral("isUndo"), request.isUndo);
    if (request.option <= static_cast<std::uint64_t>(std::numeric_limits<qint64>::max()))
    {
        object.insert(QStringLiteral("option"), static_cast<qint64>(request.option));
    }
    else
    {
        object.insert(QStringLiteral("option"), QString::number(request.option));
    }
    object.insert(QStringLiteral("attributeSetMask"), static_cast<qint64>(request.attributeSetMask));
    object.insert(QStringLiteral("attributeClearMask"), static_cast<qint64>(request.attributeClearMask));
    object.insert(QStringLiteral("times"), timesToJson(request.times));
    return object;
}

bool requestFromJson(const QJsonObject& object, OperationRequest& request)
{
    if (object.isEmpty())
    {
        return false;
    }

    const QJsonValue typeValue = object.value(QStringLiteral("type"));
    if (typeValue.isDouble())
    {
        const int numeric = typeValue.toInt();
        if (numeric < static_cast<int>(OperationType::Copy) || numeric > static_cast<int>(OperationType::SetAttributes))
        {
            return false;
        }
        request.type = static_cast<OperationType>(numeric);
    }
    else
    {
        const auto type = operationTypeFromName(typeValue.toString());
        if (!type)
        {
            return false;
        }
        request.type = *type;
    }

    request.sources = stringListFromJson(object.value(QStringLiteral("sources")));
    request.targetDirectory = object.value(QStringLiteral("targetDirectory")).toString();
    request.targetDirectories = stringListFromJson(object.value(QStringLiteral("targetDirectories")));
    if (const auto policy = conflictPolicyFromName(object.value(QStringLiteral("conflictPolicy")).toString()))
    {
        request.conflictPolicy = *policy;
    }

    request.perSourcePolicies.clear();
    const QJsonObject perSource = object.value(QStringLiteral("perSourcePolicies")).toObject();
    for (auto it = perSource.constBegin(); it != perSource.constEnd(); ++it)
    {
        if (const auto policy = conflictPolicyFromName(it.value().toString()))
        {
            request.perSourcePolicies.insert(it.key(), *policy);
        }
    }

    request.priority = object.value(QStringLiteral("priority")).toInt();
    request.maxRetries =
        object.contains(QStringLiteral("maxRetries")) ? object.value(QStringLiteral("maxRetries")).toInt() : -1;
    request.isUndo = object.value(QStringLiteral("isUndo")).toBool();
    request.option = object.contains(QStringLiteral("option")) ? jsonUInt64(object.value(QStringLiteral("option"))) : 0;
    request.attributeSetMask =
        static_cast<std::uint32_t>(object.value(QStringLiteral("attributeSetMask")).toVariant().toUInt());
    request.attributeClearMask =
        static_cast<std::uint32_t>(object.value(QStringLiteral("attributeClearMask")).toVariant().toUInt());
    request.times = timesFromJson(object.value(QStringLiteral("times")));
    return true;
}

QJsonArray errorsToJson(const QList<OperationErrorInfo>& errors)
{
    QJsonArray array;
    for (const OperationErrorInfo& error : errors)
    {
        QJsonObject object;
        object.insert(QStringLiteral("source"), error.source);
        object.insert(QStringLiteral("message"), error.message);
        object.insert(QStringLiteral("code"), static_cast<qint64>(error.code));
        object.insert(QStringLiteral("attempts"), error.attempts);
        array.append(object);
    }
    return array;
}

QList<OperationErrorInfo> errorsFromJson(const QJsonValue& value)
{
    QList<OperationErrorInfo> result;
    if (!value.isArray())
    {
        return result;
    }
    for (const QJsonValue& item : value.toArray())
    {
        if (item.isString())
        {
            result.append(OperationErrorInfo{{}, item.toString(), 0, 1});
        }
        else if (item.isObject())
        {
            const QJsonObject object = item.toObject();
            OperationErrorInfo error;
            error.source = object.value(QStringLiteral("source")).toString();
            error.message = object.value(QStringLiteral("message")).toString();
            error.code = static_cast<unsigned long>(object.value(QStringLiteral("code")).toVariant().toLongLong());
            error.attempts = object.value(QStringLiteral("attempts")).toInt();
            result.append(error);
        }
    }
    return result;
}

// Plain copy of everything one operation contributes to the queue snapshot.
// Captured on the queue's thread (the Operation accessors are internally
// synchronized); the JSON conversion and the file write then run on a
// background thread, so the UI thread never pays for serializing a large
// completed/undo journal.
struct OperationSnapshotRecord
{
    OperationRequest request;
    int priority = 0;
    OperationStatus status = OperationStatus::Queued;
    QStringList completedSources;
    QStringList completedElements;
    QHash<QString, QString> resolvedTargets;
    QStringList undoCreatedTargets;
    QList<QPair<QString, QString>> undoMovedPairs;
    QStringList undoCreatedDirectories;
    QList<UndoRecycleRecord> undoRecycleRecords;
    QList<UndoAttributeRecord> undoAttributeRecords;
    QList<UndoBackupRecord> undoBackupRecords;
    QList<OperationErrorInfo> errors;
};

QJsonObject journalToJson(const OperationSnapshotRecord& record)
{
    QJsonObject journal;
    journal.insert(QStringLiteral("createdTargets"), jsonStringArray(record.undoCreatedTargets));

    QJsonArray movedPairs;
    for (const auto& [source, target] : record.undoMovedPairs)
    {
        QJsonObject pair;
        pair.insert(QStringLiteral("source"), source);
        pair.insert(QStringLiteral("target"), target);
        movedPairs.append(pair);
    }
    journal.insert(QStringLiteral("movedPairs"), movedPairs);
    journal.insert(QStringLiteral("createdDirectories"), jsonStringArray(record.undoCreatedDirectories));

    QJsonArray recycleRecords;
    for (const UndoRecycleRecord& recycle : record.undoRecycleRecords)
    {
        QJsonObject object;
        object.insert(QStringLiteral("originalPath"), recycle.originalPath);
        object.insert(QStringLiteral("parsingName"), recycle.parsingName);
        recycleRecords.append(object);
    }
    journal.insert(QStringLiteral("recycleRecords"), recycleRecords);

    QJsonArray attributeRecords;
    for (const UndoAttributeRecord& attribute : record.undoAttributeRecords)
    {
        QJsonObject object;
        object.insert(QStringLiteral("path"), attribute.path);
        object.insert(QStringLiteral("attributes"), static_cast<qint64>(attribute.attributes));
        object.insert(QStringLiteral("times"), timesToJson(attribute.times));
        attributeRecords.append(object);
    }
    journal.insert(QStringLiteral("attributeRecords"), attributeRecords);

    QJsonArray backupRecords;
    for (const UndoBackupRecord& backup : record.undoBackupRecords)
    {
        QJsonObject object;
        object.insert(QStringLiteral("originalPath"), backup.originalPath);
        object.insert(QStringLiteral("backupPath"), backup.backupPath);
        backupRecords.append(object);
    }
    journal.insert(QStringLiteral("backupRecords"), backupRecords);
    return journal;
}

QJsonObject snapshotRecordToJson(const OperationSnapshotRecord& record)
{
    QJsonObject entry;
    QJsonObject requestJson = requestToJson(record.request);
    requestJson.insert(QStringLiteral("priority"), record.priority);
    entry.insert(QStringLiteral("request"), requestJson);
    entry.insert(QStringLiteral("status"), operationStatusName(record.status));
    entry.insert(QStringLiteral("completedSources"), jsonStringArray(record.completedSources));
    // Element-level journal (new key; old snapshots lack it and restore
    // with an empty list. Readers that predates this key ignore it.)
    entry.insert(QStringLiteral("completedElements"), jsonStringArray(record.completedElements));
    QJsonArray resolvedTargets;
    for (auto it = record.resolvedTargets.cbegin(); it != record.resolvedTargets.cend(); ++it)
    {
        QJsonObject object;
        object.insert(QStringLiteral("key"), it.key());
        object.insert(QStringLiteral("target"), it.value());
        resolvedTargets.append(object);
    }
    entry.insert(QStringLiteral("resolvedTargets"), resolvedTargets);
    entry.insert(QStringLiteral("journal"), journalToJson(record));
    entry.insert(QStringLiteral("errors"), errorsToJson(record.errors));
    return entry;
}

// Captures the persisted state of every unfinished operation. Must run on the
// queue's thread (it walks m_operations); the Operation accessors themselves
// are internally synchronized.
QList<OperationSnapshotRecord> captureSnapshotRecords(const QList<Operation*>& operations)
{
    QList<OperationSnapshotRecord> records;
    for (const Operation* operation : operations)
    {
        if (isFinishedStatus(operation->status()))
        {
            continue;
        }
        OperationSnapshotRecord record;
        record.request = operation->request();
        record.priority = operation->priority();
        record.status = operation->status();
        record.completedSources = operation->completedSources();
        record.completedElements = operation->completedElements();
        record.resolvedTargets = operation->resolvedTargets();
        record.undoCreatedTargets = operation->undoCreatedTargets();
        record.undoMovedPairs = operation->undoMovedPairs();
        record.undoCreatedDirectories = operation->undoCreatedDirectories();
        record.undoRecycleRecords = operation->undoRecycleRecords();
        record.undoAttributeRecords = operation->undoAttributeRecords();
        record.undoBackupRecords = operation->undoBackupRecords();
        record.errors = operation->structuredErrors();
        if (isFinishedStatus(record.status))
        {
            continue; // finished between the two reads: nothing to resume
        }
        records.append(std::move(record));
    }
    return records;
}

// Serializes and writes the snapshot. Runs on a background thread; returns
// an empty string on success, otherwise a user-readable error.
QString writeQueueSnapshotFile(const QString& path, const QList<OperationSnapshotRecord>& records)
{
    QJsonArray array;
    for (const OperationSnapshotRecord& record : records)
    {
        array.append(snapshotRecordToJson(record));
    }

    const QString directory = QFileInfo(path).absolutePath();
    if (!directory.isEmpty())
    {
        QDir().mkpath(directory);
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        return QStringLiteral("Queue snapshot: cannot open %1: %2").arg(path, file.errorString());
    }
    file.write(QJsonDocument(array).toJson(QJsonDocument::Compact));
    if (!file.commit())
    {
        return QStringLiteral("Queue snapshot: cannot write %1: %2").arg(path, file.errorString());
    }
    return {};
}

QList<QPair<QString, QString>> movedPairsFromJson(const QJsonValue& value)
{
    QList<QPair<QString, QString>> result;
    if (!value.isArray())
    {
        return result;
    }
    for (const QJsonValue& item : value.toArray())
    {
        if (item.isObject())
        {
            const QJsonObject object = item.toObject();
            result.append(qMakePair(object.value(QStringLiteral("source")).toString(),
                                    object.value(QStringLiteral("target")).toString()));
        }
        else if (item.isArray() && item.toArray().size() == 2)
        {
            result.append(qMakePair(item.toArray().at(0).toString(), item.toArray().at(1).toString()));
        }
    }
    return result;
}

QList<UndoRecycleRecord> recycleRecordsFromJson(const QJsonValue& value)
{
    QList<UndoRecycleRecord> result;
    if (!value.isArray())
    {
        return result;
    }
    for (const QJsonValue& item : value.toArray())
    {
        if (item.isObject())
        {
            const QJsonObject object = item.toObject();
            result.append(UndoRecycleRecord{object.value(QStringLiteral("originalPath")).toString(),
                                            object.value(QStringLiteral("parsingName")).toString()});
        }
        else if (item.isString())
        {
            result.append(UndoRecycleRecord{item.toString(), QString()});
        }
    }
    return result;
}

QList<UndoAttributeRecord> attributeRecordsFromJson(const QJsonValue& value)
{
    QList<UndoAttributeRecord> result;
    if (!value.isArray())
    {
        return result;
    }
    for (const QJsonValue& item : value.toArray())
    {
        if (!item.isObject())
        {
            continue;
        }
        const QJsonObject object = item.toObject();
        UndoAttributeRecord record;
        record.path = object.value(QStringLiteral("path")).toString();
        if (record.path.isEmpty())
        {
            record.path = object.value(QStringLiteral("source")).toString();
        }
        record.attributes = static_cast<std::uint32_t>(object.value(QStringLiteral("attributes")).toVariant().toUInt());
        record.times = timesFromJson(object.value(QStringLiteral("times")));
        result.append(record);
    }
    return result;
}

QList<UndoBackupRecord> backupRecordsFromJson(const QJsonValue& value){
    QList<UndoBackupRecord> result;
    if (!value.isArray())
    {
        return result;
    }
    for (const QJsonValue& item : value.toArray())
    {
        if (!item.isObject())
        {
            continue;
        }
        const QJsonObject object = item.toObject();
        UndoBackupRecord record;
        record.originalPath = object.value(QStringLiteral("originalPath")).toString();
        record.backupPath = object.value(QStringLiteral("backupPath")).toString();
        if (!record.originalPath.isEmpty() && !record.backupPath.isEmpty())
        {
            result.append(record);
        }
    }
    return result;
}

QHash<QString, QString> resolvedTargetsFromJson(const QJsonValue& value)
{
    QHash<QString, QString> result;
    if (!value.isArray())
    {
        return result;
    }
    for (const QJsonValue& item : value.toArray())
    {
        if (!item.isObject())
        {
            continue;
        }
        const QJsonObject object = item.toObject();
        const QString key = object.value(QStringLiteral("key")).toString();
        const QString target = object.value(QStringLiteral("target")).toString();
        if (!key.isEmpty() && !target.isEmpty())
        {
            result.insert(key, target);
        }
    }
    return result;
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

QString& historyTrackedPath()
{
    static QString path;
    return path;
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

// Reports a history persistence failure. The file may be permanently
// unwritable (permissions, disk), so the warning is emitted once per process
// instead of on every finished operation.
void warnHistoryFailure(const QString& message)
{
    static std::once_flag warned;
    std::call_once(warned, [&message] { qWarning().noquote() << message; });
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
        warnHistoryFailure(QStringLiteral("Cannot open operation history file for trimming %1: %2")
                               .arg(path, output.errorString()));
        historyLineCount() = lines.size();
        return;
    }
    for (const QByteArray& line : lines)
    {
        if (output.write(line) != static_cast<qint64>(line.size()) || output.write("\n") != 1)
        {
            warnHistoryFailure(QStringLiteral("Cannot write trimmed operation history file %1: %2")
                                   .arg(path, output.errorString()));
            output.cancelWriting();
            historyLineCount() = lines.size();
            return;
        }
    }
    if (!output.commit())
    {
        warnHistoryFailure(QStringLiteral("Cannot write trimmed operation history file %1: %2")
                               .arg(path, output.errorString()));
    }
    historyLineCount() = lines.size();
}

// Runs on the worker thread that finished the operation, so the UI thread
// never touches the log file.
void appendHistoryRecord(const Operation* operation, const QString& path)
{
    if (path.isEmpty())
    {
        return;
    }
    const OperationRequest& request = operation->request();

    QJsonObject record;
    record.insert(QStringLiteral("timestamp"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    record.insert(QStringLiteral("type"), operationTypeName(request.type));
    record.insert(QStringLiteral("title"), operation->title());
    record.insert(QStringLiteral("status"), operationStatusName(operation->status()));

    const QStringList errorTexts = operation->errors();
    record.insert(QStringLiteral("errors"), static_cast<int>(errorTexts.size()));
    record.insert(QStringLiteral("errorTexts"), jsonStringArray(errorTexts));

    QStringList sources = request.sources;
    if (sources.size() > 100)
    {
        sources = sources.mid(0, 100);
    }
    record.insert(QStringLiteral("sources"), jsonStringArray(sources));
    record.insert(QStringLiteral("targetDirectory"), request.targetDirectory);
    QJsonObject requestJson = requestToJson(request);
    requestJson.insert(QStringLiteral("priority"), operation->priority()); // atomic, not the racy request copy
    record.insert(QStringLiteral("request"), requestJson);

    const std::lock_guard lock(historyMutex());
    if (historyLineCount() < 0 || historyTrackedPath() != path)
    {
        historyLineCount() = countHistoryLines(path);
        historyTrackedPath() = path;
    }
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append))
    {
        warnHistoryFailure(QStringLiteral("Cannot open operation history file %1: %2")
                               .arg(path, file.errorString()));
        return;
    }
    QByteArray line = QJsonDocument(record).toJson(QJsonDocument::Compact);
    line.append('\n');
    const qint64 written = file.write(line);
    if (written != static_cast<qint64>(line.size()))
    {
        warnHistoryFailure(QStringLiteral("Cannot write operation history file %1: %2")
                               .arg(path, file.errorString()));
        file.close();
        return;
    }
    file.close();
    if (file.error() != QFileDevice::NoError)
    {
        warnHistoryFailure(QStringLiteral("Cannot write operation history file %1: %2")
                               .arg(path, file.errorString()));
        return;
    }

    ++historyLineCount();
    if (historyLineCount() > maxHistoryLines)
    {
        trimHistoryFile(path);
    }
}

} // namespace

OperationQueue::OperationQueue(QObject* parent)
    : QObject(parent)
{
    const int maxParallel = maxParallelFromSettings();
    m_maxParallel.store(maxParallel, std::memory_order_relaxed);
    m_pool.setMaxThreadCount(maxParallel);

    // Debounces snapshot writes: a burst of status/journal changes from a
    // running operation still serializes only once.
    m_snapshotTimer = new QTimer(this);
    m_snapshotTimer->setSingleShot(true);
    m_snapshotTimer->setInterval(500);
    connect(m_snapshotTimer, &QTimer::timeout, this, &OperationQueue::startQueueSnapshotWrite);
}

OperationQueue::~OperationQueue()
{
    for (Operation* operation : m_operations)
    {
        operation->requestCancel();
    }
    m_pool.clear();
    m_pool.waitForDone();
    // Workers are gone: persist the final state (waits for an in-flight
    // background write first, so the newest state always wins).
    flushQueueSnapshot();
}

Operation* OperationQueue::enqueue(OperationRequest request)
{
    if (!request.isUndo && !m_redoStack.isEmpty())
    {
        m_redoStack.clear();
        emit redoStackChanged();
    }
    return enqueueInternal(std::move(request));
}

Operation* OperationQueue::enqueueInternal(OperationRequest request,
                                           const std::function<void(Operation*)>& configure,
                                           bool pausedBeforeStart)
{
    auto* operation = new Operation(std::move(request), this);
    operation->setSequenceNumber(m_nextSequence.fetch_add(1, std::memory_order_relaxed));

    // Direct connection: the history record is written on the worker thread
    // before the UI thread handles the finished signal.
    connect(operation, &Operation::finished, operation,
            [this, operation] { appendHistoryRecord(operation, effectiveHistoryFilePath()); },
            Qt::DirectConnection);
    connect(operation, &Operation::progressChanged, this, [this, operation] { emit operationUpdated(operation); });
    // Queued: statusChanged is emitted from worker threads, but the snapshot
    // must be captured from the queue's own thread so m_operations is stable.
    connect(operation, &Operation::statusChanged, this,
            [this, operation] {
                emit operationUpdated(operation);
                scheduleQueueSnapshotSave();
            },
            Qt::QueuedConnection);
    connect(operation, &Operation::finished, this, [this, operation] {
        m_dispatched.remove(operation);
        emit operationFinished(operation);
        pruneFinished();
        scheduleQueueSnapshotSave();
        startQueued();
    });

    m_operations.append(operation);
    if (configure)
    {
        configure(operation);
    }
    if (pausedBeforeStart)
    {
        operation->setPaused(true);
    }
    emit operationAdded(operation);
    scheduleQueueSnapshotSave();
    startQueued();
    return operation;
}

const QList<Operation*>& OperationQueue::operations() const noexcept
{
    return m_operations;
}

Operation* OperationQueue::adoptUndoRecord(OperationRequest request, const QStringList& createdTargets,
                                           const QStringList& createdDirectories,
                                           const QList<UndoBackupRecord>& backups)
{
    if (!request.isUndo && !m_redoStack.isEmpty())
    {
        m_redoStack.clear();
        emit redoStackChanged();
    }
    return enqueueInternal(std::move(request),
                           [&createdTargets, &createdDirectories, &backups](Operation* operation) {
                               operation->restoreUndoJournal(createdTargets, {}, createdDirectories, {}, {},
                                                             backups);
                               operation->markAdoptedAsFinished();
                           });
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

void OperationQueue::pushRedo(OperationRequest request)
{
    m_redoStack.append(std::move(request));
    while (m_redoStack.size() > maxFinishedOperations)
    {
        m_redoStack.removeFirst();
    }
    emit redoStackChanged();
}

bool OperationQueue::canRedo() const
{
    return !m_redoStack.isEmpty();
}

Operation* OperationQueue::redoLastOperation()
{
    if (m_redoStack.isEmpty())
    {
        return nullptr;
    }
    OperationRequest request = m_redoStack.takeLast();
    request.isUndo = false; // a redone operation is itself undoable again
    Operation* operation = enqueueInternal(std::move(request));
    emit redoStackChanged();
    return operation;
}

void OperationQueue::clearFinished()
{
    for (qsizetype index = m_operations.size() - 1; index >= 0; --index)
    {
        if (isFinishedStatus(m_operations.at(index)->status()) && m_operations.at(index)->hasRunReturned())
        {
            m_dispatched.remove(m_operations.at(index));
            m_operations.at(index)->deleteLater();
            m_operations.removeAt(index);
        }
    }
    emit operationsCleared();
}

int OperationQueue::maxParallelFromSettings()
{
    const int value = Settings::instance().value(QStringLiteral("operations/maxParallel"), 2).toInt();
    return std::clamp(value, 1, 16);
}

void OperationQueue::setMaxParallelOperations(int maxParallel)
{
    const int clamped = std::clamp(maxParallel, 1, 16);
    m_maxParallel.store(clamped, std::memory_order_relaxed);
    m_pool.setMaxThreadCount(clamped);
    startQueued();
}

int OperationQueue::maxParallelOperations() const
{
    return m_maxParallel.load(std::memory_order_relaxed);
}

void OperationQueue::setOperationPriority(Operation* operation, int priority)
{
    if (operation == nullptr)
    {
        return;
    }
    operation->setPriority(priority);
    emit operationReordered(operation);
    emit operationUpdated(operation);
    scheduleQueueSnapshotSave();
    startQueued();
}

Operation* OperationQueue::retryOperation(Operation* operation)
{
    if (operation == nullptr || operation->status() != OperationStatus::Failed)
    {
        return nullptr;
    }

    OperationRequest request = operation->request();
    QStringList retrySources;
    QSet<QString> seen;
    for (const OperationErrorInfo& error : operation->structuredErrors())
    {
        if (!error.source.isEmpty() && !seen.contains(error.source) && QFileInfo::exists(error.source))
        {
            seen.insert(error.source);
            retrySources.append(error.source);
        }
    }
    if (!retrySources.isEmpty())
    {
        request.sources = retrySources;
    }
    request.isUndo = false;
    return enqueue(std::move(request));
}

QString OperationQueue::historyFilePath()
{
    return QDir(Settings::dataDirectory()).filePath(QStringLiteral("operations-history.jsonl"));
}

void OperationQueue::setHistoryFilePath(QString path)
{
    const std::lock_guard lock(m_overrideMutex);
    m_historyFilePathOverride = std::move(path);
}

QString OperationQueue::effectiveHistoryFilePath() const
{
    {
        const std::lock_guard lock(m_overrideMutex);
        if (!m_historyFilePathOverride.isEmpty())
        {
            return m_historyFilePathOverride;
        }
    }
    return historyFilePath();
}

QString OperationQueue::queueSnapshotPath()
{
    return QDir(Settings::dataDirectory()).filePath(QStringLiteral("operations-queue.json"));
}

void OperationQueue::setQueueSnapshotPath(QString path)
{
    const std::lock_guard lock(m_overrideMutex);
    m_snapshotPathOverride = std::move(path);
    m_snapshotPathOverrideSet = true;
}

QString OperationQueue::effectiveSnapshotPath() const
{
    {
        const std::lock_guard lock(m_overrideMutex);
        if (m_snapshotPathOverrideSet)
        {
            return m_snapshotPathOverride;
        }
    }
    return queueSnapshotPath();
}

void OperationQueue::saveQueueSnapshot() const
{
    // Explicit flush keeps its old "file is current on return" contract (tests,
    // closeEvent). The hot paths use scheduleQueueSnapshotSave() instead.
    const_cast<OperationQueue*>(this)->flushQueueSnapshot();
}

void OperationQueue::scheduleQueueSnapshotSave()
{
    if (QThread::currentThread() != thread())
    {
        // Workers must not touch m_operations: hand the request to the queue
        // thread, where the debounce timer lives.
        QMetaObject::invokeMethod(this, [this] { scheduleQueueSnapshotSave(); }, Qt::QueuedConnection);
        return;
    }
    if (m_suppressSnapshotSaves)
    {
        return; // restoring: one save is issued after the whole replay
    }
    if (effectiveSnapshotPath().isEmpty())
    {
        return; // persistence disabled for this queue instance
    }
    {
        const std::lock_guard lock(m_snapshotMutex);
        m_snapshotDirty = true;
    }
    m_snapshotTimer->start(); // restart: coalesce a burst into one write
}

void OperationQueue::startQueueSnapshotWrite()
{
    if (QThread::currentThread() != thread())
    {
        return; // the debounce timer only fires on the queue thread
    }
    quint64 epoch = 0;
    {
        const std::lock_guard lock(m_snapshotMutex);
        if (m_snapshotWriting || !m_snapshotDirty)
        {
            return; // a write is in flight; it reschedules when it finishes
        }
        m_snapshotWriting = true;
        m_snapshotDirty = false;
        epoch = ++m_snapshotEpoch;
    }

    const QString path = effectiveSnapshotPath();
    if (path.isEmpty())
    {
        const std::lock_guard lock(m_snapshotMutex);
        m_snapshotWriting = false;
        m_snapshotDirty = true; // keep the change for when persistence returns
        return;
    }

    // Capture the operation state here (Operation's getters are internally
    // synchronized); serialization and the file write run in the background.
    QList<OperationSnapshotRecord> records = captureSnapshotRecords(m_operations);

    QPointer<OperationQueue> self(this);
    const QFuture<void> future = QtConcurrent::run([path, records = std::move(records), self, epoch] {
        const QString error = writeQueueSnapshotFile(path, records);
        if (!error.isEmpty())
        {
            qWarning().noquote() << error;
        }
        // The queue may already be gone (shutdown waits for this task before
        // destroying itself, so data() is only null afterwards).
        if (OperationQueue* queue = self.data())
        {
            QMetaObject::invokeMethod(
                queue,
                [queue, epoch, error] { queue->onQueueSnapshotWriteFinished(epoch, error.isEmpty(), error); },
                Qt::QueuedConnection);
        }
    });
    {
        const std::lock_guard lock(m_snapshotMutex);
        m_snapshotWrite = future;
    }
}

void OperationQueue::onQueueSnapshotWriteFinished(quint64 epoch, bool success, const QString& error)
{
    bool dirty = false;
    {
        const std::lock_guard lock(m_snapshotMutex);
        if (epoch != m_snapshotEpoch)
        {
            return; // superseded by a newer write or by flushQueueSnapshot()
        }
        m_snapshotWriting = false;
        dirty = m_snapshotDirty;
    }
    if (!success)
    {
        emit queueSnapshotSaveFailed(error);
    }
    if (dirty)
    {
        m_snapshotTimer->start(); // state changed while writing: save again
    }
}

void OperationQueue::flushQueueSnapshot()
{
    if (QThread::currentThread() != thread())
    {
        // Cannot capture m_operations from a foreign thread; a blocking call
        // could also deadlock with a queue thread waiting for this worker.
        QMetaObject::invokeMethod(this, [this] { flushQueueSnapshot(); }, Qt::QueuedConnection);
        return;
    }
    if (m_snapshotTimer != nullptr)
    {
        m_snapshotTimer->stop();
    }
    QFuture<void> pending;
    {
        const std::lock_guard lock(m_snapshotMutex);
        pending = m_snapshotWrite;
        // Invalidate the completion callback of `pending`: the state below is
        // written synchronously by us, and a late callback must not revive
        // the writer or report an outdated result.
        ++m_snapshotEpoch;
    }
    if (pending.isValid())
    {
        // Never wait while holding the mutex: the background task does not
        // touch the queue, but a stuck writer must not block its own state.
        pending.waitForFinished();
    }

    bool dirty = false;
    {
        const std::lock_guard lock(m_snapshotMutex);
        m_snapshotWrite = {};
        m_snapshotWriting = false;
        dirty = m_snapshotDirty;
        m_snapshotDirty = false;
    }
    if (!dirty)
    {
        return;
    }
    const QString path = effectiveSnapshotPath();
    if (path.isEmpty())
    {
        const std::lock_guard lock(m_snapshotMutex);
        m_snapshotDirty = true; // keep the change for when persistence returns
        return;
    }
    const QString error = writeQueueSnapshotFile(path, captureSnapshotRecords(m_operations));
    if (!error.isEmpty())
    {
        qWarning().noquote() << error;
        emit queueSnapshotSaveFailed(error);
    }
}

int OperationQueue::restoreQueueSnapshot()
{
    const QString path = effectiveSnapshotPath();
    if (path.isEmpty())
    {
        return 0;
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return 0;
    }
    const QByteArray data = file.readAll();
    file.close();
    if (data.isEmpty())
    {
        return 0;
    }

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isArray())
    {
        return 0;
    }

    int restored = 0;
    m_suppressSnapshotSaves = true;
    for (const QJsonValue& value : document.array())
    {
        if (!value.isObject())
        {
            continue;
        }
        const QJsonObject entry = value.toObject();
        OperationRequest request;
        if (!requestFromJson(entry.value(QStringLiteral("request")).toObject(), request))
        {
            continue;
        }
        if (request.isUndo)
        {
            // An inverse operation restored without its journal cannot be
            // replayed safely (it might undo the wrong thing); drop it.
            continue;
        }

        const QStringList completedSources = stringListFromJson(entry.value(QStringLiteral("completedSources")));
        const QStringList completedElements = stringListFromJson(entry.value(QStringLiteral("completedElements")));
        const auto resolvedTargets = resolvedTargetsFromJson(entry.value(QStringLiteral("resolvedTargets")));
        const QJsonObject journal = entry.value(QStringLiteral("journal")).toObject();
        const QStringList createdTargets = stringListFromJson(journal.value(QStringLiteral("createdTargets")));
        const auto movedPairs = movedPairsFromJson(journal.value(QStringLiteral("movedPairs")));
        const QStringList createdDirectories = stringListFromJson(journal.value(QStringLiteral("createdDirectories")));
        const auto recycleRecords = recycleRecordsFromJson(journal.value(QStringLiteral("recycleRecords")));
        const auto attributeRecords = attributeRecordsFromJson(journal.value(QStringLiteral("attributeRecords")));
        const auto backupRecords = backupRecordsFromJson(journal.value(QStringLiteral("backupRecords")));
        const auto errors = errorsFromJson(entry.value(QStringLiteral("errors")));

        // Restored operations are loaded paused: their completed sources and
        // undo journal are applied before the worker is allowed to start.
        enqueueInternal(request,
                        [&completedSources, &completedElements, &resolvedTargets, &createdTargets, &movedPairs,
                         &createdDirectories, &recycleRecords, &attributeRecords, &backupRecords,
                         &errors](Operation* operation) {
                            operation->setCompletedSources(completedSources);
                            operation->setCompletedElements(completedElements);
                            operation->setResolvedTargets(resolvedTargets);
                            operation->restoreUndoJournal(createdTargets, movedPairs, createdDirectories,
                                                          recycleRecords, attributeRecords, backupRecords);
                            operation->restoreErrors(errors);
                        },
                        true);
        ++restored;
    }
    m_suppressSnapshotSaves = false;
    // One write for the whole replay: mark dirty (all the per-entry saves were
    // suppressed) and flush synchronously.
    scheduleQueueSnapshotSave();
    saveQueueSnapshot();
    return restored;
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
        if (isFinishedStatus(m_operations.at(index)->status()) && m_operations.at(index)->hasRunReturned())
        {
            m_dispatched.remove(m_operations.at(index));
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
    // Drop dispatched entries whose operations finished before their finished
    // handler had a chance to remove them.
    for (auto it = m_dispatched.begin(); it != m_dispatched.end();)
    {
        Operation* operation = *it;
        if (!m_operations.contains(operation) || isFinishedStatus(operation->status()))
        {
            it = m_dispatched.erase(it);
        }
        else
        {
            ++it;
        }
    }

    int occupied = m_dispatched.size();
    for (Operation* operation : m_operations)
    {
        const OperationStatus status = operation->status();
        if ((status == OperationStatus::Running || status == OperationStatus::Paused) && !m_dispatched.contains(operation))
        {
            ++occupied;
        }
    }

    const int limit = std::max(1, m_maxParallel.load(std::memory_order_relaxed));
    if (occupied >= limit)
    {
        return;
    }

    QList<Operation*> candidates;
    for (Operation* operation : m_operations)
    {
        if (operation->status() == OperationStatus::Queued && !m_dispatched.contains(operation))
        {
            candidates.append(operation);
        }
    }
    std::stable_sort(candidates.begin(), candidates.end(), [](const Operation* left, const Operation* right) {
        const int leftPriority = left->priority();
        const int rightPriority = right->priority();
        if (leftPriority != rightPriority)
        {
            return leftPriority > rightPriority;
        }
        return left->sequenceNumber() < right->sequenceNumber();
    });

    for (Operation* operation : candidates)
    {
        if (occupied >= limit)
        {
            break;
        }
        m_dispatched.insert(operation);
        ++occupied;
        m_pool.start([operation] {
            try
            {
                operation->run();
            }
            catch (const std::exception& error)
            {
                operation->failAfterException(QString::fromUtf8(error.what()));
            }
            catch (...)
            {
                operation->failAfterException(QStringLiteral("unknown exception"));
            }
            // The final status is set before finished() is emitted; only
            // now is deleting the operation safe.
            operation->markRunReturned();
        });
    }
}

} // namespace fc
