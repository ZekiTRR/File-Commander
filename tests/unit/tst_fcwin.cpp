#include "fcwin/ClipboardFiles.h"
#include "fcwin/FileOps.h"
#include "fcwin/ShellIcons.h"
#include "fcwin/ShellShortcut.h"

#include <QClipboard>
#include <QDateTime>
#include <QGuiApplication>
#include <QMimeData>
#include <QTimeZone>
#include <QUrl>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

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

QTEST_MAIN(FcwinTest)
#include "tst_fcwin.moc"
