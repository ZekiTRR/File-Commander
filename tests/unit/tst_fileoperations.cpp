#include "fcops/Operation.h"
#include "fcwin/FileOps.h"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

#include <windows.h>
#include <aclapi.h>

#include <vector>

#undef CreateDirectory // windows.h macro would break OperationType::CreateDirectory below

namespace {

void writeFile(const QString& path, const QByteArray& content)
{
    QFile file(path);
    QVERIFY2(file.open(QIODevice::WriteOnly), qPrintable(path));
    file.write(content);
}

QByteArray readAllBytes(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return {};
    }
    return file.readAll();
}

QByteArray patternedBytes(qsizetype size)
{
    QByteArray content(size, '\0');
    for (qsizetype i = 0; i < size; ++i)
    {
        content[i] = static_cast<char>('A' + (i % 26));
    }
    return content;
}

// True when any temp sidecar of the copy/move pipelines is left in `directory`.
bool hasCopyLeftovers(const QString& directory)
{
    const QStringList entries = QDir(directory).entryList(QDir::Files | QDir::Hidden | QDir::System);
    for (const QString& name : entries)
    {
        if (name.contains(QStringLiteral(".fctmp-")) || name.endsWith(QStringLiteral(".fcpartial"))
            || name.endsWith(QStringLiteral(".fcjournal")))
        {
            return true;
        }
    }
    return false;
}

// Adds a DENY FILE_LIST_DIRECTORY ACE for the current user on one directory
// and restores the original DACL on destruction, so QTemporaryDir can always
// clean up. Listing the directory then fails with ERROR_ACCESS_DENIED even
// though its attributes remain readable (GetFileAttributesW is not denied).
class DenyListDirectoryGuard
{
public:
    explicit DenyListDirectoryGuard(const QString& path)
        : m_path(QDir::toNativeSeparators(path).toStdWString())
    {
        PSECURITY_DESCRIPTOR originalDescriptor = nullptr;
        PACL originalDacl = nullptr;
        if (GetNamedSecurityInfoW(m_path.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                  &originalDacl, nullptr, &originalDescriptor)
            != ERROR_SUCCESS)
        {
            return;
        }
        m_originalDescriptor = originalDescriptor;
        m_originalDacl = originalDacl; // points into m_originalDescriptor

        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        {
            return;
        }
        DWORD tokenSize = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &tokenSize);
        std::vector<BYTE> buffer(tokenSize);
        PSID userSid = nullptr;
        if (tokenSize > 0 && GetTokenInformation(token, TokenUser, buffer.data(), tokenSize, &tokenSize))
        {
            userSid = reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid;
        }
        CloseHandle(token);
        if (userSid == nullptr)
        {
            return;
        }

        EXPLICIT_ACCESS_W access{};
        access.grfAccessPermissions = FILE_LIST_DIRECTORY;
        access.grfAccessMode = DENY_ACCESS;
        access.grfInheritance = NO_INHERITANCE;
        access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        access.Trustee.TrusteeType = TRUSTEE_IS_USER;
        access.Trustee.ptstrName = reinterpret_cast<LPWSTR>(userSid);

        PACL newDacl = nullptr;
        if (SetEntriesInAclW(1, &access, originalDacl, &newDacl) != ERROR_SUCCESS || newDacl == nullptr)
        {
            return;
        }
        const DWORD setResult =
            SetNamedSecurityInfoW(m_path.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, newDacl,
                                  nullptr);
        LocalFree(newDacl);
        m_installed = setResult == ERROR_SUCCESS;
    }

    ~DenyListDirectoryGuard()
    {
        restore();
    }

    DenyListDirectoryGuard(const DenyListDirectoryGuard&) = delete;
    DenyListDirectoryGuard& operator=(const DenyListDirectoryGuard&) = delete;

    [[nodiscard]] bool installed() const noexcept
    {
        return m_installed;
    }

    void restore()
    {
        if (m_installed && m_originalDescriptor != nullptr)
        {
            SetNamedSecurityInfoW(m_path.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                  m_originalDacl, nullptr);
            m_installed = false;
        }
        if (m_originalDescriptor != nullptr)
        {
            LocalFree(m_originalDescriptor);
            m_originalDescriptor = nullptr;
            m_originalDacl = nullptr;
        }
    }

private:
    std::wstring m_path;
    PSECURITY_DESCRIPTOR m_originalDescriptor = nullptr;
    PACL m_originalDacl = nullptr;
    bool m_installed = false;
};

} // namespace

class FileOperationsTest final : public QObject
{
    Q_OBJECT

private slots:
    void copiesFile();
    void streamedCopyResumesAfterCancel();
    void streamedCopyCopiesAcl();
    void copiesDirectoryTree();
    void multiTargetCopy();
    void scanAheadCountsTreeTotal();
    void movesFile();
    void deletesRecursively();
    void deleteDoesNotFollowJunction();
    void deleteTreeDoesNotFollowJunction();
    void deleteHonoursCancel();
    void deleteTreeHonoursCancelFlag();
    void createsDirectory();
    void splitsAndCombines();
    void wipesFile();
    void listsAlternateStreams();
    void crossVolumeMoveReplacesExistingTarget();
    void crossVolumeMoveCancelKeepsExistingTarget();
    void crossVolumeMoveCancelStreamedCleansUp();
    void crossVolumeMoveNewTargetCancelLeavesNoTarget();
    void copyReportsUnreadableSubdirectory();
    void moveKeepsSourceWhenUnreadableSubdir();
    void streamedCancelCleansLongPathSidecars();
    void moveFileSameVolumeReplacesExistingTarget();
    void moveFileRenamesDirectorySameVolume();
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

void FileOperationsTest::streamedCopyCopiesAcl()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("acl-source.txt"));
    const QString target = dir.filePath(QStringLiteral("acl-target.txt"));
    writeFile(source, "acl payload");

    const auto daclBytesOf = [](const QString& path) -> QByteArray {
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        PACL acl = nullptr;
        const DWORD result = GetNamedSecurityInfoW(reinterpret_cast<LPCWSTR>(path.utf16()), SE_FILE_OBJECT,
                                                   DACL_SECURITY_INFORMATION, nullptr, nullptr, &acl, nullptr,
                                                   &descriptor);
        if (result != ERROR_SUCCESS || acl == nullptr) {
            if (descriptor != nullptr) {
                LocalFree(descriptor);
            }
            return {};
        }
        QByteArray bytes(reinterpret_cast<const char*>(acl), static_cast<qsizetype>(acl->AclSize));
        LocalFree(descriptor);
        return bytes;
    };

    // Restrict the source to a protected DACL with a single owner-full-control
    // ACE, so the result cannot be a side effect of folder inheritance.
    PSECURITY_DESCRIPTOR ownerDescriptor = nullptr;
    PSID ownerSid = nullptr;
    QCOMPARE(GetNamedSecurityInfoW(reinterpret_cast<LPCWSTR>(source.utf16()), SE_FILE_OBJECT,
                                   OWNER_SECURITY_INFORMATION, &ownerSid, nullptr, nullptr, nullptr,
                                   &ownerDescriptor),
             DWORD{ERROR_SUCCESS});
    QVERIFY(ownerSid != nullptr);
    const DWORD sidLength = GetLengthSid(ownerSid);
    QByteArray ownerBytes(sidLength, Qt::Uninitialized);
    QVERIFY(CopySid(sidLength, reinterpret_cast<PSID>(ownerBytes.data()), ownerSid) != 0);
    LocalFree(ownerDescriptor);

    SECURITY_DESCRIPTOR descriptor{};
    QVERIFY(InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) != 0);
    PACL acl = static_cast<PACL>(LocalAlloc(LPTR, sizeof(ACL) + 256));
    QVERIFY(acl != nullptr);
    QVERIFY(InitializeAcl(acl, sizeof(ACL) + 256, ACL_REVISION) != 0);
    QVERIFY(AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL,
                                reinterpret_cast<PSID>(ownerBytes.data()))
            != 0);
    QVERIFY(SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE) != 0);
    std::wstring sourceWide = QDir::toNativeSeparators(source).toStdWString();
    QCOMPARE(SetNamedSecurityInfoW(sourceWide.data(), SE_FILE_OBJECT,
                                   DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr,
                                   nullptr, acl, nullptr),
             DWORD{ERROR_SUCCESS});
    const QByteArray sourceDacl = daclBytesOf(source);
    QVERIFY(!sourceDacl.isEmpty());

    fc::win::StreamedCopyOptions options;
    options.copyAcl = true;
    const auto result = fc::win::copyFileStreamed(
        source, target, [](std::uint64_t, std::uint64_t) { return true; }, options);
    QVERIFY2(result.has_value(), qPrintable(result ? QString() : result.error().message));

    QCOMPARE(daclBytesOf(target), sourceDacl);
    LocalFree(acl);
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

void FileOperationsTest::multiTargetCopy()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourceFile = dir.filePath(QStringLiteral("multi.txt"));
    writeFile(sourceFile, "multi-target");
    const QString sourceTree = dir.filePath(QStringLiteral("mtree"));
    QVERIFY(QDir().mkpath(sourceTree + QStringLiteral("/inner")));
    writeFile(sourceTree + QStringLiteral("/inner/data.txt"), "tree-data");

    const QString target1 = dir.filePath(QStringLiteral("t1"));
    const QString target2 = dir.filePath(QStringLiteral("t2"));
    QVERIFY(QDir().mkpath(target1));
    QVERIFY(QDir().mkpath(target2));

    fc::OperationRequest request;
    request.type = fc::OperationType::Copy;
    request.sources = {sourceFile, sourceTree};
    request.targetDirectories = {target1, target2};
    request.conflictPolicy = fc::ConflictPolicy::AutoRename;
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    QCOMPARE(operation.totalBytes(), std::uint64_t{(12 + 9) * 2});
    for (const QString& target : {target1, target2}) {
        QVERIFY(QFile::exists(target + QStringLiteral("/multi.txt")));
        QFile copied(target + QStringLiteral("/multi.txt"));
        QVERIFY(copied.open(QIODevice::ReadOnly));
        QCOMPARE(copied.readAll(), QByteArray("multi-target"));
        QVERIFY(QFile::exists(target + QStringLiteral("/mtree/inner/data.txt")));
        QFile treeCopy(target + QStringLiteral("/mtree/inner/data.txt"));
        QVERIFY(treeCopy.open(QIODevice::ReadOnly));
        QCOMPARE(treeCopy.readAll(), QByteArray("tree-data"));
    }
}

void FileOperationsTest::scanAheadCountsTreeTotal()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourceTree = dir.filePath(QStringLiteral("scan-tree"));
    std::uint64_t expectedTotal = 0;
    for (int sub = 0; sub < 3; ++sub)
    {
        const QString subDir = sourceTree + QStringLiteral("/sub%1").arg(sub);
        QVERIFY(QDir().mkpath(subDir));
        for (int i = 0; i < 40; ++i)
        {
            const QByteArray content(17 + i + sub, 'x');
            expectedTotal += static_cast<std::uint64_t>(content.size());
            writeFile(subDir + QStringLiteral("/file%1.bin").arg(i), content);
        }
    }
    const QString targetDir = dir.filePath(QStringLiteral("scan-target"));
    QVERIFY(QDir().mkpath(targetDir));

    fc::OperationRequest request;
    request.type = fc::OperationType::Copy;
    request.sources = {sourceTree};
    request.targetDirectory = targetDir;
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    QCOMPARE(operation.totalBytes(), expectedTotal);
    QCOMPARE(operation.processedBytes(), expectedTotal);
    QVERIFY(QFile::exists(targetDir + QStringLiteral("/scan-tree/sub2/file39.bin")));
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

void FileOperationsTest::deleteTreeDoesNotFollowJunction()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString target = dir.filePath(QStringLiteral("junction-target"));
    const QString victim = dir.filePath(QStringLiteral("junction-victim"));
    QVERIFY(QDir().mkpath(target));
    QVERIFY(QDir().mkpath(victim + QStringLiteral("/sub")));
    writeFile(target + QStringLiteral("/sentinel.txt"), "keep-me");
    writeFile(victim + QStringLiteral("/own.txt"), "x");
    writeFile(victim + QStringLiteral("/sub/nested.txt"), "y");

    const QString junction = victim + QStringLiteral("/sub/link");
    // mklink /J creates a junction without SeCreateSymbolicLinkPrivilege.
    if (QProcess::execute(QStringLiteral("cmd"),
                          {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                           QDir::toNativeSeparators(junction), QDir::toNativeSeparators(target)})
        != 0)
    {
        QSKIP("cannot create a junction in this session (mklink /J failed)");
    }

    fc::OperationRequest request;
    request.type = fc::OperationType::Delete;
    request.sources = {victim};
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Succeeded);
    QVERIFY(!QFileInfo::exists(victim));
    // Neither the scan-ahead nor the delete walk may enter the junction: the
    // target tree is not part of the source, so only the two real files count.
    QCOMPARE(operation.totalBytes(), std::uint64_t{2});
    QCOMPARE(operation.processedBytes(), std::uint64_t{2});
    QFile sentinel(target + QStringLiteral("/sentinel.txt"));
    QVERIFY(sentinel.open(QIODevice::ReadOnly));
    QCOMPARE(sentinel.readAll(), QByteArray("keep-me"));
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

void FileOperationsTest::deleteTreeHonoursCancelFlag()
{
    // Operation-level counterpart of deleteHonoursCancel (which drives the
    // raw win::deletePath progress callback): cancel via requestCancel()
    // mid-run -- signalled from the synchronous progress emission after the
    // first element is removed -- must stop the element-by-element tree
    // walk and leave the remaining entries in place.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString victim = dir.filePath(QStringLiteral("victim"));
    QVERIFY(QDir().mkpath(victim + QStringLiteral("/deep")));
    constexpr int fileCount = 6;
    for (int i = 0; i < fileCount; ++i)
    {
        writeFile(victim + QStringLiteral("/file%1.txt").arg(i), "x");
    }
    writeFile(victim + QStringLiteral("/deep/nested.txt"), "y");

    fc::OperationRequest request;
    request.type = fc::OperationType::Delete;
    request.sources = {victim};
    fc::Operation operation(std::move(request));
    connect(&operation, &fc::Operation::progressChanged, &operation,
            [&operation] {
                if (operation.processedBytes() > 0)
                {
                    operation.requestCancel();
                }
            });
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Cancelled);
    QVERIFY(QDir(victim).exists());
    // At most the first element (plus possibly empty directories freed
    // alongside it) is gone; the remaining files must survive.
    const QStringList remaining =
        QDir(victim).entryList(QStringList{QStringLiteral("*.txt")}, QDir::Files);
    QVERIFY2(remaining.size() >= fileCount - 1,
             qPrintable(QStringLiteral("expected most files to survive, found %1/%2")
                            .arg(remaining.size())
                            .arg(fileCount)));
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

void FileOperationsTest::crossVolumeMoveReplacesExistingTarget()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("src.txt"));
    const QString target = dir.filePath(QStringLiteral("dst.txt"));
    writeFile(source, "A");
    writeFile(target, "B");

    fc::win::StreamedCopyOptions options;
    options.resume = false;
    const auto result = fc::win::moveFileCrossVolume(
        source, target, [](std::uint64_t, std::uint64_t) { return true; }, options);
    QVERIFY2(result.has_value(), qPrintable(result ? QString() : result.error().message));

    QVERIFY(!QFile::exists(source));
    QCOMPARE(readAllBytes(target), QByteArray("A"));
    QVERIFY(!hasCopyLeftovers(dir.path()));
}

void FileOperationsTest::crossVolumeMoveCancelKeepsExistingTarget()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("src.bin"));
    const QString target = dir.filePath(QStringLiteral("dst.bin"));
    const QByteArray content = patternedBytes(2 * 1024 * 1024);
    writeFile(source, content);
    writeFile(target, "B");

    fc::win::StreamedCopyOptions options;
    options.resume = false; // CopyFile2 pipeline (atomic sibling temp for the existing target)
    bool cancelled = false;
    const auto result = fc::win::moveFileCrossVolume(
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
    QVERIFY(!result.has_value());
    QCOMPARE(result.error().code, static_cast<unsigned long>(ERROR_REQUEST_ABORTED));
    QVERIFY(cancelled);
    QVERIFY(QFile::exists(source));
    QCOMPARE(readAllBytes(source), content);
    QCOMPARE(readAllBytes(target), QByteArray("B"));
    QVERIFY(!hasCopyLeftovers(dir.path()));
}

void FileOperationsTest::crossVolumeMoveCancelStreamedCleansUp()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("src.bin"));
    const QString target = dir.filePath(QStringLiteral("dst.bin"));
    const QByteArray content = patternedBytes(2 * 1024 * 1024);
    writeFile(source, content);
    writeFile(target, "B");

    fc::win::StreamedCopyOptions options;
    options.bytesPerSecond = 1000000000; // > 0 forces the streamed writer
    options.resume = false;
    options.copyAcl = false;
    bool cancelled = false;
    const auto result = fc::win::moveFileCrossVolume(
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
    QVERIFY(!result.has_value());
    QCOMPARE(result.error().code, static_cast<unsigned long>(ERROR_REQUEST_ABORTED));
    QVERIFY(cancelled);
    QVERIFY(QFile::exists(source));
    QCOMPARE(readAllBytes(source), content);
    QCOMPARE(readAllBytes(target), QByteArray("B"));
    QVERIFY(!QFile::exists(target + QStringLiteral(".fcpartial")));
    QVERIFY(!QFile::exists(target + QStringLiteral(".fcjournal")));
    QVERIFY(!hasCopyLeftovers(dir.path()));
}

void FileOperationsTest::crossVolumeMoveNewTargetCancelLeavesNoTarget()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("src.bin"));
    const QString target = dir.filePath(QStringLiteral("dst.bin"));
    const QByteArray content = patternedBytes(2 * 1024 * 1024);
    writeFile(source, content);
    QVERIFY(!QFile::exists(target));

    fc::win::StreamedCopyOptions options;
    options.resume = false; // CopyFile2 writes the new target directly; failure must remove it
    bool cancelled = false;
    const auto result = fc::win::moveFileCrossVolume(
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
    QVERIFY(!result.has_value());
    QCOMPARE(result.error().code, static_cast<unsigned long>(ERROR_REQUEST_ABORTED));
    QVERIFY(cancelled);
    QVERIFY(QFile::exists(source));
    QCOMPARE(readAllBytes(source), content);
    QVERIFY(!QFile::exists(target));
    QVERIFY(!hasCopyLeftovers(dir.path()));
}

void FileOperationsTest::copyReportsUnreadableSubdirectory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("source"));
    const QString locked = source + QStringLiteral("/locked");
    QVERIFY(QDir().mkpath(locked));
    writeFile(source + QStringLiteral("/ok.txt"), "ok");
    writeFile(locked + QStringLiteral("/secret.txt"), "secret");
    const QString targetDir = dir.filePath(QStringLiteral("target"));
    QVERIFY(QDir().mkpath(targetDir));

    DenyListDirectoryGuard deny(locked);
    if (!deny.installed())
    {
        QSKIP("cannot apply a deny ACE in this environment");
    }
    if (fc::win::listDirectory(locked).has_value())
    {
        QSKIP("DENY FILE_LIST_DIRECTORY is not enforced for this process");
    }

    fc::OperationRequest request;
    request.type = fc::OperationType::Copy;
    request.sources = {source};
    request.targetDirectory = targetDir;
    request.conflictPolicy = fc::ConflictPolicy::AutoRename;
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Failed);
    const QStringList errors = operation.errors();
    bool lockedError = false;
    for (const QString& message : errors)
    {
        if (message.contains(locked))
        {
            lockedError = true;
        }
    }
    QVERIFY2(lockedError, qPrintable(errors.join(QStringLiteral(" | "))));
    // The scan-ahead and the tree copy each hit the unreadable branch.
    QVERIFY2(operation.structuredErrors().size() >= 2,
             qPrintable(QStringLiteral("expected listing errors from scan-ahead and copyTree, got %1")
                            .arg(operation.structuredErrors().size())));
    QVERIFY(QFile::exists(targetDir + QStringLiteral("/source/ok.txt")));
    QVERIFY(!QFile::exists(targetDir + QStringLiteral("/source/locked/secret.txt")));
}

void FileOperationsTest::moveKeepsSourceWhenUnreadableSubdir()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("source"));
    const QString locked = source + QStringLiteral("/locked");
    QVERIFY(QDir().mkpath(locked));
    writeFile(source + QStringLiteral("/ok.txt"), "ok");
    writeFile(locked + QStringLiteral("/secret.txt"), "secret");
    const QString targetDir = dir.filePath(QStringLiteral("target"));
    // Pre-create a non-empty destination folder: the same-volume rename cannot
    // replace it, so the Move takes the copyTree + delete fallback.
    const QString target = targetDir + QStringLiteral("/source");
    QVERIFY(QDir().mkpath(target));
    writeFile(target + QStringLiteral("/keep.txt"), "existing");

    DenyListDirectoryGuard deny(locked);
    if (!deny.installed())
    {
        QSKIP("cannot apply a deny ACE in this environment");
    }
    if (fc::win::listDirectory(locked).has_value())
    {
        QSKIP("DENY FILE_LIST_DIRECTORY is not enforced for this process");
    }

    fc::OperationRequest request;
    request.type = fc::OperationType::Move;
    request.sources = {source};
    request.targetDirectory = targetDir;
    request.conflictPolicy = fc::ConflictPolicy::Overwrite;
    fc::Operation operation(std::move(request));
    operation.run();

    QCOMPARE(operation.status(), fc::OperationStatus::Failed);
    const QStringList errors = operation.errors();
    bool lockedError = false;
    for (const QString& message : errors)
    {
        if (message.contains(locked))
        {
            lockedError = true;
        }
    }
    QVERIFY2(lockedError, qPrintable(errors.join(QStringLiteral(" | "))));
    // The copy was incomplete, so the source directory must not have been
    // removed. Files that were moved to the target before the error (ok.txt)
    // are gone from the source as for any Move; the unreadable branch
    // (locked/) stays untouched in the source.
    QVERIFY(QDir().exists(source));
    QVERIFY(QFile::exists(locked + QStringLiteral("/secret.txt")));
    QCOMPARE(readAllBytes(locked + QStringLiteral("/secret.txt")), QByteArray("secret"));
    QVERIFY(QFile::exists(target + QStringLiteral("/ok.txt")));
    QCOMPARE(readAllBytes(target + QStringLiteral("/ok.txt")), QByteArray("ok"));
    QVERIFY(QFile::exists(target + QStringLiteral("/keep.txt")));
}

void FileOperationsTest::streamedCancelCleansLongPathSidecars()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("long-src.bin"));
    const QByteArray content = patternedBytes(2 * 1024 * 1024);
    writeFile(source, content);

    // Build a target whose own path fits MAX_PATH (259) but whose
    // ".fcpartial"/".fcjournal" sidecars exceed it, so only extended-length
    // Win32 paths can delete them.
    const QString fileName = QStringLiteral("target.bin");
    constexpr int maxPathLength = 259;
    constexpr int desiredTargetLength = maxPathLength - 1; // 258: file itself is reachable
    const int dirNameLength = desiredTargetLength - dir.path().size() - 1 - 1 - fileName.size();
    QVERIFY2(dirNameLength > 10 && dirNameLength <= 250,
             qPrintable(QStringLiteral("temp path too long for the test: %1").arg(dir.path())));
    const QString longDir = dir.path() + u'/' + QString(dirNameLength, u'L');
    QVERIFY(QDir().mkpath(longDir));
    const QString target = longDir + u'/' + fileName;
    QCOMPARE(target.size(), qsizetype{desiredTargetLength});
    QVERIFY(target.size() + 10 > qsizetype{maxPathLength}); // + ".fcpartial" exceeds MAX_PATH

    fc::win::StreamedCopyOptions options{0, false, false};
    bool cancelled = false;
    const auto result = fc::win::copyFileStreamed(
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
    QVERIFY(!result.has_value());
    QCOMPARE(result.error().code, static_cast<unsigned long>(ERROR_REQUEST_ABORTED));
    QVERIFY(cancelled);
    QVERIFY(QFile::exists(source));
    QCOMPARE(readAllBytes(source), content);

    // QDir/QFile may not see long paths; list through the Win32 helper.
    const auto listing = fc::win::listDirectory(longDir);
    QVERIFY2(listing.has_value(), qPrintable(listing ? QString() : listing.error().message));
    QVERIFY2(listing->empty(), qPrintable(QStringLiteral("leftover entries: %1").arg((*listing).size())));
}

void FileOperationsTest::moveFileSameVolumeReplacesExistingTarget()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("move-src.txt"));
    const QString target = dir.filePath(QStringLiteral("move-dst.txt"));
    writeFile(source, "A");
    writeFile(target, "B");

    const auto result = fc::win::moveFile(source, target, [](std::uint64_t, std::uint64_t) { return true; });
    QVERIFY2(result.has_value(), qPrintable(result ? QString() : result.error().message));
    QVERIFY(!QFile::exists(source));
    QCOMPARE(readAllBytes(target), QByteArray("A"));
    QVERIFY(!hasCopyLeftovers(dir.path()));
}

void FileOperationsTest::moveFileRenamesDirectorySameVolume()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("move-dir-src"));
    QVERIFY(QDir().mkpath(source + QStringLiteral("/inner")));
    writeFile(source + QStringLiteral("/inner/data.txt"), "data");
    const QString target = dir.filePath(QStringLiteral("move-dir-dst"));

    const auto result = fc::win::moveFile(source, target, [](std::uint64_t, std::uint64_t) { return true; });
    QVERIFY2(result.has_value(), qPrintable(result ? QString() : result.error().message));
    QVERIFY(!QFileInfo::exists(source));
    QCOMPARE(readAllBytes(target + QStringLiteral("/inner/data.txt")), QByteArray("data"));
}

QTEST_GUILESS_MAIN(FileOperationsTest)
#include "tst_fileoperations.moc"
