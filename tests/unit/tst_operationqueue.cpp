#include "fcops/Operation.h"
#include "fcops/OperationQueue.h"
#include "fcwin/FileOps.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <limits>

namespace {

void writeFile(const QString& path, const QByteArray& content)
{
    QFile file(path);
    QVERIFY2(file.open(QIODevice::WriteOnly), qPrintable(path));
    QCOMPARE(file.write(content), static_cast<qint64>(content.size()));
}

QByteArray readFile(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return {};
    }
    return file.readAll();
}

bool setModifiedTime(const QString& path, const QDateTime& time)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadWrite))
    {
        return false;
    }
    return file.setFileTime(time, QFileDevice::FileModificationTime);
}

QDateTime utcTime(const char* text)
{
    return QDateTime::fromString(QString::fromLatin1(text), Qt::ISODateWithMs);
}

bool waitForFinishedCount(QSignalSpy& spy, int expected)
{
    while (spy.count() < expected)
    {
        if (!spy.wait(10000))
        {
            return false;
        }
    }
    return true;
}

} // namespace

class OperationQueueTest final : public QObject
{
    Q_OBJECT

private slots:
    void maxParallelClamps();
    void newerOlderPolicies();
    void skipInnerTreeFile();
    void perSourcePoliciesOverride();
    void nonexistentSourceStructuredError();
    void freeSpaceCheck();
    void pauseStateMachineAndCancel();
    void priorityOrdering();
    void snapshotRoundtrip();
    void retryFailedOperation();
    void historyRecordIncludesRequest();
    void setAttributesAppliesAndJournals();
    void redoStackLifecycle();
};

void OperationQueueTest::maxParallelClamps()
{
    fc::OperationQueue queue;
    QCOMPARE(queue.maxParallelOperations(), 2);

    queue.setMaxParallelOperations(0);
    QCOMPARE(queue.maxParallelOperations(), 1);

    queue.setMaxParallelOperations(99);
    QCOMPARE(queue.maxParallelOperations(), 16);

    queue.setMaxParallelOperations(3);
    QCOMPARE(queue.maxParallelOperations(), 3);
}

void OperationQueueTest::newerOlderPolicies()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QDateTime older = utcTime("2020-01-02T03:04:05.000Z");
    const QDateTime newer = utcTime("2024-05-06T07:08:09.000Z");
    QVERIFY(older.isValid());
    QVERIFY(newer.isValid());

    struct Case
    {
        const char* name;
        fc::ConflictPolicy policy;
        bool sourceNewer;
        const char* expectedTarget;
    };
    const Case cases[] = {
        {"newer-overwrites", fc::ConflictPolicy::Newer, true, "source-content"},
        {"newer-skips", fc::ConflictPolicy::Newer, false, "target-content"},
        {"older-overwrites", fc::ConflictPolicy::Older, false, "source-content"},
        {"older-skips", fc::ConflictPolicy::Older, true, "target-content"},
    };

    for (const Case& testCase : cases)
    {
        const QString caseDir = dir.filePath(QString::fromLatin1(testCase.name));
        const QString sourceDir = caseDir + QStringLiteral("/source");
        const QString targetDir = caseDir + QStringLiteral("/target");
        QVERIFY(QDir().mkpath(sourceDir));
        QVERIFY(QDir().mkpath(targetDir));

        const QString source = sourceDir + QStringLiteral("/file.txt");
        const QString target = targetDir + QStringLiteral("/file.txt");
        writeFile(source, "source-content");
        writeFile(target, "target-content");
        QVERIFY(setModifiedTime(source, testCase.sourceNewer ? newer : older));
        QVERIFY(setModifiedTime(target, testCase.sourceNewer ? older : newer));

        fc::OperationRequest request;
        request.type = fc::OperationType::Copy;
        request.sources = {source};
        request.targetDirectory = targetDir;
        request.conflictPolicy = testCase.policy;
        fc::Operation operation(std::move(request));
        operation.run();

        QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
        QCOMPARE(readFile(target), QByteArray(testCase.expectedTarget));
    }
}

void OperationQueueTest::skipInnerTreeFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString sourceTree = dir.filePath(QStringLiteral("source/tree"));
    QVERIFY(QDir().mkpath(sourceTree));
    writeFile(sourceTree + QStringLiteral("/inner.txt"), "new-inner");
    writeFile(sourceTree + QStringLiteral("/other.txt"), "other");

    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(targetDir + QStringLiteral("/tree")));
    writeFile(targetDir + QStringLiteral("/tree/inner.txt"), "old-inner");

    fc::OperationRequest request;
    request.type = fc::OperationType::Copy;
    request.sources = {sourceTree};
    request.targetDirectory = targetDir;
    request.conflictPolicy = fc::ConflictPolicy::Skip;
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    // The conflicting inner file is skipped, the rest of the tree still copies.
    QCOMPARE(readFile(targetDir + QStringLiteral("/tree/inner.txt")), QByteArray("old-inner"));
    QCOMPARE(readFile(targetDir + QStringLiteral("/tree/other.txt")), QByteArray("other"));
}

void OperationQueueTest::perSourcePoliciesOverride()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString sourceDir = dir.filePath(QStringLiteral("source"));
    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(sourceDir));
    QVERIFY(QDir().mkpath(targetDir));

    const QString sourceA = sourceDir + QStringLiteral("/a.txt");
    const QString sourceB = sourceDir + QStringLiteral("/b.txt");
    writeFile(sourceA, "a-new");
    writeFile(sourceB, "b-new");
    writeFile(targetDir + QStringLiteral("/a.txt"), "a-old");
    writeFile(targetDir + QStringLiteral("/b.txt"), "b-old");

    fc::OperationRequest request;
    request.type = fc::OperationType::Copy;
    request.sources = {sourceA, sourceB};
    request.targetDirectory = targetDir;
    request.conflictPolicy = fc::ConflictPolicy::Skip;
    request.perSourcePolicies.insert(sourceA, fc::ConflictPolicy::Overwrite);
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    QCOMPARE(readFile(targetDir + QStringLiteral("/a.txt")), QByteArray("a-new"));
    QCOMPARE(readFile(targetDir + QStringLiteral("/b.txt")), QByteArray("b-old"));
}

void OperationQueueTest::nonexistentSourceStructuredError()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(targetDir));
    const QString missing = dir.filePath(QStringLiteral("missing.txt"));

    fc::OperationRequest request;
    request.type = fc::OperationType::Copy;
    request.sources = {missing};
    request.targetDirectory = targetDir;
    request.maxRetries = 0;
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Failed);
    QVERIFY(!operation.errors().isEmpty());
    QVERIFY(!operation.structuredErrors().isEmpty());
    QVERIFY(operation.structuredErrors().constFirst().attempts >= 1);
    QCOMPARE(operation.structuredErrors().constFirst().source, missing);
}

void OperationQueueTest::freeSpaceCheck()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    QVERIFY(fc::hasEnoughFreeSpace(0, QString()));
    QVERIFY(fc::hasEnoughFreeSpace(1, dir.path()));
    QVERIFY(!fc::hasEnoughFreeSpace(std::numeric_limits<std::uint64_t>::max(), dir.path()));
}

void OperationQueueTest::pauseStateMachineAndCancel()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("source.txt"));
    writeFile(source, "data");
    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(targetDir));

    fc::OperationRequest request;
    request.type = fc::OperationType::Copy;
    request.sources = {source};
    request.targetDirectory = targetDir;
    fc::Operation operation(std::move(request));

    QCOMPARE(operation.status(), fc::OperationStatus::Queued);
    operation.setPaused(false); // resuming a queued operation must not start it
    QCOMPARE(operation.status(), fc::OperationStatus::Queued);
    operation.setPaused(true); // pre-pause: still queued, run() will start paused
    QCOMPARE(operation.status(), fc::OperationStatus::Queued);
    operation.setPaused(false);
    QCOMPARE(operation.status(), fc::OperationStatus::Queued);

    operation.requestCancel();
    operation.run();
    QCOMPARE(operation.status(), fc::OperationStatus::Cancelled);
    QVERIFY(operation.activeElapsedSeconds() >= 0.0);
    QCOMPARE(operation.bytesPerSecond(), 0.0);
}

void OperationQueueTest::priorityOrdering()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    QList<fc::Operation*> finishOrder;
    fc::OperationQueue queue;
    queue.setQueueSnapshotPath(dir.filePath(QStringLiteral("snapshot.json")));
    queue.setMaxParallelOperations(1);
    QSignalSpy finishedSpy(&queue, &fc::OperationQueue::operationFinished);
    QVERIFY(finishedSpy.isValid());
    connect(&queue, &fc::OperationQueue::operationFinished, &queue,
            [&finishOrder](fc::Operation* operation) { finishOrder.append(operation); });

    const QString blockerSource = dir.filePath(QStringLiteral("blocker.bin"));
    writeFile(blockerSource, QByteArray(64 * 1024 * 1024, 'b'));
    const QString tinySource2 = dir.filePath(QStringLiteral("tiny2.txt"));
    const QString tinySource3 = dir.filePath(QStringLiteral("tiny3.txt"));
    writeFile(tinySource2, "two");
    writeFile(tinySource3, "three");

    const auto makeRequest = [&dir](const QString& source, const QString& targetName, int priority) {
        fc::OperationRequest request;
        request.type = fc::OperationType::Copy;
        request.sources = {source};
        request.targetDirectory = dir.filePath(targetName);
        request.priority = priority;
        return request;
    };
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("target1"))));
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("target2"))));
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("target3"))));

    fc::Operation* blocker = queue.enqueue(makeRequest(blockerSource, QStringLiteral("target1"), 0));
    fc::Operation* low = queue.enqueue(makeRequest(tinySource2, QStringLiteral("target2"), 0));
    fc::Operation* high = queue.enqueue(makeRequest(tinySource3, QStringLiteral("target3"), 10));
    QVERIFY(blocker != nullptr && low != nullptr && high != nullptr);
    QVERIFY(blocker->sequenceNumber() < low->sequenceNumber());
    QVERIFY(low->sequenceNumber() < high->sequenceNumber());

    QVERIFY(waitForFinishedCount(finishedSpy, 3));
    QCOMPARE(finishOrder.size(), 3);
    QCOMPARE(finishOrder.at(0), blocker);
    QCOMPARE(finishOrder.at(1), high); // higher priority jumps ahead of low
    QCOMPARE(finishOrder.at(2), low);
    QCOMPARE(blocker->status(), fc::OperationStatus::Succeeded);
    QCOMPARE(low->status(), fc::OperationStatus::Succeeded);
    QCOMPARE(high->status(), fc::OperationStatus::Succeeded);
    QVERIFY(QFile::exists(dir.filePath(QStringLiteral("target3/tiny3.txt"))));
}

void OperationQueueTest::snapshotRoundtrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString snapshotPath = dir.filePath(QStringLiteral("operations-queue.json"));

    const QString blockerSource = dir.filePath(QStringLiteral("blocker.bin"));
    writeFile(blockerSource, QByteArray(32 * 1024 * 1024, 'x'));
    const QString smallSource = dir.filePath(QStringLiteral("small.txt"));
    writeFile(smallSource, "small");
    const QString blockerTarget = dir.filePath(QStringLiteral("blocker-target"));
    const QString smallTarget = dir.filePath(QStringLiteral("small-target"));
    QVERIFY(QDir().mkpath(blockerTarget));
    QVERIFY(QDir().mkpath(smallTarget));

    {
        fc::OperationQueue queue;
        queue.setQueueSnapshotPath(snapshotPath);
        queue.setMaxParallelOperations(1);

        fc::OperationRequest blockerRequest;
        blockerRequest.type = fc::OperationType::Copy;
        blockerRequest.sources = {blockerSource};
        blockerRequest.targetDirectory = blockerTarget;
        queue.enqueue(std::move(blockerRequest));

        fc::OperationRequest smallRequest;
        smallRequest.type = fc::OperationType::Copy;
        smallRequest.sources = {smallSource};
        smallRequest.targetDirectory = smallTarget;
        smallRequest.priority = 5;
        fc::Operation* small = queue.enqueue(std::move(smallRequest));
        QVERIFY(small != nullptr);

        queue.saveQueueSnapshot();
        QVERIFY(QFile::exists(snapshotPath));
    } // destroying the queue cancels the blocker copy

    fc::OperationQueue restoredQueue;
    restoredQueue.setQueueSnapshotPath(snapshotPath);
    restoredQueue.setMaxParallelOperations(1);
    const int restored = restoredQueue.restoreQueueSnapshot();
    QVERIFY(restored >= 1);
    QVERIFY(restoredQueue.operations().size() >= 1);

    fc::Operation* restoredSmall = nullptr;
    for (fc::Operation* operation : restoredQueue.operations())
    {
        if (operation->request().sources.contains(smallSource))
        {
            restoredSmall = operation;
        }
    }
    QVERIFY(restoredSmall != nullptr);
    QCOMPARE(restoredSmall->request().sources, QStringList{smallSource});
    QCOMPARE(restoredSmall->request().targetDirectory, smallTarget);
    QCOMPARE(restoredSmall->request().priority, 5);
    QVERIFY(restoredSmall->status() == fc::OperationStatus::Paused ||
            restoredSmall->status() == fc::OperationStatus::Queued);
}

void OperationQueueTest::retryFailedOperation()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(targetDir));

    fc::OperationQueue queue;
    queue.setQueueSnapshotPath(dir.filePath(QStringLiteral("snapshot.json")));
    QSignalSpy finishedSpy(&queue, &fc::OperationQueue::operationFinished);
    QVERIFY(finishedSpy.isValid());

    const QString missing = dir.filePath(QStringLiteral("missing.txt"));
    fc::OperationRequest failedRequest;
    failedRequest.type = fc::OperationType::Copy;
    failedRequest.sources = {missing};
    failedRequest.targetDirectory = targetDir;
    fc::Operation failed(std::move(failedRequest));
    failed.run();
    QCOMPARE(failed.status(), fc::OperationStatus::Failed);

    fc::Operation* retried = queue.retryOperation(&failed);
    QVERIFY(retried != nullptr);
    QVERIFY(retried != &failed);
    QVERIFY(waitForFinishedCount(finishedSpy, 1));
    QCOMPARE(retried->status(), fc::OperationStatus::Failed); // source is still missing

    const QString realSource = dir.filePath(QStringLiteral("real.txt"));
    writeFile(realSource, "real");
    fc::OperationRequest okRequest;
    okRequest.type = fc::OperationType::Copy;
    okRequest.sources = {realSource};
    okRequest.targetDirectory = targetDir;
    fc::Operation succeeded(std::move(okRequest));
    succeeded.run();
    QCOMPARE(succeeded.status(), fc::OperationStatus::Succeeded);
    QVERIFY(queue.retryOperation(&succeeded) == nullptr);
    QVERIFY(queue.retryOperation(nullptr) == nullptr);
}

void OperationQueueTest::historyRecordIncludesRequest()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString historyPath = dir.filePath(QStringLiteral("history.jsonl"));
    const QString source = dir.filePath(QStringLiteral("source.txt"));
    writeFile(source, "hello");
    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(targetDir));

    fc::OperationQueue queue;
    queue.setQueueSnapshotPath(dir.filePath(QStringLiteral("snapshot.json")));
    queue.setHistoryFilePath(historyPath);
    QSignalSpy finishedSpy(&queue, &fc::OperationQueue::operationFinished);
    QVERIFY(finishedSpy.isValid());

    fc::OperationRequest request;
    request.type = fc::OperationType::Copy;
    request.sources = {source};
    request.targetDirectory = targetDir;
    fc::Operation* operation = queue.enqueue(std::move(request));
    QVERIFY(operation != nullptr);
    QVERIFY(waitForFinishedCount(finishedSpy, 1));
    QCOMPARE(operation->status(), fc::OperationStatus::Succeeded);

    const QByteArray content = readFile(historyPath);
    QVERIFY(!content.isEmpty());
    const QList<QByteArray> lines = content.split('\n');
    QJsonObject record;
    for (const QByteArray& line : lines)
    {
        const QJsonDocument document = QJsonDocument::fromJson(line.trimmed());
        if (document.isObject())
        {
            record = document.object(); // keep the last record
        }
    }
    QVERIFY(!record.isEmpty());
    QCOMPARE(record.value(QStringLiteral("type")).toString(), QStringLiteral("Copy"));
    QCOMPARE(record.value(QStringLiteral("status")).toString(), QStringLiteral("Succeeded"));
    QCOMPARE(record.value(QStringLiteral("targetDirectory")).toString(), targetDir);
    QVERIFY(record.value(QStringLiteral("errorTexts")).isArray());

    const QJsonArray sources = record.value(QStringLiteral("sources")).toArray();
    QCOMPARE(sources.size(), 1);
    QCOMPARE(sources.at(0).toString(), source);

    const QJsonObject recordedRequest = record.value(QStringLiteral("request")).toObject();
    QCOMPARE(recordedRequest.value(QStringLiteral("type")).toString(), QStringLiteral("Copy"));
    QCOMPARE(recordedRequest.value(QStringLiteral("targetDirectory")).toString(), targetDir);
    QCOMPARE(recordedRequest.value(QStringLiteral("sources")).toArray().at(0).toString(), source);
}

void OperationQueueTest::setAttributesAppliesAndJournals()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("attrs.txt"));
    writeFile(path, "attrs");

    const auto before = fc::win::getPathAttributes(path);
    QVERIFY(before.has_value());

    constexpr std::uint32_t hiddenAttribute = 0x2; // FILE_ATTRIBUTE_HIDDEN
    const QDateTime modified = utcTime("2021-05-04T12:00:00.000Z");
    QVERIFY(modified.isValid());

    fc::OperationRequest request;
    request.type = fc::OperationType::SetAttributes;
    request.sources = {path};
    request.attributeSetMask = hiddenAttribute;
    request.times.modified = modified;
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    const auto after = fc::win::getPathAttributes(path);
    QVERIFY(after.has_value());
    QVERIFY((after->attributes & hiddenAttribute) != 0);
    QVERIFY(after->times.modified.has_value());
    QCOMPARE(after->times.modified->toMSecsSinceEpoch(), modified.toMSecsSinceEpoch());

    QCOMPARE(operation.undoAttributeRecords().size(), 1);
    QCOMPARE(operation.undoAttributeRecords().constFirst().path, path);
    QCOMPARE(operation.undoAttributeRecords().constFirst().attributes, before->attributes);
    QVERIFY(operation.canUndo());
    operation.markUndoConsumed();
    QVERIFY(operation.undoConsumed());
    QVERIFY(!operation.canUndo());
}

void OperationQueueTest::redoStackLifecycle()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("redo-source.txt"));
    writeFile(source, "redo payload");
    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(targetDir));
    const QString target = targetDir + QStringLiteral("/redo-source.txt");

    fc::OperationQueue queue;
    queue.setQueueSnapshotPath(dir.filePath(QStringLiteral("snapshot.json")));
    queue.setHistoryFilePath(dir.filePath(QStringLiteral("history.jsonl")));
    QSignalSpy finishedSpy(&queue, &fc::OperationQueue::operationFinished);
    QVERIFY(finishedSpy.isValid());

    QVERIFY(!queue.canRedo());
    QVERIFY(queue.redoLastOperation() == nullptr);

    fc::OperationRequest request;
    request.type = fc::OperationType::Copy;
    request.sources = {source};
    request.targetDirectory = targetDir;
    request.conflictPolicy = fc::ConflictPolicy::AutoRename;
    fc::Operation* operation = queue.enqueue(std::move(request));
    QVERIFY(operation != nullptr);
    QVERIFY(waitForFinishedCount(finishedSpy, 1));
    QCOMPARE(operation->status(), fc::OperationStatus::Succeeded);
    QVERIFY(QFileInfo::exists(target));

    // Simulate the undo consuming the operation, then redo the copy.
    queue.pushRedo(operation->request());
    QVERIFY(queue.canRedo());
    QVERIFY(QFile::remove(target));

    fc::Operation* redone = queue.redoLastOperation();
    QVERIFY(redone != nullptr);
    QVERIFY(!redone->request().isUndo);
    QVERIFY(!queue.canRedo());
    QVERIFY(waitForFinishedCount(finishedSpy, 2));
    QCOMPARE(redone->status(), fc::OperationStatus::Succeeded);
    QVERIFY(QFileInfo::exists(target));

    // A fresh non-undo enqueue branches and clears the redo stack.
    queue.pushRedo(redone->request());
    QVERIFY(queue.canRedo());
    fc::OperationRequest branch;
    branch.type = fc::OperationType::Copy;
    branch.sources = {source};
    branch.targetDirectory = targetDir;
    branch.conflictPolicy = fc::ConflictPolicy::AutoRename;
    QVERIFY(queue.enqueue(std::move(branch)) != nullptr);
    QVERIFY(!queue.canRedo());
    QVERIFY(waitForFinishedCount(finishedSpy, 3));
}

QTEST_GUILESS_MAIN(OperationQueueTest)
#include "tst_operationqueue.moc"
