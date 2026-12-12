#include "fcops/Operation.h"
#include "fcwin/FileOps.h"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

#include <windows.h>

#undef CreateDirectory // windows.h macro would break OperationType::CreateDirectory below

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
    void streamedCopyResumesAfterCancel();
    void copiesDirectoryTree();
    void movesFile();
    void deletesRecursively();
    void deleteDoesNotFollowJunction();
    void deleteHonoursCancel();
    void createsDirectory();
    void splitsAndCombines();
    void wipesFile();
    void listsAlternateStreams();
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

void FileOperationsTest::streamedCopyResumesAfterCancel()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("stream-source.bin"));
    const QString target = dir.filePath(QStringLiteral("stream-target.bin"));
    QByteArray content(3 * 1024 * 1024, '\0');
    for (qsizetype i = 0; i < content.size(); ++i)
    {
        content[i] = static_cast<char>('A' + (i % 26));
    }
    writeFile(source, content);

    fc::win::StreamedCopyOptions options;
    options.bytesPerSecond = 0;
    options.resume = true;
    bool cancelled = false;
    const auto firstResult = fc::win::copyFileStreamed(
        source, target,
        [&cancelled](std::uint64_t, std::uint64_t) {
            if (!cancelled)
            {
                cancelled = true;
                return false;
            }
            return true;
        },
        options);
    QVERIFY(!firstResult.has_value());
    QVERIFY(!QFile::exists(target));
    QVERIFY(QFile::exists(target + QStringLiteral(".fcpartial")));
    QVERIFY(QFile::exists(target + QStringLiteral(".fcjournal")));

    const auto secondResult = fc::win::copyFileStreamed(
        source, target, [](std::uint64_t, std::uint64_t) { return true; }, options);
    QVERIFY2(secondResult.has_value(), qPrintable(secondResult ? QString() : secondResult.error().message));
    QFile copied(target);
    QVERIFY(copied.open(QIODevice::ReadOnly));
    QCOMPARE(copied.readAll(), content);
    QVERIFY(!QFile::exists(target + QStringLiteral(".fcpartial")));
    QVERIFY(!QFile::exists(target + QStringLiteral(".fcjournal")));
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

void FileOperationsTest::deleteDoesNotFollowJunction()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString target = dir.filePath(QStringLiteral("target"));
    const QString victim = dir.filePath(QStringLiteral("victim"));
    QVERIFY(QDir().mkpath(target));
    QVERIFY(QDir().mkpath(victim));
    writeFile(target + QStringLiteral("/sentinel.txt"), "keep-me");
    writeFile(victim + QStringLiteral("/own.txt"), "x");

    const QString junction = victim + QStringLiteral("/link");
    // mklink /J creates a junction without SeCreateSymbolicLinkPrivilege.
    QCOMPARE(QProcess::execute(QStringLiteral("cmd"),
                               {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                                QDir::toNativeSeparators(junction), QDir::toNativeSeparators(target)}),
             0);

    const auto result = fc::win::deletePath(victim, [](std::uint64_t, std::uint64_t) { return true; });
    QVERIFY(result.has_value());
    QVERIFY(!QFile::exists(victim));
    // The junction target and its contents must survive untouched.
    QVERIFY(QFile::exists(target + QStringLiteral("/sentinel.txt")));
}

void FileOperationsTest::deleteHonoursCancel()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString victim = dir.filePath(QStringLiteral("victim"));
    QVERIFY(QDir().mkpath(victim));
    for (int i = 0; i < 5; ++i)
    {
        writeFile(victim + QStringLiteral("/file%1.txt").arg(i), "x");
    }

    const auto result = fc::win::deletePath(victim, [](std::uint64_t, std::uint64_t) { return false; });
    QVERIFY(!result.has_value());
    QVERIFY(QDir(victim).entryList(QDir::Files).size() < 5);
    QVERIFY(QDir(victim).entryList(QDir::Files).size() >= 3);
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

void FileOperationsTest::splitsAndCombines()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("data.bin"));

    QByteArray content(2 * 1024 * 1024 + 123, 'x');
    for (qsizetype i = 0; i < content.size(); ++i)
    {
        content[i] = static_cast<char>(i % 251);
    }
    writeFile(source, content);

    {
        fc::OperationRequest request;
        request.type = fc::OperationType::Split;
        request.sources = {source};
        request.option = 1024 * 1024;
        fc::Operation operation(std::move(request));
        operation.run();
        QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    }
    QVERIFY(QFile::exists(source + QStringLiteral(".001")));
    QVERIFY(QFile::exists(source + QStringLiteral(".003")));
    QVERIFY(!QFile::exists(source + QStringLiteral(".004")));

    {
        fc::OperationRequest request;
        request.type = fc::OperationType::Combine;
        request.sources = {source + QStringLiteral(".001")};
        fc::Operation operation(std::move(request));
        operation.run();
        QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    }

    QFile combined(source + QStringLiteral(".combined"));
    QVERIFY(combined.open(QIODevice::ReadOnly));
    QCOMPARE(combined.readAll(), content);
}

void FileOperationsTest::wipesFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString victim = dir.filePath(QStringLiteral("secret.bin"));
    writeFile(victim, QByteArray(4096, 'z'));

    fc::OperationRequest request;
    request.type = fc::OperationType::Wipe;
    request.sources = {victim};
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    QVERIFY(!QFile::exists(victim));
}

void FileOperationsTest::listsAlternateStreams()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("ads.txt"));
    writeFile(path, "main");
    {
        QFile stream(path + QStringLiteral(":secret"));
        QVERIFY(stream.open(QIODevice::WriteOnly));
        stream.write("hidden");
    }

    const auto streams = fc::win::listAlternateStreams(path);
    QVERIFY(streams.has_value());
    bool found = false;
    for (const fc::win::DataStream& stream : *streams)
    {
        if (stream.name.contains(QStringLiteral("secret")))
        {
            found = true;
            QCOMPARE(stream.size, std::uint64_t{6});
        }
    }
    QVERIFY(found);
}

QTEST_GUILESS_MAIN(FileOperationsTest)
#include "tst_fileoperations.moc"
