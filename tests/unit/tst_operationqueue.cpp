#include "fcops/Operation.h"
#include "fcops/OperationQueue.h"
#include "fcwin/FileOps.h"
#include "fpfs/ArchivePath.h"
#include "fpfs/ArchiveProvider.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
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
    void directoryIntoItselfRejected();
    void moveJournalsUndoPair();
    void extractJournalsUndo();
    void adoptUndoRecordIsUndoable();
    void moveWithSkipKeepsSource();
    void resumeReusesResolvedTarget();
    void autoRenameExhaustionFails();
    void danglingJunctionOccupiesTarget();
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

    // Tri-state API: a zero need is always enough, an empty path / unqueryable
    // volume is Unknown (never "enough"), over-capacity is NotEnough.
    QCOMPARE(fc::checkFreeSpace(0, QString()), fc::FreeSpaceStatus::Enough);
    QCOMPARE(fc::checkFreeSpace(0, dir.path()), fc::FreeSpaceStatus::Enough);
    QCOMPARE(fc::checkFreeSpace(1, QString()), fc::FreeSpaceStatus::Unknown);
    QCOMPARE(fc::checkFreeSpace(1, dir.path()), fc::FreeSpaceStatus::Enough);
    QCOMPARE(fc::checkFreeSpace(std::numeric_limits<std::uint64_t>::max(), dir.path()),
             fc::FreeSpaceStatus::NotEnough);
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

    // Journal a replacement on the still-queued operation; its backup record
    // must survive the snapshot roundtrip.
    const QString replacedPath = dir.filePath(QStringLiteral("replaced.txt"));
    const QString backupPath = replacedPath + QStringLiteral(".fcundo-test");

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
        small->restoreUndoJournal({}, {}, {}, {}, {}, {{replacedPath, backupPath}});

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
    QCOMPARE(restoredSmall->undoBackupRecords().size(), 1);
    QCOMPARE(restoredSmall->undoBackupRecords().constFirst().originalPath, replacedPath);
    QCOMPARE(restoredSmall->undoBackupRecords().constFirst().backupPath, backupPath);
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

void OperationQueueTest::directoryIntoItselfRejected()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourceDir = dir.filePath(QStringLiteral("tree"));
    QVERIFY(QDir().mkpath(sourceDir + QStringLiteral("/child")));
    writeFile(sourceDir + QStringLiteral("/keep.txt"), "payload");

    for (const bool move : {false, true})
    {
        for (const QString& target : {sourceDir, sourceDir + QStringLiteral("/child")})
        {
            fc::OperationRequest request;
            request.type = move ? fc::OperationType::Move : fc::OperationType::Copy;
            request.sources = {sourceDir};
            request.targetDirectory = target;
            fc::Operation operation(std::move(request));
            operation.run();

            QCOMPARE(operation.status(), fc::OperationStatus::Failed);
            QVERIFY(!operation.errors().isEmpty());
            // Nothing was copied into the source and nothing was deleted.
            QVERIFY(QFileInfo::exists(sourceDir + QStringLiteral("/keep.txt")));
            QVERIFY(!QFileInfo::exists(sourceDir + QStringLiteral("/tree")));
            QVERIFY(!QFileInfo::exists(sourceDir + QStringLiteral("/child/tree")));
        }
    }
}

void OperationQueueTest::moveJournalsUndoPair()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourceDir = dir.filePath(QStringLiteral("source"));
    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(sourceDir));
    QVERIFY(QDir().mkpath(targetDir));
    writeFile(sourceDir + QStringLiteral("/file.txt"), "moved");

    fc::OperationRequest request;
    request.type = fc::OperationType::Move;
    request.sources = {sourceDir};
    request.targetDirectory = targetDir;
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    const QString movedTo = targetDir + QStringLiteral("/source");
    QVERIFY(QFileInfo::exists(movedTo + QStringLiteral("/file.txt")));
    QVERIFY(!QFileInfo::exists(sourceDir));
    QVERIFY(operation.canUndo());
    QCOMPARE(operation.undoMovedPairs().size(), 1);
    QCOMPARE(operation.undoMovedPairs().constFirst().first, sourceDir);
    QCOMPARE(operation.undoMovedPairs().constFirst().second, movedTo);

    // The inverse request the UI queues for Ctrl+Z restores the original.
    fc::OperationRequest undoRequest;
    undoRequest.type = fc::OperationType::Move;
    undoRequest.sources = {movedTo};
    undoRequest.targetDirectory = dir.path();
    undoRequest.isUndo = true;
    fc::Operation undo(std::move(undoRequest));
    undo.run();
    QCOMPARE(undo.status(), fc::OperationStatus::Succeeded);
    QCOMPARE(readFile(sourceDir + QStringLiteral("/file.txt")), QByteArray("moved"));
}

void OperationQueueTest::extractJournalsUndo()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourceDir = dir.filePath(QStringLiteral("archive-src"));
    QVERIFY(QDir().mkpath(sourceDir));
    writeFile(sourceDir + QStringLiteral("/file.txt"), "archive-content");
    const QString archivePath = dir.filePath(QStringLiteral("archive.zip"));
    fc::CreateArchiveOptions createOptions;
    createOptions.format = fc::CreateArchiveOptions::Format::Zip;
    const auto created = fc::ArchiveProvider::createArchive(
        archivePath, {sourceDir + QStringLiteral("/file.txt")}, createOptions);
    QVERIFY2(created.has_value(), qPrintable(created ? QString{} : created.error()));

    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(targetDir));
    const QString target = targetDir + QStringLiteral("/file.txt");
    writeFile(target, "disk-content");

    fc::OperationRequest request;
    request.type = fc::OperationType::Extract;
    request.sources = {fc::makeArchivePath(archivePath, QString())};
    request.targetDirectory = targetDir;
    request.conflictPolicy = fc::ConflictPolicy::Overwrite;
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    QCOMPARE(readFile(target), QByteArray("archive-content"));
    QVERIFY(operation.canUndo());
    QCOMPARE(operation.undoBackupRecords().size(), 1);
    const fc::UndoBackupRecord backup = operation.undoBackupRecords().constFirst();
    QCOMPARE(backup.originalPath, target);
    QCOMPARE(readFile(backup.backupPath), QByteArray("disk-content"));
    // The replaced path was not "created": undo must restore, not recycle it.
    QVERIFY(!operation.undoCreatedTargets().contains(target));

    QString error;
    const fc::UndoBackupResult undoResult = fc::restoreUndoBackup(backup, &error);
    QVERIFY2(undoResult == fc::UndoBackupResult::Restored, qPrintable(error));
    QCOMPARE(readFile(target), QByteArray("disk-content"));
}

void OperationQueueTest::adoptUndoRecordIsUndoable()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    fc::OperationQueue queue;
    queue.setQueueSnapshotPath(dir.filePath(QStringLiteral("snapshot.json")));
    queue.setHistoryFilePath(dir.filePath(QStringLiteral("history.jsonl")));
    QSignalSpy finishedSpy(&queue, &fc::OperationQueue::operationFinished);
    QVERIFY(finishedSpy.isValid());

    const QString created = dir.filePath(QStringLiteral("created.txt"));
    const QString createdDirectory = dir.filePath(QStringLiteral("created-dir"));
    const QString original = dir.filePath(QStringLiteral("original.txt"));
    const QString backup = original + QStringLiteral(".fcundo-test");
    writeFile(created, "new");
    writeFile(original, "new-version");
    writeFile(backup, "old-version");

    fc::OperationRequest request;
    request.type = fc::OperationType::Extract;
    request.sources = {QStringLiteral("archive://C:/x/a.zip")};
    request.targetDirectory = dir.path();
    fc::Operation* adopted = queue.adoptUndoRecord(std::move(request), {created}, {createdDirectory},
                                                  {{original, backup}});
    QVERIFY(adopted != nullptr);
    // Adopted operations are finished without running: startQueued ignores
    // them and no finished signal is emitted.
    QCOMPARE(adopted->status(), fc::OperationStatus::Succeeded);
    QVERIFY(adopted->hasRunReturned());
    QCOMPARE(finishedSpy.count(), 0);
    QVERIFY(adopted->canUndo());
    QVERIFY(queue.lastUndoable() == adopted);
    QCOMPARE(adopted->undoCreatedTargets(), QStringList{created});
    QCOMPARE(adopted->undoCreatedDirectories(), QStringList{createdDirectory});
    QCOMPARE(adopted->undoBackupRecords().size(), 1);
    QCOMPARE(adopted->undoBackupRecords().constFirst().originalPath, original);
    QCOMPARE(adopted->undoBackupRecords().constFirst().backupPath, backup);
}

void OperationQueueTest::moveWithSkipKeepsSource()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourceTree = dir.filePath(QStringLiteral("source/tree"));
    QVERIFY(QDir().mkpath(sourceTree));
    writeFile(sourceTree + QStringLiteral("/kept.txt"), "kept");
    writeFile(sourceTree + QStringLiteral("/skipped.txt"), "source-version");
    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(targetDir + QStringLiteral("/tree")));
    writeFile(targetDir + QStringLiteral("/tree/skipped.txt"), "target-version");

    fc::OperationRequest request;
    request.type = fc::OperationType::Move;
    request.sources = {sourceTree};
    request.targetDirectory = targetDir;
    request.conflictPolicy = fc::ConflictPolicy::Skip;
    fc::Operation operation(std::move(request));
    operation.run();

    // The skipped file exists only in the source, so the move must not
    // delete the source tree.
    QCOMPARE(operation.status(), fc::OperationStatus::Failed);
    QVERIFY(QFileInfo::exists(sourceTree + QStringLiteral("/skipped.txt")));
    QCOMPARE(readFile(sourceTree + QStringLiteral("/skipped.txt")), QByteArray("source-version"));
    QCOMPARE(readFile(targetDir + QStringLiteral("/tree/skipped.txt")), QByteArray("target-version"));
    QCOMPARE(readFile(targetDir + QStringLiteral("/tree/kept.txt")), QByteArray("kept"));
}

void OperationQueueTest::resumeReusesResolvedTarget()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourceTree = dir.filePath(QStringLiteral("source/tree"));
    QVERIFY(QDir().mkpath(sourceTree));
    writeFile(sourceTree + QStringLiteral("/a.txt"), "a-new");
    writeFile(sourceTree + QStringLiteral("/b.txt"), "b");
    const QString targetDir = dir.filePath(QStringLiteral("target"));
    const QString partialTarget = targetDir + QStringLiteral("/tree");
    QVERIFY(QDir().mkpath(partialTarget));
    writeFile(partialTarget + QStringLiteral("/a.txt"), "a-old");

    fc::OperationRequest request;
    request.type = fc::OperationType::Copy;
    request.sources = {sourceTree};
    request.targetDirectory = targetDir;
    request.conflictPolicy = fc::ConflictPolicy::AutoRename;
    fc::Operation operation(std::move(request));
    operation.setCompletedElements({sourceTree + QStringLiteral("/a.txt")});
    operation.setResolvedTargets(
        {{sourceTree + u'\n' + targetDir, partialTarget}});
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    // Resume merged into the existing partial tree instead of "tree (2)".
    QCOMPARE(readFile(partialTarget + QStringLiteral("/a.txt")), QByteArray("a-old"));
    QCOMPARE(readFile(partialTarget + QStringLiteral("/b.txt")), QByteArray("b"));
    QVERIFY(!QFileInfo::exists(targetDir + QStringLiteral("/tree (2)")));
}

void OperationQueueTest::autoRenameExhaustionFails()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourceDir = dir.filePath(QStringLiteral("source"));
    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(sourceDir));
    QVERIFY(QDir().mkpath(targetDir));

    const QString source = sourceDir + QStringLiteral("/x.txt");
    writeFile(source, "payload");

    // Occupy the candidate and every AutoRename candidate "x (2)" .. "x (9999)".
    {
        QFile occupied(targetDir + QStringLiteral("/x.txt"));
        QVERIFY(occupied.open(QIODevice::WriteOnly));
    }
    for (int counter = 2; counter < 10000; ++counter)
    {
        const QString occupiedPath = targetDir + QStringLiteral("/x (%1).txt").arg(counter);
        QFile occupied(occupiedPath);
        QVERIFY2(occupied.open(QIODevice::WriteOnly), qPrintable(occupiedPath));
    }

    fc::OperationRequest request;
    request.type = fc::OperationType::Copy;
    request.sources = {source};
    request.targetDirectory = targetDir;
    request.conflictPolicy = fc::ConflictPolicy::AutoRename;
    fc::Operation operation(std::move(request));
    operation.run();

    // Exhausting AutoRename is an error, never a silent policy skip.
    QCOMPARE(operation.status(), fc::OperationStatus::Failed);
    QVERIFY(!operation.errors().isEmpty());
    QVERIFY(!operation.structuredErrors().isEmpty());
    const fc::OperationErrorInfo error = operation.structuredErrors().constLast();
    QCOMPARE(error.source, source);
    QVERIFY(error.message.contains(QStringLiteral("Could not find a unique name")));
    QCOMPARE(error.code, 80ul); // ERROR_FILE_EXISTS
    // The source is untouched and no new "x.txt" was written over the occupied one.
    QCOMPARE(readFile(source), QByteArray("payload"));
    QVERIFY(QFileInfo::exists(targetDir + QStringLiteral("/x.txt")));
}

void OperationQueueTest::danglingJunctionOccupiesTarget()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourceDir = dir.filePath(QStringLiteral("source"));
    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(sourceDir));
    QVERIFY(QDir().mkpath(targetDir));
    const QString source = sourceDir + QStringLiteral("/link.txt");
    writeFile(source, "new-content");

    // A junction whose target is gone still occupies its own name. Junctions
    // need no privilege to create; only the link itself is removed afterwards.
    const QString occupied = targetDir + QStringLiteral("/link.txt");
    const QString missingTarget = dir.filePath(QStringLiteral("missing-target"));
    if (QProcess::execute(QStringLiteral("cmd"),
                          {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                           QDir::toNativeSeparators(occupied), QDir::toNativeSeparators(missingTarget)})
        != 0)
    {
        QSKIP("cannot create a junction in this session (mklink /J failed)");
    }
    QVERIFY(QFileInfo(occupied).isJunction() || QFileInfo(occupied).isSymLink());

    fc::OperationRequest request;
    request.type = fc::OperationType::Copy;
    request.sources = {source};
    request.targetDirectory = targetDir;
    request.conflictPolicy = fc::ConflictPolicy::Skip;
    fc::Operation operation(std::move(request));
    operation.run();

    // The junction counts as occupying the target path: the copy is skipped
    // cleanly instead of trying to write a file over the dangling link.
    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    QVERIFY(operation.errors().isEmpty());
    QVERIFY(QFileInfo(occupied).isJunction() || QFileInfo(occupied).isSymLink());
    QCOMPARE(readFile(source), QByteArray("new-content"));

    // Remove the link itself, never its (missing) target.
    if (!QDir().rmdir(occupied))
    {
        QProcess::execute(QStringLiteral("cmd"),
                          {QStringLiteral("/c"), QStringLiteral("rmdir"), QDir::toNativeSeparators(occupied)});
    }
    QVERIFY(!QFileInfo(occupied).isSymLink() && !QFileInfo(occupied).isJunction());
}

QTEST_GUILESS_MAIN(OperationQueueTest)
#include "tst_operationqueue.moc"
