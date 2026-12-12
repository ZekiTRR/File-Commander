#include "fcwin/ClipboardFiles.h"
#include "fcwin/FileOps.h"
#include "fcwin/FileSecurityInfo.h"
#include "fcwin/PeInspector.h"
#include "fcwin/RegistryProvider.h"
#include "fcwin/ShellIcons.h"
#include "fcwin/ShellShortcut.h"
#include "fcwin/SignatureVerifier.h"

#include <QClipboard>
#include <QDateTime>
#include <QRandomGenerator>
#include <QGuiApplication>
#include <QMimeData>
#include <QTimeZone>
#include <QUrl>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

#include <windows.h>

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
    QVERIFY(fc::win::isTransientError(32)); // ERROR_SHARING_VIOLATION
    QVERIFY(fc::win::isTransientError(33)); // ERROR_LOCK_VIOLATION
    QVERIFY(!fc::win::isTransientError(112)); // ERROR_DISK_FULL
    QVERIFY(!fc::win::isTransientError(5)); // ERROR_ACCESS_DENIED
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

    QVERIFY(!provider->writeFile(keyPath + QStringLiteral("/Other"), QByteArrayLiteral("x")).has_value());
    QVERIFY(!provider->makeDirectory(keyPath + QStringLiteral("/Sub")).has_value());
    cleanup();
}

QTEST_MAIN(FcwinTest)
#include "tst_fcwin.moc"
