#include "fccore/PathUtils.h"

#include <QTest>

class PathUtilsTest final : public QObject
{
    Q_OBJECT

private slots:
    void parentDirectory_data();
    void parentDirectory();
    void rootPathOf_data();
    void rootPathOf();
    void detectsRoots();
    void prefixesLongWin32Paths();
    void keepsUncPrefix();
    void joinsPaths();
};

void PathUtilsTest::parentDirectory_data()
{
    QTest::addColumn<QString>("path");
    QTest::addColumn<QString>("expected");

    QTest::newRow("drive root") << "C:/" << "C:/";
    QTest::newRow("drive child") << "C:/foo" << "C:/";
    QTest::newRow("nested") << "C:/foo/bar" << "C:/foo";
    QTest::newRow("trailing slash") << "C:/foo/bar/" << "C:/foo";
    QTest::newRow("native separators") << "C:\\foo\\bar" << "C:/foo";
    QTest::newRow("unc root") << "//server/share" << "//server/share";
    QTest::newRow("unc child") << "//server/share/dir" << "//server/share";
    QTest::newRow("relative") << "relative/name" << "relative";
    QTest::newRow("single name") << "name" << "";
}

void PathUtilsTest::rootPathOf_data()
{
    QTest::addColumn<QString>("path");
    QTest::addColumn<QString>("expected");

    QTest::newRow("drive child") << "C:/a/b" << "C:/";
    QTest::newRow("drive bare") << "C:" << "C:/";
    QTest::newRow("drive root") << "C:/" << "C:/";
    QTest::newRow("unc") << "//server/share/dir" << "//server/share";
    QTest::newRow("unc root") << "//server/share" << "//server/share";
    QTest::newRow("relative") << "a/b" << "/";
}

void PathUtilsTest::parentDirectory()
{
    QFETCH(QString, path);
    QFETCH(QString, expected);
    QCOMPARE(fc::parentDirectory(path), expected);
}

void PathUtilsTest::rootPathOf()
{
    QFETCH(QString, path);
    QFETCH(QString, expected);
    QCOMPARE(fc::rootPathOf(path), expected);
}

void PathUtilsTest::detectsRoots()
{
    QVERIFY(fc::isRootPath(QStringLiteral("C:/")));
    QVERIFY(fc::isRootPath(QStringLiteral("C:")));
    QVERIFY(!fc::isRootPath(QStringLiteral("C:/temp")));
    QVERIFY(fc::isRootPath(QStringLiteral("//server/share")));
    QVERIFY(!fc::isRootPath(QStringLiteral("//server/share/dir")));
}

void PathUtilsTest::prefixesLongWin32Paths()
{
    QCOMPARE(fc::toWin32Path(QStringLiteral("C:/temp/file.txt")), QStringLiteral("C:\\temp\\file.txt"));

    const QString longPath = QStringLiteral("C:/") + QString(300, u'a');
    QVERIFY(fc::toWin32Path(longPath).startsWith(QStringLiteral("\\\\?\\C:\\")));

    QCOMPARE(fc::toWin32Path(QStringLiteral("\\\\?\\C:\\x")), QStringLiteral("\\\\?\\C:\\x"));
}

void PathUtilsTest::keepsUncPrefix()
{
    QCOMPARE(fc::toWin32Path(QStringLiteral("//server/share/dir")), QStringLiteral("\\\\server\\share\\dir"));

    const QString longUnc = QStringLiteral("//server/share/") + QString(300, u'x');
    QVERIFY(fc::toWin32Path(longUnc).startsWith(QStringLiteral("\\\\?\\UNC\\server\\share\\")));
}

void PathUtilsTest::joinsPaths()
{
    QCOMPARE(fc::joinPath(QStringLiteral("C:/dir"), QStringLiteral("file")), QStringLiteral("C:/dir/file"));
    QCOMPARE(fc::joinPath(QStringLiteral("C:/dir/"), QStringLiteral("file")), QStringLiteral("C:/dir/file"));
    QCOMPARE(fc::joinPath(QString(), QStringLiteral("file")), QStringLiteral("file"));
}

QTEST_APPLESS_MAIN(PathUtilsTest)
#include "tst_pathutils.moc"
