#include "fcsearch/FileIndex.h"

#include "fccore/PathUtils.h"
#include "fcwin/UsnJournal.h"

#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {

bool writeTextFile(const QString& path, const QByteArray& content)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(content) == content.size();
}

} // namespace

class FcsearchTest final : public QObject
{
    Q_OBJECT

private slots:
    void trigramSubstringQueries();
    void usnUpdatePicksChanges();
};

void FcsearchTest::trigramSubstringQueries()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    QVERIFY(QDir().mkpath(root + QStringLiteral("/sub")));
    QVERIFY(writeTextFile(root + QStringLiteral("/alpha.txt"), "alpha"));
    QVERIFY(writeTextFile(root + QStringLiteral("/sub/beta.log"), "beta"));
    QVERIFY(writeTextFile(root + QStringLiteral("/alphabet.txt"), "alphabet"));

    fc::FileIndex index;
    QVERIFY(index.open(root));
    QSignalSpy rebuiltSpy(&index, &fc::FileIndex::rebuildFinished);
    QVERIFY(rebuiltSpy.isValid());
    index.rebuildAsync();
    QVERIFY(QTest::qWaitFor([&rebuiltSpy] { return !rebuiltSpy.isEmpty(); }, 15000));
    QCOMPARE(rebuiltSpy.first().at(1).toBool(), true);
    QCOMPARE(rebuiltSpy.first().at(0).toInt(), 3);

    const auto namesOf = [&index](const QString& term) {
        fc::FileIndexQuery query;
        query.nameContains = term;
        QStringList names;
        for (const fc::IndexedMatch& match : index.query(query))
        {
            names.append(QFileInfo(match.path).fileName());
        }
        return names;
    };

    // Mid-word substring (impossible for the old prefix tokenizer).
    QCOMPARE(namesOf(QStringLiteral("pha")), QStringList({QStringLiteral("alpha.txt"), QStringLiteral("alphabet.txt")}));
    QCOMPARE(namesOf(QStringLiteral("phab")), QStringList({QStringLiteral("alphabet.txt")}));
    // Substring spanning the directory boundary matches via path text.
    QCOMPARE(namesOf(QStringLiteral("sub/bet")), QStringList({QStringLiteral("beta.log")}));
    // Two-character terms keep working through the LIKE fallback.
    QCOMPARE(namesOf(QStringLiteral("al")), QStringList({QStringLiteral("alpha.txt"), QStringLiteral("alphabet.txt")}));
    // No match stays empty.
    QVERIFY(namesOf(QStringLiteral("zzz")).isEmpty());
}

void FcsearchTest::usnUpdatePicksChanges()
{
    // The USN path needs a readable journal on the temp volume (on typical
    // Windows setups reading it needs elevation); without one there is
    // nothing USN-specific to assert, so skip rather than fail.
    const QString volumeRoot = fc::rootPathOf(QDir::tempPath());
    const fc::win::UsnQueryResult journal = fc::win::queryUsnJournal(volumeRoot);
    if (!journal.ok)
    {
        QSKIP("No readable USN journal on the temp volume");
    }
    const fc::win::UsnQueryResult probe = fc::win::readUsnSince(volumeRoot, journal.nextUsn);
    if (!probe.ok)
    {
        QSKIP("Reading the USN journal failed on the temp volume");
    }

    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    QVERIFY(QDir().mkpath(root + QStringLiteral("/sub")));
    const QByteArray oldContent = "old";
    const QByteArray newContent = "old-but-with-a-lot-more-content";
    QVERIFY(writeTextFile(root + QStringLiteral("/sub/target.txt"), oldContent));
    QVERIFY(writeTextFile(root + QStringLiteral("/rootfile.txt"), "root"));

    fc::FileIndex index;
    QVERIFY(index.open(root));
    QSignalSpy rebuiltSpy(&index, &fc::FileIndex::rebuildFinished);
    QVERIFY(rebuiltSpy.isValid());
    index.rebuildAsync();
    QVERIFY(QTest::qWaitFor([&rebuiltSpy] { return !rebuiltSpy.isEmpty(); }, 15000));
    QCOMPARE(rebuiltSpy.first().at(1).toBool(), true);

    const auto matchesOf = [&index](const QString& term) {
        fc::FileIndexQuery query;
        query.nameContains = term;
        return index.query(query);
    };
    const auto modifiedQuery = matchesOf(QStringLiteral("target"));
    QCOMPARE(modifiedQuery.size(), 1);
    QCOMPARE(modifiedQuery.first().size, static_cast<qint64>(oldContent.size()));

    // Modify a file in a subdirectory (different size) and add a new file
    // there; both changes must surface through updateAsync().
    QVERIFY(writeTextFile(root + QStringLiteral("/sub/target.txt"), newContent));
    QVERIFY(writeTextFile(root + QStringLiteral("/sub/brandnewusn.txt"), "brand new"));

    QSignalSpy updatedSpy(&index, &fc::FileIndex::updateFinished);
    QVERIFY(updatedSpy.isValid());
    index.updateAsync();
    QVERIFY(QTest::qWaitFor([&updatedSpy] { return !updatedSpy.isEmpty(); }, 15000));
    QCOMPARE(updatedSpy.first().at(1).toBool(), true);

    const auto newFileMatches = matchesOf(QStringLiteral("brandnewusn"));
    QCOMPARE(newFileMatches.size(), 1);
    QCOMPARE(newFileMatches.first().path, root + QStringLiteral("/sub/brandnewusn.txt"));

    const auto updatedMatches = matchesOf(QStringLiteral("target"));
    QCOMPARE(updatedMatches.size(), 1);
    QCOMPARE(updatedMatches.first().path, root + QStringLiteral("/sub/target.txt"));
    // Stale-proof: the indexed size is the new content's, not the old one.
    QCOMPARE(updatedMatches.first().size, static_cast<qint64>(newContent.size()));
}

QTEST_GUILESS_MAIN(FcsearchTest)
#include "tst_fcsearch.moc"
