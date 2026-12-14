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
    void pathContainment_data();
    void pathContainment();
    void strictPathContainment();
    void redactsUrlPasswords();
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

void PathUtilsTest::pathContainment_data()
{
    QTest::addColumn<QString>("path");
    QTest::addColumn<QString>("directory");
    QTest::addColumn<bool>("expected");

    QTest::newRow("equal") << "C:/dir" << "C:/dir" << true;
    QTest::newRow("equal case") << "c:/DIR" << "C:/dir" << true;
    QTest::newRow("equal trailing slash") << "C:/dir/" << "C:/dir" << true;
    QTest::newRow("child") << "C:/dir/child" << "C:/dir" << true;
    QTest::newRow("deep child") << "C:/dir/a/b" << "C:/dir" << true;
    QTest::newRow("native separators") << "C:\\dir\\child" << "C:/dir" << true;
    QTest::newRow("parent is not inside child") << "C:/dir" << "C:/dir/child" << false;
    QTest::newRow("name prefix is not containment") << "C:/dir2" << "C:/dir" << false;
    QTest::newRow("other drive") << "D:/dir/child" << "C:/dir" << false;
    QTest::newRow("empty path") << "" << "C:/dir" << false;
    QTest::newRow("empty directory") << "C:/dir" << "" << false;
    QTest::newRow("url child") << "archive://x.zip!/a/b" << "archive://x.zip!/a" << true;
    QTest::newRow("url prefix is not containment") << "archive://x.zip!/ab" << "archive://x.zip!/a" << false;
    QTest::newRow("different url schemes") << "ftp://host/dir" << "C:/dir" << false;
}

void PathUtilsTest::pathContainment()
{
    QFETCH(QString, path);
    QFETCH(QString, directory);
    QFETCH(bool, expected);
    QCOMPARE(fc::isPathInsideOrEqual(path, directory), expected);
}

void PathUtilsTest::strictPathContainment()
{
    QVERIFY(!fc::isPathInside(QStringLiteral("C:/dir"), QStringLiteral("C:/dir")));
    QVERIFY(!fc::isPathInside(QStringLiteral("C:/dir/"), QStringLiteral("C:/dir")));
    QVERIFY(fc::isPathInside(QStringLiteral("C:/dir/child"), QStringLiteral("C:/dir")));
    QVERIFY(!fc::isPathInside(QStringLiteral("C:/dir2"), QStringLiteral("C:/dir")));
}

void PathUtilsTest::redactsUrlPasswords()
{
    QCOMPARE(fc::redactUrlPassword(QStringLiteral("ftp://user:secret@host:21/dir")),
             QStringLiteral("ftp://user@host:21/dir"));
    QCOMPARE(fc::redactUrlPassword(QStringLiteral("sftp://user@host/dir")), QStringLiteral("sftp://user@host/dir"));
    QCOMPARE(fc::redactUrlPassword(QStringLiteral("ftp://host:2121/dir")), QStringLiteral("ftp://host:2121/dir"));
    QCOMPARE(fc::redactUrlPassword(QStringLiteral("C:/local/path")), QStringLiteral("C:/local/path"));
    QCOMPARE(fc::redactUrlPassword(QStringLiteral("archive://C:/a.zip!/x")), QStringLiteral("archive://C:/a.zip!/x"));
}

QTEST_APPLESS_MAIN(PathUtilsTest)
#include "tst_pathutils.moc"
