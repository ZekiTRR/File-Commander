#include "fcops/Operation.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

namespace {

void writeFile(const QString& path, const QByteArray& content)
{
    QFile file(path);
    QVERIFY2(file.open(QIODevice::WriteOnly), qPrintable(path));
    file.write(content);
}

} // namespace

class FileOperationsTest final : public QObject
{
    Q_OBJECT

private slots:
    void copiesFile();
    void copiesDirectoryTree();
    void movesFile();
    void deletesRecursively();
    void createsDirectory();
};

void FileOperationsTest::copiesFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("source.txt"));
    writeFile(source, "hello");
    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(targetDir));

    fc::OperationRequest request;
    request.type = fc::OperationType::Copy;
    request.sources = {source};
    request.targetDirectory = targetDir;
    request.conflictPolicy = fc::ConflictPolicy::AutoRename;
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    const QString target = dir.filePath(QStringLiteral("target/source.txt"));
    QVERIFY(QFile::exists(target));
    QFile copied(target);
    QVERIFY(copied.open(QIODevice::ReadOnly));
    QCOMPARE(copied.readAll(), QByteArray("hello"));
}

void FileOperationsTest::copiesDirectoryTree()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("tree"));
    QVERIFY(QDir().mkpath(source + QStringLiteral("/sub")));
    writeFile(source + QStringLiteral("/a.txt"), "a");
    writeFile(source + QStringLiteral("/sub/b.txt"), "b");

    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(targetDir));

    fc::OperationRequest request;
    request.type = fc::OperationType::Copy;
    request.sources = {source};
    request.targetDirectory = targetDir;
    request.conflictPolicy = fc::ConflictPolicy::AutoRename;
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    QVERIFY(QFile::exists(targetDir + QStringLiteral("/tree/a.txt")));
    QVERIFY(QFile::exists(targetDir + QStringLiteral("/tree/sub/b.txt")));
}

void FileOperationsTest::movesFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("move-me.txt"));
    writeFile(source, "data");
    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(targetDir));

    fc::OperationRequest request;
    request.type = fc::OperationType::Move;
    request.sources = {source};
    request.targetDirectory = targetDir;
    request.conflictPolicy = fc::ConflictPolicy::AutoRename;
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    QVERIFY(!QFile::exists(source));
    QVERIFY(QFile::exists(targetDir + QStringLiteral("/move-me.txt")));
}

void FileOperationsTest::deletesRecursively()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString victim = dir.filePath(QStringLiteral("victim"));
    QVERIFY(QDir().mkpath(victim + QStringLiteral("/deep")));
    writeFile(victim + QStringLiteral("/deep/file.bin"), "x");

    fc::OperationRequest request;
    request.type = fc::OperationType::Delete;
    request.sources = {victim};
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    QVERIFY(!QFile::exists(victim));
}

void FileOperationsTest::createsDirectory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("new/folder"));

    fc::OperationRequest request;
    request.type = fc::OperationType::CreateDirectory;
    request.sources = {path};
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    QVERIFY(QDir(path).exists());
}

QTEST_GUILESS_MAIN(FileOperationsTest)
#include "tst_fileoperations.moc"
