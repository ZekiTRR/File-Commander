#include "fcsearch/FileIndex.h"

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

QTEST_GUILESS_MAIN(FcsearchTest)
#include "tst_fcsearch.moc"
