#include "fcwin/ClipboardFiles.h"
#include "fcwin/DirectoryChangeWatcher.h"
#include "fcwin/JumpList.h"
#include "fcwin/MasterPasswordStore.h"
#include "fcwin/SmbProvider.h"
#include "fcwin/VfsProvider.h"
#include "fcwin/WslProvider.h"
#include "fcwin/FileOps.h"
#include "fcwin/FileSecurityInfo.h"
#include "fcwin/IconLibrary.h"
#include "fcwin/PeInspector.h"
#include "fcwin/PluginSdk.h"
#include "fcwin/RegistryProvider.h"
#include "fcwin/ShellIcons.h"
#include "fcwin/ShellShortcut.h"
#include "fcwin/SignatureVerifier.h"
#include "fcwin/WdxHost.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QMetaType>
#include <QRandomGenerator>
#include <QGuiApplication>
#include <QImage>
#include <QProcess>
#include <QProcessEnvironment>
#include <QMimeData>
#include <QTimeZone>
#include <QUrl>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <windows.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

namespace {

// Win32 FILE_ATTRIBUTE_* values used by the assertions below.
constexpr std::uint32_t attrReadOnly = 0x00000001u; // FILE_ATTRIBUTE_READONLY
constexpr std::uint32_t attrDirectory = 0x00000010u; // FILE_ATTRIBUTE_DIRECTORY
constexpr std::uint32_t attrReparsePoint = 0x00000400u; // FILE_ATTRIBUTE_REPARSE_POINT

QString createTempFile(const QString& directory, const QString& name)
{
    const QString path = QDir(directory).filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || !file.write("fcwin test") || !file.flush())
    {
        return {};
    }
    file.close();
    return path;
}

QString normalized(const QString& path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path));
}

bool samePath(const QString& left, const QString& right)
{
    return normalized(left).compare(normalized(right), Qt::CaseInsensitive) == 0;
}

void forceRemove(const QString& path)
{
    // Deleting a read-only file fails on Windows; clear attributes first.
    (void)fc::win::setFileAttributes(path, 0, attrReadOnly);
    QFile::remove(path);
    QDir().rmdir(path);
}

} // namespace

class FcwinTest final : public QObject
{
    Q_OBJECT

private slots:
    void fileAttributesReadOnly();
    void fileTimesRoundtrip();
    void directoryBitPreserved();
    void shortcutRoundtrip();
    void shellIconsHighResolution();
    void shellIconForShortcutTarget();
    void transientErrors();
    void recycleBinList();
    void recycleRestore();
    void fileClipboardRoundtrip();
    void peInspectorSystemDll();
    void signatureVerificationSystemDll();
    void fileSecurityInfoTempFile();
    void registryProviderRoundtrip();
    void registryHklmWriteRefused();
    void deletePathDoesNotFollowJunction();
    void iconLibraryFormats();
    void directoryWatcherReportsChanges();
    void jumpListUpdateIsSafe();
    void wdxHostLoadsStubPlugin();
    void pluginstInfSelectsHostPluginFile();
    void masterPasswordStoreRoundtrip();
    void vfsSchemeAndAuthorityParsing();
    void serializedVfsProviderSerializesCalls();
    void vfsCredentialCacheClearing();
    void wipeFileRemovesOverwrittenFile();
    void deletePathClearsReadOnlyDirectory();
};

void FcwinTest::fileAttributesReadOnly()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = createTempFile(temp.path(), QStringLiteral("readonly.txt"));
    QVERIFY(!path.isEmpty());

    auto setResult = fc::win::setFileAttributes(path, attrReadOnly, 0);
    if (!setResult)
    {
        QFAIL(qPrintable(QStringLiteral("set read-only failed: %1").arg(setResult.error().message)));
    }

    auto attributes = fc::win::getPathAttributes(path);
    if (!attributes)
    {
        QFAIL(qPrintable(QStringLiteral("getPathAttributes failed: %1").arg(attributes.error().message)));
    }
    QVERIFY(attributes->attributes & attrReadOnly);

    auto clearResult = fc::win::setFileAttributes(path, 0, attrReadOnly);
    if (!clearResult)
    {
        QFAIL(qPrintable(QStringLiteral("clear read-only failed: %1").arg(clearResult.error().message)));
    }
    attributes = fc::win::getPathAttributes(path);
    QVERIFY(attributes.has_value());
    QVERIFY(!(attributes->attributes & attrReadOnly));

    forceRemove(path);
}

void FcwinTest::fileTimesRoundtrip()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = createTempFile(temp.path(), QStringLiteral("times.txt"));
    QVERIFY(!path.isEmpty());

    const QDateTime known(QDate(2020, 1, 2), QTime(3, 4, 5), QTimeZone::utc());
    fc::win::FileTimesSpec spec;
    spec.modified = known;
    auto setResult = fc::win::setFileTimes(path, spec);
    if (!setResult)
    {
        QFAIL(qPrintable(QStringLiteral("setFileTimes failed: %1").arg(setResult.error().message)));
    }

    const auto attributes = fc::win::getPathAttributes(path);
    if (!attributes)
    {
        QFAIL(qPrintable(QStringLiteral("getPathAttributes failed: %1").arg(attributes.error().message)));
    }
    QVERIFY(attributes->times.modified.has_value());
    // FILETIME has 100 ns ticks; QDateTime has ms. Allow 2 s slack.
    const qint64 difference =
        qAbs(attributes->times.modified->toMSecsSinceEpoch() - known.toMSecsSinceEpoch());
    QVERIFY2(difference <= 2000,
             qPrintable(QStringLiteral("modified mismatch: got %1 expected %2")
                            .arg(attributes->times.modified->toString(Qt::ISODateWithMs))
                            .arg(known.toString(Qt::ISODateWithMs))));

    forceRemove(path);
}

void FcwinTest::directoryBitPreserved()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString directory = QDir(temp.path()).filePath(QStringLiteral("subdir"));
    QVERIFY(QDir().mkpath(directory));

    // Attempting to clear DIRECTORY must not clear it (nor set files bits).
    auto setResult = fc::win::setFileAttributes(directory, 0, attrDirectory | attrReparsePoint);
    if (!setResult)
    {
        QFAIL(qPrintable(QStringLiteral("setFileAttributes on dir failed: %1").arg(setResult.error().message)));
    }

    const auto attributes = fc::win::getPathAttributes(directory);
    if (!attributes)
    {
        QFAIL(qPrintable(QStringLiteral("getPathAttributes failed: %1").arg(attributes.error().message)));
    }
    QVERIFY(attributes->attributes & attrDirectory);

    forceRemove(directory);
}

void FcwinTest::shortcutRoundtrip()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString target = createTempFile(temp.path(), QStringLiteral("target.txt"));
    QVERIFY(!target.isEmpty());
    const QString link = QDir(temp.path()).filePath(QStringLiteral("target.lnk"));

    auto createResult = fc::win::createShortcut(target, link);
    if (!createResult)
    {
        QFAIL(qPrintable(QStringLiteral("createShortcut failed: %1").arg(createResult.error().message)));
    }
    QVERIFY(QFileInfo::exists(link));

    auto resolveResult = fc::win::resolveShortcut(link);
    if (!resolveResult)
    {
        QFAIL(qPrintable(QStringLiteral("resolveShortcut failed: %1").arg(resolveResult.error().message)));
    }
    QVERIFY2(samePath(*resolveResult, target),
             qPrintable(QStringLiteral("resolved '%1' != target '%2'").arg(*resolveResult, target)));

    forceRemove(link);
    forceRemove(target);
}

void FcwinTest::shellIconsHighResolution()
{
    // Extension icons are extracted at master size (embedded PNG resources),
    // not upscaled from the 32px SHGFI icon.
    const QImage textIcon = fc::win::shellIconForExtension(QStringLiteral("txt"), false, 256);
    QVERIFY(!textIcon.isNull());
    QCOMPARE(textIcon.width(), 256);
    QCOMPARE(textIcon.height(), 256);

    const QImage folderIcon = fc::win::shellIconForExtension({}, true, 256);
    QVERIFY(!folderIcon.isNull());
    QCOMPARE(folderIcon.width(), 256);

    // A real DLL yields its embedded application icon at master size.
    const QString kernel32 =
        QDir(qEnvironmentVariable("WINDIR", QStringLiteral("C:\\Windows"))).filePath(
            QStringLiteral("System32/kernel32.dll"));
    if (QFileInfo::exists(kernel32))
    {
        const QImage dllIcon = fc::win::shellIconForPath(kernel32, 256);
        QVERIFY(!dllIcon.isNull());
        QCOMPARE(dllIcon.width(), 256);
    }
}

void FcwinTest::shellIconForShortcutTarget()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString target = createTempFile(temp.path(), QStringLiteral("target.txt"));
    QVERIFY(!target.isEmpty());
    const QString link = QDir(temp.path()).filePath(QStringLiteral("target.lnk"));
    QVERIFY(fc::win::createShortcut(target, link).has_value());

    const QImage icon = fc::win::shellIconForPath(link, 256);
    QVERIFY(!icon.isNull());

    forceRemove(link);
    forceRemove(target);
}

void FcwinTest::transientErrors()
{
    QVERIFY(fc::win::isTransientError(21)); // ERROR_NOT_READY
    QVERIFY(fc::win::isTransientError(32)); // ERROR_SHARING_VIOLATION
    QVERIFY(fc::win::isTransientError(33)); // ERROR_LOCK_VIOLATION
    QVERIFY(fc::win::isTransientError(53)); // ERROR_BAD_NETPATH
    QVERIFY(fc::win::isTransientError(1167)); // ERROR_DEVICE_NOT_CONNECTED
    QVERIFY(!fc::win::isTransientError(5)); // ERROR_ACCESS_DENIED
    QVERIFY(!fc::win::isTransientError(112)); // ERROR_DISK_FULL
    QVERIFY(!fc::win::isTransientError(1223)); // ERROR_CANCELLED
}

void FcwinTest::recycleBinList()
{
    const auto items = fc::win::listRecycleBinItems();
    if (!items)
    {
        QFAIL(qPrintable(QStringLiteral("listRecycleBinItems failed: %1").arg(items.error().message)));
    }
    // The bin may legitimately be empty; success is that listing works.
    QVERIFY(items.has_value());
}

void FcwinTest::recycleRestore()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = createTempFile(temp.path(), QStringLiteral("restore-me.txt"));
    QVERIFY(!path.isEmpty());

    auto recycleResult = fc::win::recyclePaths({path});
    if (!recycleResult)
    {
        QSKIP(qPrintable(QStringLiteral("recyclePaths unavailable in this session: %1").arg(recycleResult.error().message)));
    }
    QVERIFY(!QFileInfo::exists(path));

    const auto items = fc::win::listRecycleBinItems();
    if (!items)
    {
        QFAIL(qPrintable(QStringLiteral("listRecycleBinItems failed: %1").arg(items.error().message)));
    }

    QString parsingName;
    for (const fc::win::RecycledItem& item : *items)
    {
        if (samePath(item.originalPath, path))
        {
            parsingName = item.parsingName;
            break;
        }
    }
    if (parsingName.isEmpty())
    {
        QStringList seen;
        for (const fc::win::RecycledItem& item : *items)
        {
            seen.append(item.originalPath);
        }
        QFAIL(qPrintable(QStringLiteral("recycled item not found by originalPath '%1'; bin contains: %2")
                             .arg(path, seen.join(QStringLiteral(", ")))));
    }

    auto restoreResult = fc::win::restoreRecycledItems({parsingName});
    if (!restoreResult)
    {
        QFAIL(qPrintable(QStringLiteral("restoreRecycledItems failed: %1").arg(restoreResult.error().message)));
    }
    QVERIFY(QFileInfo::exists(path));

    forceRemove(path);
}

void FcwinTest::fileClipboardRoundtrip()
{
    QClipboard* clipboard = QGuiApplication::clipboard();
    if (clipboard == nullptr)
    {
        QSKIP("no clipboard in this session");
    }
    // Preserve the user's clipboard content across the test.
    const QMimeData* savedData = clipboard->mimeData();
    const QList<QUrl> savedUrls = savedData != nullptr && savedData->hasUrls() ? savedData->urls() : QList<QUrl>();
    const QString savedText = savedData != nullptr ? savedData->text() : QString();

    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = createTempFile(temp.path(), QStringLiteral("clipboard-me.txt"));
    QVERIFY(!path.isEmpty());

    QVERIFY(fc::win::setFileClipboardData({path}, true));
    QVERIFY(fc::win::clipboardPreferredEffectIsMove());

    const QMimeData* mimeData = clipboard->mimeData();
    QVERIFY(mimeData != nullptr && mimeData->hasUrls());
    bool found = false;
    for (const QUrl& url : mimeData->urls())
    {
        if (url.isLocalFile() && samePath(url.toLocalFile(), path))
        {
            found = true;
        }
    }
    QVERIFY(found);

    QVERIFY(fc::win::setFileClipboardData({path}, false));
    QVERIFY(!fc::win::clipboardPreferredEffectIsMove());

    if (!savedUrls.isEmpty())
    {
        auto* restored = new QMimeData();
        restored->setUrls(savedUrls);
        clipboard->setMimeData(restored);
    }
    else if (!savedText.isEmpty())
    {
        clipboard->setText(savedText);
    }
    else
    {
        clipboard->clear();
    }
}

namespace {

QString systemDllPath(const QString& name)
{
    std::array<wchar_t, MAX_PATH> buffer{};
    const UINT length = GetSystemDirectoryW(buffer.data(), static_cast<UINT>(buffer.size()));
    if (length == 0 || length >= buffer.size())
    {
        return {};
    }
    return QDir(QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(length))).filePath(name);
}

} // namespace

void FcwinTest::peInspectorSystemDll()
{
    const QString path = systemDllPath(QStringLiteral("kernel32.dll"));
    QVERIFY(!path.isEmpty() && QFileInfo::exists(path));
    const auto inspected = fc::win::inspectPeFile(path);
    QVERIFY(inspected.has_value());
    QVERIFY(inspected->isPe);
    QVERIFY(!inspected->sections.isEmpty());
    QVERIFY(!inspected->imports.isEmpty());
    QVERIFY(inspected->dosHeader.present);
    QVERIFY(inspected->dosHeader.peOffset > 0);
    QVERIFY(inspected->fileHeader.present);
    QCOMPARE(inspected->fileHeader.numberOfSections,
             static_cast<quint16>(inspected->sections.size()));
    QVERIFY(inspected->optionalHeader.present);
    QCOMPARE(inspected->optionalHeader.magic, static_cast<quint16>(0x20B));
    QVERIFY(!inspected->dataDirectories.isEmpty());
    QVERIFY(inspected->dataDirectories.size() >= 2);
    QCOMPARE(inspected->dataDirectories.size(), inspected->optionalHeader.dataDirectories.size());
    QVERIFY(inspected->dataDirectories.at(1).rva != 0);
    QVERIFY(inspected->versionInfo.present);
    QVERIFY(!inspected->versionInfo.strings.isEmpty());
    QVERIFY(!inspected->exportName.isEmpty());
}

void FcwinTest::signatureVerificationSystemDll()
{
    const QString path = systemDllPath(QStringLiteral("kernel32.dll"));
    QVERIFY(!path.isEmpty() && QFileInfo::exists(path));
    const fc::win::SignatureInfo signature = fc::win::verifyFileSignature(path);
    QVERIFY(signature.hasSignature);
    // A Microsoft-signed system DLL must validate (or at worst chain to an
    // untrusted root on a stripped-down test machine).
    QVERIFY(signature.status == fc::win::SignatureStatus::Valid
            || signature.status == fc::win::SignatureStatus::UntrustedRoot);
}

void FcwinTest::fileSecurityInfoTempFile()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = createTempFile(temp.path(), QStringLiteral("secured.txt"));
    QVERIFY(!path.isEmpty());

    const QString linkPath = QDir(temp.path()).filePath(QStringLiteral("secured-hardlink.txt"));
    const std::wstring linkWide = QDir::toNativeSeparators(linkPath).toStdWString();
    const std::wstring targetWide = QDir::toNativeSeparators(path).toStdWString();
    QVERIFY2(CreateHardLinkW(linkWide.c_str(), targetWide.c_str(), nullptr) != 0,
             qPrintable(QStringLiteral("CreateHardLinkW failed with Win32 error %1").arg(GetLastError())));

    const auto secured = fc::win::fileSecurityInfo(path);
    QVERIFY(secured.has_value());
    QVERIFY(!secured->owner.isEmpty());
    QVERIFY(secured->hardLinkCount >= 2);

    // fsutil enumeration must surface the second name but not the queried
    // path itself.
    bool foundLinkPath = false;
    bool foundOriginalPath = false;
    for (const QString& hardLinkPath : secured->hardLinkPaths)
    {
        foundLinkPath = foundLinkPath || samePath(hardLinkPath, linkPath);
        foundOriginalPath = foundOriginalPath || samePath(hardLinkPath, path);
    }
    QVERIFY2(foundLinkPath,
             qPrintable(QStringLiteral("hardLinkPaths [%1] does not contain link '%2'")
                             .arg(secured->hardLinkPaths.join(QStringLiteral(", ")), linkPath)));
    QVERIFY(!foundOriginalPath);

    // SACL fields must exist; their values depend on the default descriptor
    // and on whether this process holds SeSecurityPrivilege, so only the
    // types/shape are asserted here.
    const bool saclPresent = secured->saclPresent;
    const bool saclProtected = secured->saclProtected;
    const qsizetype saclCount = secured->sacl.size();
    QVERIFY(saclCount >= 0);
    (void)saclPresent;
    (void)saclProtected;

    forceRemove(linkPath);
    forceRemove(path);
}

void FcwinTest::registryProviderRoundtrip()
{
    const QString unique = QStringLiteral("FcRegProvTest_%1").arg(QRandomGenerator::global()->generate());
    const std::wstring subKey = L"Software\\" + unique.toStdWString() + L"\\Values";
    HKEY key = nullptr;
    QCOMPARE(RegCreateKeyExW(HKEY_CURRENT_USER, subKey.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                             KEY_SET_VALUE, nullptr, &key, nullptr),
             ERROR_SUCCESS);
    const wchar_t text[] = L"provider-value";
    QCOMPARE(RegSetValueExW(key, L"TextValue", 0, REG_SZ, reinterpret_cast<const BYTE*>(text),
                            static_cast<DWORD>(sizeof(text))),
             ERROR_SUCCESS);
    const DWORD number = 4242;
    QCOMPARE(RegSetValueExW(key, L"NumValue", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&number),
                            static_cast<DWORD>(sizeof(number))),
             ERROR_SUCCESS);
    RegCloseKey(key);

    const auto cleanup = [&unique] {
        const std::wstring root = L"Software\\" + unique.toStdWString();
        RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());
    };

    auto provider = fc::win::createRegistryProvider(QStringLiteral("registry://HKCU"));
    QVERIFY(provider != nullptr);
    const QString keyPath = QStringLiteral("/Software/%1/Values").arg(unique);
    const auto listed = provider->listDirectory(keyPath);
    QVERIFY(listed.has_value());
    bool sawText = false;
    bool sawNumber = false;
    for (const fc::win::VfsEntryInfo& entry : *listed)
    {
        sawText = sawText || entry.name == QStringLiteral("TextValue");
        sawNumber = sawNumber || entry.name == QStringLiteral("NumValue");
    }
    QVERIFY(sawText && sawNumber);

    const auto textData = provider->readFile(keyPath + QStringLiteral("/TextValue"));
    QVERIFY(textData.has_value());
    QCOMPARE(QString::fromUtf8(*textData), QStringLiteral("provider-value"));
    const auto numberData = provider->readFile(keyPath + QStringLiteral("/NumValue"));
    QVERIFY(numberData.has_value());
    QCOMPARE(QString::fromUtf8(*numberData), QStringLiteral("4242"));

    // Write support: a new value is created as REG_BINARY with the raw
    // bytes, and new subkeys can be created (HKCU only; see provider).
    QVERIFY(provider->writeFile(keyPath + QStringLiteral("/Other"), QByteArrayLiteral("x")).has_value());
    const auto otherData = provider->readFile(keyPath + QStringLiteral("/Other"));
    QVERIFY(otherData.has_value());
    QCOMPARE(*otherData, QByteArrayLiteral("x"));
    QVERIFY(provider->makeDirectory(keyPath + QStringLiteral("/Sub")).has_value());
    cleanup();
}

void FcwinTest::registryHklmWriteRefused()
{
    // HKLM is a system hive: every mutating RegistryProvider operation must
    // be refused with an explicit error before touching the registry, even
    // for a process running elevated. The refusal happens in the provider,
    // so these calls are safe to make from an unprivileged test process.
    fc::win::RegistryProvider provider(QStringLiteral("registry://HKLM"));
    QVERIFY(provider.hiveKind() == fc::win::RegistryHiveKind::LocalMachine);

    const QString unique = QStringLiteral("Software/FileCommanderRegistryRefusedTest_%1")
                               .arg(QRandomGenerator::global()->generate());
    // Best-effort cleanup in case a regression ever lets a write through.
    const auto cleanup = [&unique] {
        RegDeleteTreeW(HKEY_LOCAL_MACHINE, unique.toStdWString().c_str());
    };

    const auto written = provider.writeFile(u'/' + unique + QStringLiteral("/Value"),
                                            QByteArrayLiteral("must not land"));
    QVERIFY(!written.has_value());
    QVERIFY2(written.error().contains(QStringLiteral("refused"), Qt::CaseInsensitive),
             qPrintable(written.error()));

    const auto created = provider.makeDirectory(u'/' + unique);
    QVERIFY(!created.has_value());
    QVERIFY2(created.error().contains(QStringLiteral("refused"), Qt::CaseInsensitive),
             qPrintable(created.error()));

    const auto removed = provider.removePath(u'/' + unique, true);
    QVERIFY(!removed.has_value());
    QVERIFY2(removed.error().contains(QStringLiteral("refused"), Qt::CaseInsensitive),
             qPrintable(removed.error()));

    cleanup();
}

void FcwinTest::deletePathDoesNotFollowJunction()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString target = temp.path() + QStringLiteral("/jtarget");
    const QString parent = temp.path() + QStringLiteral("/jparent");
    QVERIFY(QDir().mkpath(target));
    QVERIFY(QDir().mkpath(parent));
    const QString sentinel = createTempFile(target, QStringLiteral("sentinel.txt"));
    QVERIFY(!sentinel.isEmpty());
    QVERIFY(!createTempFile(parent, QStringLiteral("own.txt")).isEmpty());

    const QString junction = parent + QStringLiteral("/link");
    // mklink /J creates a junction without SeCreateSymbolicLinkPrivilege,
    // but some sessions still refuse; that is an environment limitation,
    // not a deletePath failure, so skip instead of failing.
    if (QProcess::execute(QStringLiteral("cmd"),
                          {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                           QDir::toNativeSeparators(junction), QDir::toNativeSeparators(target)}) != 0)
    {
        QSKIP("cannot create a junction in this session (mklink /J failed)");
    }
    const auto junctionAttrs = fc::win::getPathAttributes(junction);
    QVERIFY(junctionAttrs.has_value());
    QVERIFY(junctionAttrs->attributes & attrReparsePoint);

    const auto result = fc::win::deletePath(parent, [](std::uint64_t, std::uint64_t) { return true; });
    if (!result)
    {
        QFAIL(qPrintable(QStringLiteral("deletePath(parent) failed: %1").arg(result.error().message)));
    }
    QVERIFY(!QFileInfo::exists(parent));

    // The junction itself is gone with the parent, but its target tree and
    // the sentinel inside it must be untouched.
    QFile sentinelFile(sentinel);
    QVERIFY(sentinelFile.open(QIODevice::ReadOnly));
    QCOMPARE(sentinelFile.readAll(), QByteArrayLiteral("fcwin test"));

    forceRemove(sentinel);
    forceRemove(target);
}

void FcwinTest::iconLibraryFormats()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::blue);

    const QString pngPath = temp.path() + QStringLiteral("/icon.png");
    QVERIFY(image.save(pngPath, "PNG"));
    QVERIFY(fc::win::isIconLibraryFile(pngPath));
    QCOMPARE(fc::win::iconLibraryCount(pngPath), 1);
    QVERIFY(!fc::win::loadLibraryIcon(pngPath, 0).isNull());

    const QString icoPath = temp.path() + QStringLiteral("/icon.ico");
    QVERIFY(image.save(icoPath, "ICO"));
    QVERIFY(fc::win::isIconLibraryFile(icoPath));
    QVERIFY(fc::win::iconLibraryCount(icoPath) >= 1);
    QVERIFY(!fc::win::loadLibraryIcon(icoPath, 0, 32).isNull());

    const QString jpgPath = temp.path() + QStringLiteral("/photo.jpg");
    QVERIFY(image.save(jpgPath, "JPG"));
    QVERIFY(fc::win::isIconLibraryFile(jpgPath));
    QCOMPARE(fc::win::iconLibraryCount(jpgPath), 1);
    QVERIFY(!fc::win::loadLibraryIcon(jpgPath, 0).isNull());

    // PE resource libraries: user32.dll ships RT_GROUP_ICON resources on
    // every Windows system (modern shell32.dll famously ships none).
    const QString user32 = systemDllPath(QStringLiteral("user32.dll"));
    QVERIFY(!user32.isEmpty() && QFileInfo::exists(user32));
    QVERIFY(fc::win::isIconLibraryFile(user32));
    QVERIFY(fc::win::iconLibraryCount(user32) > 0);
    QVERIFY(!fc::win::loadLibraryIcon(user32, 0, 32).isNull());
    QVERIFY(fc::win::loadLibraryIcon(user32, 999999, 32).isNull());

    // Synthetic classic NE .icl: MZ header pointing at an NE header whose
    // resource table (shift 2 = 4-byte units) holds one RT_GROUP_ICON
    // referencing one 8x8 24bpp RT_ICON. Guards the 16-bit library path
    // used by downloaded icon packs without depending on external files.
    {
        const qsizetype neOffset = 0x80;
        const qsizetype rsrcOffset = neOffset + 0x40;
        const qsizetype groupOffset = 0xF0;
        const qsizetype iconOffset = 0x104;
        const qsizetype iconSize = 264; // DIB 40 + XOR 24*8 + AND 4*8
        QByteArray icl(static_cast<qsizetype>(iconOffset + iconSize), '\0');
        const auto put16 = [&icl](qsizetype at, std::uint16_t value) {
            icl[at] = static_cast<char>(value & 0xFF);
            icl[at + 1] = static_cast<char>((value >> 8) & 0xFF);
        };
        const auto put32 = [&icl](qsizetype at, std::uint32_t value) {
            for (int i = 0; i < 4; ++i)
            {
                icl[at + i] = static_cast<char>((value >> (8 * i)) & 0xFF);
            }
        };
        icl[0] = 'M';
        icl[1] = 'Z';
        put32(0x3C, static_cast<std::uint32_t>(neOffset));
        icl[neOffset] = 'N';
        icl[neOffset + 1] = 'E';
        put16(neOffset + 0x24, 0x40); // ne_rsrctab
        put16(neOffset + 0x26, 0x6D); // ne_restab: 0x40 + 45-byte table
        qsizetype pos = rsrcOffset;
        put16(pos, 2); // alignment shift: 4-byte units
        pos += 2;
        put16(pos, 0x800E); // RT_GROUP_ICON
        put16(pos + 2, 1); // one group
        pos += 8;
        put16(pos, static_cast<std::uint16_t>(groupOffset / 4));
        put16(pos + 2, 5); // 20 bytes rounded to 4-byte units
        put16(pos + 4, 0x1C30);
        put16(pos + 6, 0x8001); // group id 1
        pos += 12;
        put16(pos, 0x8003); // RT_ICON
        put16(pos + 2, 1);
        pos += 8;
        put16(pos, static_cast<std::uint16_t>(iconOffset / 4));
        put16(pos + 2, static_cast<std::uint16_t>(iconSize / 4));
        put16(pos + 4, 0x1C30);
        put16(pos + 6, 0x8001); // icon id 1
        pos += 12;
        put16(pos, 0); // end of types
        // Group data: header + one 14-byte entry (8x8, 24bpp, icon id 1).
        put16(groupOffset, 0);
        put16(groupOffset + 2, 1);
        put16(groupOffset + 4, 1);
        icl[groupOffset + 6] = 8;
        icl[groupOffset + 7] = 8;
        // Entry fields at +6: width,height,color,reserved,planes,bits,size,id.
        put16(groupOffset + 6 + 4, 1);
        put16(groupOffset + 6 + 6, 24);
        put32(groupOffset + 6 + 8, static_cast<std::uint32_t>(iconSize));
        put16(groupOffset + 6 + 12, 1);
        // Icon DIB: BITMAPINFOHEADER, 8x16 (doubled height), 24bpp, blue XOR.
        put32(iconOffset, 40);
        put32(iconOffset + 4, 8);
        put32(iconOffset + 8, 16);
        put16(iconOffset + 12, 1);
        put16(iconOffset + 14, 24);
        for (qsizetype i = iconOffset + 40; i < iconOffset + 40 + 192; ++i)
        {
            icl[i] = '\0';
        }
        for (int pixel = 0; pixel < 64; ++pixel)
        {
            icl[iconOffset + 40 + pixel * 3] = static_cast<char>(0xFF); // blue channel
        }
        const QString iclPath = temp.path() + QStringLiteral("/synthetic.icl");
        QFile iclFile(iclPath);
        QVERIFY(iclFile.open(QIODevice::WriteOnly));
        QCOMPARE(iclFile.write(icl), static_cast<qint64>(icl.size()));
        iclFile.close();

        QVERIFY(fc::win::isIconLibraryFile(iclPath));
        QCOMPARE(fc::win::iconLibraryCount(iclPath), 1);
        const QIcon neIcon = fc::win::loadLibraryIcon(iclPath, 0, 32);
        QVERIFY(!neIcon.isNull());
        QCOMPARE(neIcon.pixmap(32, 32).size(), QSize(8, 8));
        QVERIFY(fc::win::loadLibraryIcon(iclPath, 5, 32).isNull());
    }

    // Optional real-world check: FC_TEST_ICL=/path/to/pack.icl
    const QString envPath = QProcessEnvironment::systemEnvironment().value(QStringLiteral("FC_TEST_ICL"));
    if (!envPath.isEmpty())
    {
        const QString realIcl = envPath;
        QVERIFY(fc::win::isIconLibraryFile(realIcl));
        QVERIFY(fc::win::iconLibraryCount(realIcl) > 0);
        QVERIFY(!fc::win::loadLibraryIcon(realIcl, 0, 32).isNull());
    }

    QVERIFY(!fc::win::isIconLibraryFile(QStringLiteral("notes.txt")));
    QCOMPARE(fc::win::iconLibraryCount(temp.path() + QStringLiteral("/missing.png")), 0);
}

void FcwinTest::directoryWatcherReportsChanges()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString subDir = temp.path() + QStringLiteral("/sub");
    QVERIFY(QDir().mkpath(subDir));

    fc::win::DirectoryChangeWatcher watcher;
    QVERIFY(!watcher.startWatching(temp.path() + QStringLiteral("/missing")));
    QVERIFY(watcher.startWatching(temp.path()));
    QVERIFY(watcher.isWatching());
    QVERIFY(samePath(watcher.watchedPath(), temp.path()));

    QSignalSpy spy(&watcher, &fc::win::DirectoryChangeWatcher::changesDetected);
    QVERIFY(spy.isValid());

    const QString created = createTempFile(subDir, QStringLiteral("created.txt"));
    QVERIFY(!created.isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 10000);

    watcher.stopWatching();
    QVERIFY(!watcher.isWatching());
}

void FcwinTest::jumpListUpdateIsSafe()
{
    // No taskbar is guaranteed in the test session, so only the contract
    // matters here: setting the AUMID and publishing folders (including
    // nonexistent ones, which are filtered) must not crash or hang. The
    // empty-list call additionally exercises publishing the jump-list
    // tasks ("Open FileCommander" / "New Window") without a category.
    // Return values are not asserted (no taskbar may be present).
    fc::win::setExplicitAppUserModelId();
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const bool published = fc::win::updateJumpList(
        {temp.path(), temp.path() + QStringLiteral("/missing"), temp.path()});
    (void)published;
    const bool cleared = fc::win::updateJumpList({});
    (void)cleared;
    const bool republished = fc::win::updateJumpList({temp.path()});
    (void)republished;
}

void FcwinTest::wdxHostLoadsStubPlugin()
{
    const QString stubPath =
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("wdx_stub.dll"));

    // A missing DLL must fail cleanly with an error, and an unloaded host
    // must report no fields and no values.
    fc::win::WdxPluginHost missingHost;
    QString error;
    const QString missingPath =
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("wdx_stub_missing.dll"));
    QVERIFY(!missingHost.load(missingPath, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!missingHost.isLoaded());
    QVERIFY(missingHost.supportedFields().isEmpty());
    QVERIFY(!missingHost.valueForFile(stubPath, 0).has_value());

    QVERIFY2(QFileInfo::exists(stubPath),
             qPrintable(QStringLiteral("wdx stub plugin not found at '%1'").arg(stubPath)));

    fc::win::WdxPluginHost host;
    QVERIFY2(host.load(stubPath, &error), qPrintable(error));
    QVERIFY(host.isLoaded());
    QVERIFY(host.usesWideApi());

    const QList<fc::win::WdxField> fields = host.supportedFields();
    QCOMPARE(fields.size(), static_cast<qsizetype>(2));
    QCOMPARE(fields.at(0).name, QStringLiteral("Author"));
    QCOMPARE(fields.at(0).units, QStringLiteral(""));
    QCOMPARE(fields.at(0).type, fc::win::ft_string);
    QCOMPARE(fields.at(1).name, QStringLiteral("Size"));
    QCOMPARE(fields.at(1).units, QStringLiteral("bytes"));
    QCOMPARE(fields.at(1).type, fc::win::ft_numeric_64);

    // The stub exports no ContentGetDetectString, so the empty detect
    // string must match every file.
    QVERIFY(host.detectString().isEmpty());
    QVERIFY(host.matchesFile(stubPath));

    const auto author = host.valueForFile(stubPath, 0);
    if (!author)
    {
        QFAIL(qPrintable(QStringLiteral("valueForFile(field 0) failed: %1").arg(author.error())));
    }
    QCOMPARE(author->typeId(), static_cast<int>(QMetaType::QString));
    QCOMPARE(author->toString(), QStringLiteral("Stub Author"));

    const auto size = host.valueForFile(stubPath, 1);
    if (!size)
    {
        QFAIL(qPrintable(QStringLiteral("valueForFile(field 1) failed: %1").arg(size.error())));
    }
    QCOMPARE(size->typeId(), static_cast<int>(QMetaType::LongLong));
    QCOMPARE(size->toLongLong(), 4242LL);

    // The stub reports FT_NOSUCHFIELD for unknown indices.
    QVERIFY(!host.valueForFile(stubPath, 99).has_value());
}

void FcwinTest::pluginstInfSelectsHostPluginFile()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString stubPath =
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("wdx_stub.dll"));
    QVERIFY2(QFileInfo::exists(stubPath),
             qPrintable(QStringLiteral("wdx stub plugin not found at '%1'").arg(stubPath)));

    const QString manifestPath = QDir(temp.path()).filePath(QStringLiteral("pluginst.inf"));
    {
        QFile manifest(manifestPath);
        QVERIFY(manifest.open(QIODevice::WriteOnly | QIODevice::Truncate));
        manifest.write("[plugininstall]\n"
                       "description=Test plugin\n"
                       "type=wlx\n"
                       "file=Sample.wlx\n"
                       "file64=Sample.wlx64\n"
                       "version=1.0\n");
    }

    const auto inf = fc::win::readPluginstInf(temp.path());
    QVERIFY2(inf.has_value(), qPrintable(inf.error()));
    QCOMPARE(inf->file, QStringLiteral("Sample.wlx"));
    QCOMPARE(inf->file64, QStringLiteral("Sample.wlx64"));
    QVERIFY(inf->file32.isEmpty());

    const QString pluginPath = QDir(temp.path()).filePath(QStringLiteral("Sample.wlx"));
    const QString plugin64Path = QDir(temp.path()).filePath(QStringLiteral("Sample.wlx64"));
    QVERIFY(QFile::copy(stubPath, pluginPath));
    QVERIFY(QFile::copy(stubPath, plugin64Path));

    QString error;
    const auto chosen = fc::win::chosenPluginFile(*inf, temp.path(), &error);
    QVERIFY2(chosen.has_value(), qPrintable(error));
    QVERIFY(samePath(*chosen, plugin64Path));

    // A DLL whose bitness already matches the process is returned unchanged.
    QVERIFY(samePath(fc::win::pluginFileForHost(plugin64Path, &error), plugin64Path));

    // A manifest naming a missing file fails with a human-readable error
    // instead of silently picking something else.
    fc::win::PluginstInf missing;
    missing.file = QStringLiteral("Missing.wlx");
    QString missingError;
    QVERIFY(!fc::win::chosenPluginFile(missing, temp.path(), &missingError).has_value());
    QVERIFY(!missingError.isEmpty());
}

void FcwinTest::masterPasswordStoreRoundtrip()
{
    // Explicit vault path inside a temp dir (constructor with a path, see
    // MasterPasswordStore.h): the test never touches the default
    // <exe>/config/vault.dat. The config/ subdirectory does not exist yet,
    // which also exercises persistLocked()'s directory creation.
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString vaultPath = temp.path() + QStringLiteral("/config/vault.dat");
    const QString password = QStringLiteral("test-master-password");

    fc::win::MasterPasswordStore store(vaultPath);
    QCOMPARE(store.vaultPath(), vaultPath);
    QVERIFY(!store.isUnlocked());

    // Locked store: every entry operation is an explicit error, and an
    // empty master password never opens (nor creates) a vault.
    QVERIFY(!store.getEntry(QStringLiteral("id")).has_value());
    QVERIFY(!store.setEntry(QStringLiteral("id"), QStringLiteral("secret")).has_value());
    QVERIFY(!store.removeEntry(QStringLiteral("id")).has_value());
    QVERIFY(!store.unlock(QStringLiteral()));
    QVERIFY(!store.isUnlocked());
    QVERIFY(!store.lastError().isEmpty());
    QVERIFY(!QFileInfo::exists(vaultPath));

    // First unlock creates the vault file under this password.
    QVERIFY2(store.unlock(password), qPrintable(store.lastError()));
    QVERIFY(store.isUnlocked());
    QVERIFY(QFileInfo::exists(vaultPath));

    QVERIFY(store.setEntry(QStringLiteral("ftp://example.com"), QStringLiteral("s3cret-value")).has_value());
    QVERIFY(store.setEntry(QStringLiteral("empty-secret"), QString()).has_value());
    QVERIFY(!store.setEntry(QString(), QStringLiteral("x")).has_value()); // empty id

    const auto secret = store.getEntry(QStringLiteral("ftp://example.com"));
    QVERIFY(secret.has_value());
    QCOMPARE(*secret, QStringLiteral("s3cret-value"));
    const auto emptySecret = store.getEntry(QStringLiteral("empty-secret"));
    QVERIFY(emptySecret.has_value());
    QVERIFY(emptySecret->isEmpty());
    QVERIFY(!store.getEntry(QStringLiteral("missing")).has_value());

    // Neither the secret nor the master password may appear in the vault
    // file in plaintext (AES-256-GCM ciphertext only).
    QFile vaultFile(vaultPath);
    QVERIFY(vaultFile.open(QIODevice::ReadOnly));
    const QByteArray vaultBytes = vaultFile.readAll();
    vaultFile.close();
    QVERIFY(!vaultBytes.contains("s3cret-value"));
    QVERIFY(!vaultBytes.contains(password.toUtf8()));

    // Overwrite and remove round-trip through the persisted file.
    QVERIFY(store.setEntry(QStringLiteral("ftp://example.com"), QStringLiteral("rotated-value")).has_value());
    QCOMPARE(*store.getEntry(QStringLiteral("ftp://example.com")), QStringLiteral("rotated-value"));
    QVERIFY(!store.removeEntry(QStringLiteral("missing")).has_value());
    QVERIFY(store.removeEntry(QStringLiteral("empty-secret")).has_value());
    QVERIFY(!store.getEntry(QStringLiteral("empty-secret")).has_value());

    // lock() wipes the key/entries: operations fail as locked again and
    // lastError() is cleared (documented lock() behaviour).
    store.lock();
    QVERIFY(!store.isUnlocked());
    QVERIFY(store.lastError().isEmpty());
    QVERIFY(!store.getEntry(QStringLiteral("ftp://example.com")).has_value());
    QVERIFY(!store.setEntry(QStringLiteral("id"), QStringLiteral("secret")).has_value());

    // A wrong password must not open the existing vault, and must leave
    // the store locked with an explanation.
    fc::win::MasterPasswordStore wrongStore(vaultPath);
    QVERIFY(!wrongStore.unlock(QStringLiteral("not-the-password")));
    QVERIFY(!wrongStore.isUnlocked());
    QVERIFY(!wrongStore.lastError().isEmpty());
    QVERIFY(!wrongStore.getEntry(QStringLiteral("ftp://example.com")).has_value());

    // The correct password reopens a fresh instance and sees the values
    // persisted before lock() (removal included).
    fc::win::MasterPasswordStore reopened(vaultPath);
    QVERIFY2(reopened.unlock(password), qPrintable(reopened.lastError()));
    QVERIFY(reopened.isUnlocked());
    const auto persisted = reopened.getEntry(QStringLiteral("ftp://example.com"));
    QVERIFY(persisted.has_value());
    QCOMPARE(*persisted, QStringLiteral("rotated-value"));
    QVERIFY(!reopened.getEntry(QStringLiteral("empty-secret")).has_value());

    // changePassword() re-encrypts under a new password while unlocked:
    // the old password stops working, the new one opens the same entries.
    QVERIFY(reopened.changePassword(QStringLiteral("new-master-password")));
    QVERIFY(reopened.isUnlocked());
    QCOMPARE(*reopened.getEntry(QStringLiteral("ftp://example.com")), QStringLiteral("rotated-value"));
    reopened.lock();
    QVERIFY(!reopened.isUnlocked());
    QVERIFY(!reopened.changePassword(QStringLiteral("another-password"))); // locked
    fc::win::MasterPasswordStore oldPasswordStore(vaultPath);
    QVERIFY(!oldPasswordStore.unlock(password));
    fc::win::MasterPasswordStore newPasswordStore(vaultPath);
    QVERIFY2(newPasswordStore.unlock(QStringLiteral("new-master-password")), qPrintable(newPasswordStore.lastError()));
    QCOMPARE(*newPasswordStore.getEntry(QStringLiteral("ftp://example.com")), QStringLiteral("rotated-value"));
    newPasswordStore.lock();
}

void FcwinTest::vfsSchemeAndAuthorityParsing()
{
    // Public scheme contract of vfsSchemeOf()/isVfsPath(): local paths and
    // archive:// paths are not VFS schemes, known schemes are lowercased.
    QCOMPARE(fc::win::vfsSchemeOf(QStringLiteral("smb://server/share/dir")), QStringLiteral("smb"));
    QCOMPARE(fc::win::vfsSchemeOf(QStringLiteral("wsl://Ubuntu/home/user")), QStringLiteral("wsl"));
    QCOMPARE(fc::win::vfsSchemeOf(QStringLiteral("libraries://Pictures")), QStringLiteral("libraries"));
    QCOMPARE(fc::win::vfsSchemeOf(QStringLiteral("ftps://example.com:990/dir")), QStringLiteral("ftps"));
    QCOMPARE(fc::win::vfsSchemeOf(QStringLiteral("FTP://example.com/dir")), QStringLiteral("ftp"));
    QCOMPARE(fc::win::vfsSchemeOf(QStringLiteral("webdavs://example.com/dir")), QStringLiteral("webdavs"));
    QCOMPARE(fc::win::vfsSchemeOf(QStringLiteral("sftp://example.com/dir")), QStringLiteral("sftp"));
    QCOMPARE(fc::win::vfsSchemeOf(QStringLiteral("gopher://example.com/dir")), QString());
    QCOMPARE(fc::win::vfsSchemeOf(QStringLiteral("archive://C:/a.zip/inner")), QString());
    QCOMPARE(fc::win::vfsSchemeOf(QStringLiteral("C:/local/dir")), QString());
    QCOMPARE(fc::win::vfsSchemeOf(QStringLiteral("smb:/single-slash")), QString());
    QVERIFY(fc::win::isVfsPath(QStringLiteral("smb://server/share")));
    QVERIFY(fc::win::isVfsPath(QStringLiteral("wsl://Ubuntu")));
    QVERIFY(fc::win::isVfsPath(QStringLiteral("ftps://example.com")));
    QVERIFY(!fc::win::isVfsPath(QStringLiteral("C:/local/dir")));
    QVERIFY(!fc::win::isVfsPath(QStringLiteral("archive://C:/a.zip")));

    // splitVfsPath(): authority vs provider-relative remainder.
    const auto [smbAuthority, smbRemainder] =
        fc::win::splitVfsPath(QStringLiteral("smb://server/share/dir/file.txt"));
    QCOMPARE(smbAuthority, QStringLiteral("smb://server"));
    QCOMPARE(smbRemainder, QStringLiteral("/share/dir/file.txt"));
    const auto [wslAuthority, wslRemainder] = fc::win::splitVfsPath(QStringLiteral("wsl://Ubuntu/home/user"));
    QCOMPARE(wslAuthority, QStringLiteral("wsl://Ubuntu"));
    QCOMPARE(wslRemainder, QStringLiteral("/home/user"));
    const auto [ftpsAuthority, ftpsRemainder] = fc::win::splitVfsPath(QStringLiteral("ftps://example.com:990/dir"));
    QCOMPARE(ftpsAuthority, QStringLiteral("ftps://example.com:990"));
    QCOMPARE(ftpsRemainder, QStringLiteral("/dir"));
    const auto [bareAuthority, bareRemainder] = fc::win::splitVfsPath(QStringLiteral("libraries://Pictures"));
    QCOMPARE(bareAuthority, QStringLiteral("libraries://Pictures"));
    QCOMPARE(bareRemainder, QStringLiteral("/"));

    // SMB/WSL providers have no public pure path<->UNC converter (the
    // mapping helpers live in an anonymous namespace in the .cpp files);
    // the observable public contract is the authority parsing exposed via
    // server()/distro(). Construction performs no I/O.
    QCOMPARE(fc::win::SmbProvider(QStringLiteral("smb://server")).server(), QStringLiteral("server"));
    QCOMPARE(fc::win::SmbProvider(QStringLiteral("smb://user@server:445")).server(), QStringLiteral("server"));
    QCOMPARE(fc::win::SmbProvider(QStringLiteral("smb://[2001:db8::1]:445")).server(),
             QStringLiteral("[2001:db8::1]"));
    QCOMPARE(fc::win::SmbProvider(QStringLiteral("smb://")).server(), QString());
    QCOMPARE(fc::win::WslProvider(QStringLiteral("wsl://Ubuntu")).distro(), QStringLiteral("Ubuntu"));
    // Distribution names with spaces are taken verbatim (documented).
    QCOMPARE(fc::win::WslProvider(QStringLiteral("wsl://Ubuntu 24.04 LTS")).distro(),
             QStringLiteral("Ubuntu 24.04 LTS"));
    QCOMPARE(fc::win::WslProvider(QStringLiteral("wsl:///Ubuntu/home")).distro(), QStringLiteral("Ubuntu"));
    QCOMPARE(fc::win::WslProvider(QStringLiteral("wsl://")).distro(), QString());
}

void FcwinTest::serializedVfsProviderSerializesCalls()
{
    class GateProvider final : public fc::win::VfsProvider
    {
    public:
        std::atomic<int> active{0};
        std::atomic<int> maxActive{0};

        std::expected<std::vector<fc::win::VfsEntryInfo>, QString> listDirectory(const QString&) override
        {
            return std::vector<fc::win::VfsEntryInfo>{};
        }
        std::expected<QByteArray, QString> readFile(const QString&, std::uint64_t) override
        {
            enter();
            return QByteArrayLiteral("payload");
        }
        std::expected<void, QString> writeFile(const QString&, const QByteArray&) override
        {
            enter();
            return {};
        }
        std::expected<void, QString> makeDirectory(const QString&) override { return {}; }
        std::expected<void, QString> removePath(const QString&, bool) override { return {}; }
        std::expected<void, QString> renamePath(const QString&, const QString&) override { return {}; }

    private:
        void enter()
        {
            const int now = ++active;
            int previous = maxActive.load();
            while (now > previous && !maxActive.compare_exchange_weak(previous, now))
            {
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            --active;
        }
    };

    auto owned = std::make_unique<GateProvider>();
    GateProvider* raw = owned.get();
    auto serialized = fc::win::makeSerializedVfsProvider(std::move(owned));
    QVERIFY(serialized != nullptr);

    std::thread first([&serialized] { (void)serialized->readFile(QStringLiteral("/a"), 0); });
    std::thread second([&serialized] { (void)serialized->writeFile(QStringLiteral("/b"), QByteArrayLiteral("x")); });
    first.join();
    second.join();

    // Without the serializing wrapper both calls would overlap and this is 2.
    QCOMPARE(raw->maxActive.load(), 1);
}

void FcwinTest::vfsCredentialCacheClearing()
{
    // Only the in-memory cache is exercised here: storeCredential(),
    // readCredential() and eraseCredential() are never called, so the
    // user's Credential Manager vault is untouched. Unique authorities
    // keep this test independent from anything else cached in the process.
    const QString suffix = QString::number(QRandomGenerator::global()->generate());
    const QString first = QStringLiteral("fc-test://cred-a-%1").arg(suffix);
    const QString second = QStringLiteral("fc-test://cred-b-%1").arg(suffix);
    const QString missing = QStringLiteral("fc-test://cred-missing-%1").arg(suffix);

    // An authority that was never cached yields nothing.
    QVERIFY(!fc::win::cachedVfsCredentials(missing).has_value());

    const fc::win::VfsCredentials alpha{QStringLiteral("alice"), QStringLiteral("s3cret-a")};
    const fc::win::VfsCredentials beta{QStringLiteral("bob"), QStringLiteral("s3cret-b")};
    fc::win::cacheVfsCredentials(first, alpha);
    fc::win::cacheVfsCredentials(second, beta);

    const auto cachedFirst = fc::win::cachedVfsCredentials(first);
    QVERIFY(cachedFirst.has_value());
    QCOMPARE(cachedFirst->username, alpha.username);
    QCOMPARE(cachedFirst->password, alpha.password);
    const auto cachedSecond = fc::win::cachedVfsCredentials(second);
    QVERIFY(cachedSecond.has_value());
    QCOMPARE(cachedSecond->username, beta.username);
    QCOMPARE(cachedSecond->password, beta.password);

    // Clearing one authority removes only its own entry.
    fc::win::clearVfsCredentials(first);
    QVERIFY(!fc::win::cachedVfsCredentials(first).has_value());
    QVERIFY(fc::win::cachedVfsCredentials(second).has_value());

    // Clearing an absent authority is a harmless no-op.
    fc::win::clearVfsCredentials(missing);
    QVERIFY(fc::win::cachedVfsCredentials(second).has_value());

    // clearAllVfsCredentials() drops every cached authority.
    fc::win::cacheVfsCredentials(first, alpha);
    QVERIFY(fc::win::cachedVfsCredentials(first).has_value());
    fc::win::clearAllVfsCredentials();
    QVERIFY(!fc::win::cachedVfsCredentials(first).has_value());
    QVERIFY(!fc::win::cachedVfsCredentials(second).has_value());
    QVERIFY(!fc::win::cachedVfsCredentials(missing).has_value());
}

void FcwinTest::wipeFileRemovesOverwrittenFile()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = createTempFile(temp.path(), QStringLiteral("wipe-me.txt"));
    QVERIFY(!path.isEmpty());

    int progressCalls = 0;
    const auto result = fc::win::wipeFile(path, [&progressCalls](std::uint64_t, std::uint64_t) {
        ++progressCalls;
        return true;
    });
    if (!result)
    {
        QFAIL(qPrintable(QStringLiteral("wipeFile failed: %1").arg(result.error().message)));
    }
    QVERIFY(!QFileInfo::exists(path));
    QVERIFY(progressCalls >= 1);
}

void FcwinTest::deletePathClearsReadOnlyDirectory()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString directory = QDir(temp.path()).filePath(QStringLiteral("ro-dir"));
    QVERIFY(QDir().mkpath(directory));
    QVERIFY(!createTempFile(directory, QStringLiteral("nested.txt")).isEmpty());
    QVERIFY(fc::win::setFileAttributes(directory, attrReadOnly, 0).has_value());

    const auto result = fc::win::deletePath(directory, [](std::uint64_t, std::uint64_t) { return true; });
    if (!result)
    {
        QFAIL(qPrintable(QStringLiteral("deletePath(read-only directory) failed: %1").arg(result.error().message)));
    }
    QVERIFY(!QFileInfo::exists(directory));
}

QTEST_MAIN(FcwinTest)
#include "tst_fcwin.moc"
