#include "fcsearch/FileIndex.h"
#include "fcsearch/SearchEngine.h"

#include "fccore/PathUtils.h"
#include "fcwin/UsnJournal.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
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
    void queryCheckedOnUnopenedIndexFails();
    void updatePathsAsyncAppliesChanges();
    void contentSearchAcrossChunksAndUtf16();
    void secondStartSupersedesFirst();
    void directoryMatchesContentRegexAndDiacritics();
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

void FcsearchTest::queryCheckedOnUnopenedIndexFails()
{
    // Never opened: queryChecked() must report an error (and remember it in
    // lastError()) instead of an empty-but-successful result, while the
    // legacy query() keeps returning an empty list.
    fc::FileIndex index;
    QVERIFY(index.lastError().isEmpty());

    fc::FileIndexQuery query;
    query.nameContains = QStringLiteral("alpha");
    const auto checked = index.queryChecked(query);
    QVERIFY(!checked.has_value());
    QVERIFY(!checked.error().isEmpty());
    QVERIFY(!index.lastError().isEmpty());
    QCOMPARE(index.lastError(), checked.error());

    QVERIFY(index.query(query).isEmpty());
    QVERIFY(!index.lastError().isEmpty());
}

void FcsearchTest::updatePathsAsyncAppliesChanges()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    QVERIFY(QDir().mkpath(root + QStringLiteral("/sub")));
    QVERIFY(QDir().mkpath(root + QStringLiteral("/doomed/deep")));
    const QByteArray oldContent = "old";
    const QByteArray newContent = "old-but-with-a-lot-more-content";
    QVERIFY(writeTextFile(root + QStringLiteral("/sub/updsize.txt"), oldContent));
    QVERIFY(writeTextFile(root + QStringLiteral("/updroot.txt"), "root"));
    QVERIFY(writeTextFile(root + QStringLiteral("/doomed/upddoomed1.txt"), "one"));
    QVERIFY(writeTextFile(root + QStringLiteral("/doomed/deep/upddoomed2.txt"), "two"));

    fc::FileIndex index;
    QVERIFY(index.open(root));
    QSignalSpy rebuiltSpy(&index, &fc::FileIndex::rebuildFinished);
    QVERIFY(rebuiltSpy.isValid());
    index.rebuildAsync();
    QVERIFY(QTest::qWaitFor([&rebuiltSpy] { return !rebuiltSpy.isEmpty(); }, 15000));
    QCOMPARE(rebuiltSpy.first().at(1).toBool(), true);
    QCOMPARE(rebuiltSpy.first().at(0).toInt(), 4);

    const auto matchesOf = [&index](const QString& term) {
        fc::FileIndexQuery query;
        query.nameContains = term;
        return index.query(query);
    };
    const auto runUpdatePaths = [&index](const QStringList& paths) {
        QSignalSpy updatedSpy(&index, &fc::FileIndex::updateFinished);
        QVERIFY(updatedSpy.isValid());
        index.updatePathsAsync(paths);
        QVERIFY(QTest::qWaitFor([&updatedSpy] { return !updatedSpy.isEmpty(); }, 15000));
        QCOMPARE(updatedSpy.first().at(1).toBool(), true);
    };

    QCOMPARE(matchesOf(QStringLiteral("updsize")).size(), 1);
    QCOMPARE(matchesOf(QStringLiteral("upddoomed")).size(), 2);

    // Size change of an indexed file in a subdirectory.
    const QString sizedPath = root + QStringLiteral("/sub/updsize.txt");
    QVERIFY(writeTextFile(sizedPath, newContent));
    runUpdatePaths({sizedPath});
    const auto resized = matchesOf(QStringLiteral("updsize"));
    QCOMPARE(resized.size(), 1);
    QCOMPARE(resized.first().path, sizedPath);
    QCOMPARE(resized.first().size, static_cast<qint64>(newContent.size()));

    // Deletion of that file: the row must disappear.
    QVERIFY(QFile::remove(sizedPath));
    runUpdatePaths({sizedPath});
    QVERIFY(matchesOf(QStringLiteral("updsize")).isEmpty());

    // A new file appearing in a subdirectory becomes searchable.
    const QString addedPath = root + QStringLiteral("/sub/updnewfile.txt");
    QVERIFY(writeTextFile(addedPath, "brand new"));
    runUpdatePaths({addedPath});
    const auto added = matchesOf(QStringLiteral("updnewfile"));
    QCOMPARE(added.size(), 1);
    QCOMPARE(added.first().path, addedPath);

    // Deleting a whole directory drops its entire indexed subtree.
    QVERIFY(QFile::remove(root + QStringLiteral("/doomed/upddoomed1.txt")));
    QVERIFY(QFile::remove(root + QStringLiteral("/doomed/deep/upddoomed2.txt")));
    QVERIFY(QDir().rmdir(root + QStringLiteral("/doomed/deep")));
    QVERIFY(QDir().rmdir(root + QStringLiteral("/doomed")));
    runUpdatePaths({root + QStringLiteral("/doomed")});
    QVERIFY(matchesOf(QStringLiteral("upddoomed")).isEmpty());

    // Untouched entries survive all of the updates above.
    QCOMPARE(matchesOf(QStringLiteral("updroot")).size(), 1);
    QCOMPARE(matchesOf(QStringLiteral("updnewfile")).size(), 1);
}

void FcsearchTest::contentSearchAcrossChunksAndUtf16()
{
    const auto hitNames = [](const QString& rootPath, const QString& needle) {
        fc::SearchQuery query;
        query.rootPath = rootPath;
        query.contentText = needle;
        query.caseSensitive = true;
        QStringList names;
        for (const fc::SearchMatchRecord& match : fc::SearchEngine::runSearchSync(query))
        {
            names.append(QFileInfo(match.path).fileName());
        }
        names.sort();
        return names;
    };

    // Needle straddling the 1 MiB read-chunk boundary: it starts 3 bytes
    // before the boundary, so no single chunk contains it whole; only the
    // carry-over overlap between chunks can find it.
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QByteArray needle = "CHUNKBOUNDARYNEEDLE42";
        QByteArray content(1024 * 1024 + 64 * 1024, 'a');
        const qsizetype needleAt = 1024 * 1024 - 3;
        for (qsizetype i = 0; i < needle.size(); ++i)
        {
            content[needleAt + i] = needle[i];
        }
        QVERIFY(writeTextFile(temp.path() + QStringLiteral("/chunked.bin"), content));
        QVERIFY(writeTextFile(temp.path() + QStringLiteral("/plain.bin"), QByteArray(4096, 'b')));

        QCOMPARE(hitNames(temp.path(), QString::fromLatin1(needle)),
                 QStringList({QStringLiteral("chunked.bin")}));
        QVERIFY(hitNames(temp.path(), QStringLiteral("NOTPRESENTNEEDLE99")).isEmpty());
    }

    // Needle stored as UTF-16LE (no BOM, ASCII payload with NUL high bytes):
    // the UTF-8 pass must miss it and the UTF-16LE pass must hit it.
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto utf16le = [](const QString& text) {
            QByteArray bytes;
            bytes.reserve(text.size() * 2);
            for (const QChar ch : text)
            {
                bytes.append(static_cast<char>(ch.unicode() & 0xFF));
                bytes.append(static_cast<char>((ch.unicode() >> 8) & 0xFF));
            }
            return bytes;
        };
        const QString hitText = QString(2048, u'y') + QStringLiteral("utf16needle42") + QString(64, u'z');
        const QString missText = QString(2048, u'y') + QStringLiteral("somethingelse") + QString(64, u'z');
        QVERIFY(writeTextFile(temp.path() + QStringLiteral("/utf16hit.bin"), utf16le(hitText)));
        QVERIFY(writeTextFile(temp.path() + QStringLiteral("/utf16miss.bin"), utf16le(missText)));

        QCOMPARE(hitNames(temp.path(), QStringLiteral("utf16needle42")),
                 QStringList({QStringLiteral("utf16hit.bin")}));
        QVERIFY(hitNames(temp.path(), QStringLiteral("utf16absent99")).isEmpty());
    }
}

void FcsearchTest::secondStartSupersedesFirst()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString firstDir = temp.path() + QStringLiteral("/first");
    const QString secondDir = temp.path() + QStringLiteral("/second");
    QVERIFY(QDir().mkpath(firstDir));
    QVERIFY(QDir().mkpath(secondDir));
    for (int i = 0; i < 20; ++i)
    {
        QVERIFY(writeTextFile(firstDir + QStringLiteral("/firstmatch%1.txt").arg(i, 2, 10, QLatin1Char('0')),
                              "first"));
    }
    QVERIFY(writeTextFile(secondDir + QStringLiteral("/secondhit.txt"), "second"));

    fc::SearchEngine engine;
    QSignalSpy finishedSpy(&engine, &fc::SearchEngine::finished);
    QVERIFY(finishedSpy.isValid());
    QStringList hitNames;
    connect(&engine, &fc::SearchEngine::matchesFound, &engine,
            [&hitNames](const QList<fc::SearchMatchRecord>& batch) {
                for (const fc::SearchMatchRecord& match : batch)
                {
                    hitNames.append(QFileInfo(match.path).fileName());
                }
            });

    fc::SearchQuery firstQuery;
    firstQuery.rootPath = firstDir;
    firstQuery.nameMask = QStringLiteral("*.txt");
    fc::SearchQuery secondQuery;
    secondQuery.rootPath = secondDir;
    secondQuery.nameMask = QStringLiteral("*.txt");

    // Both starts happen back-to-back on this thread, before any worker
    // signal can be delivered: the first search is cancelled and its
    // queued results are generation-dropped.
    engine.start(firstQuery);
    engine.start(secondQuery);

    QVERIFY(QTest::qWaitFor([&finishedSpy] { return !finishedSpy.isEmpty(); }, 15000));
    // The only finished() is the second search's: not cancelled, one match.
    QCOMPARE(finishedSpy.first().at(2).toBool(), false);
    QCOMPARE(finishedSpy.first().at(1).toInt(), 1);

    // Let the superseded worker post (and drop) its queued results, then
    // confirm nothing else was ever delivered.
    QTest::qWait(500);
    QCOMPARE(finishedSpy.count(), 1);
    QCOMPARE(hitNames, QStringList({QStringLiteral("secondhit.txt")}));
}

void FcsearchTest::directoryMatchesContentRegexAndDiacritics()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    QVERIFY(QDir().mkpath(root + QStringLiteral("/alpha")));
    QVERIFY(QDir().mkpath(root + QStringLiteral("/beta")));
    QVERIFY(QDir().mkpath(root + QStringLiteral("/sub")));
    QVERIFY(writeTextFile(root + QStringLiteral("/alpha.txt"), QByteArray("Hello Caf\xc3\xa9 123\n")));
    QVERIFY(writeTextFile(root + QStringLiteral("/beta.log"), "nothing here"));
    QVERIFY(writeTextFile(root + QStringLiteral("/sub/gamma.exe"), "foo 42 bar"));

    // Files and folders are both reported when requested.
    fc::SearchQuery query;
    query.rootPath = root;
    query.nameRegex = QStringLiteral("^(alpha|gamma\\.exe)$");
    query.includeFiles = true;
    query.includeDirectories = true;
    const QList<fc::SearchMatchRecord> both = fc::SearchEngine::runSearchSync(query);
    QCOMPARE(both.size(), 2);
    bool sawDirectory = false;
    bool sawFile = false;
    for (const fc::SearchMatchRecord& record : both)
    {
        if (record.isDirectory)
        {
            sawDirectory = true;
            QVERIFY(record.path.endsWith(QStringLiteral("/alpha")));
        }
        else
        {
            sawFile = true;
            QVERIFY(record.path.endsWith(QStringLiteral("/sub/gamma.exe")));
        }
    }
    QVERIFY(sawDirectory);
    QVERIFY(sawFile);

    // Folders only.
    fc::SearchQuery folders;
    folders.rootPath = root;
    folders.nameRegex = QStringLiteral("^(alpha|beta)$");
    folders.includeFiles = false;
    folders.includeDirectories = true;
    const QList<fc::SearchMatchRecord> dirs = fc::SearchEngine::runSearchSync(folders);
    QCOMPARE(dirs.size(), 2);
    for (const fc::SearchMatchRecord& record : dirs)
    {
        QVERIFY(record.isDirectory);
    }

    // Content regex.
    fc::SearchQuery contentRegex;
    contentRegex.rootPath = root;
    contentRegex.contentText = QStringLiteral("caf[e\u00e9]\\s+\\d+");
    contentRegex.contentRegex = true;
    contentRegex.contentUtf8Only = true;
    const QList<fc::SearchMatchRecord> regexMatches = fc::SearchEngine::runSearchSync(contentRegex);
    QCOMPARE(regexMatches.size(), 1);
    QVERIFY(regexMatches.first().path.endsWith(QStringLiteral("/alpha.txt")));

    // Inline case flags let the content case option differ from the name
    // case option (the Find panel uses them for the "Contains" row).
    fc::SearchQuery caseOff;
    caseOff.rootPath = root;
    caseOff.contentText = QStringLiteral("(?-i)hello");
    caseOff.contentRegex = true;
    caseOff.contentUtf8Only = true;
    QVERIFY(fc::SearchEngine::runSearchSync(caseOff).isEmpty());
    fc::SearchQuery caseOn = caseOff;
    caseOn.contentText = QStringLiteral("(?i)hello");
    caseOn.caseSensitive = true;
    const QList<fc::SearchMatchRecord> caseMatches = fc::SearchEngine::runSearchSync(caseOn);
    QCOMPARE(caseMatches.size(), 1);
    QVERIFY(caseMatches.first().path.endsWith(QStringLiteral("/alpha.txt")));

    // "Partial match" off requires the whole (trimmed) content to match.
    fc::SearchQuery whole;
    whole.rootPath = root;
    whole.contentText = QStringLiteral("nothing");
    whole.contentUtf8Only = true;
    whole.contentWholeMatch = true;
    QVERIFY(fc::SearchEngine::runSearchSync(whole).isEmpty());
    fc::SearchQuery partial = whole;
    partial.contentWholeMatch = false;
    const QList<fc::SearchMatchRecord> partialMatches = fc::SearchEngine::runSearchSync(partial);
    QCOMPARE(partialMatches.size(), 1);
    QVERIFY(partialMatches.first().path.endsWith(QStringLiteral("/beta.log")));

    // Literal content search ignoring diacritics matches "Café" with "cafe".
    fc::SearchQuery diacritics;
    diacritics.rootPath = root;
    diacritics.contentText = QStringLiteral("cafe");
    diacritics.contentUtf8Only = true;
    diacritics.contentIgnoreDiacritics = true;
    const QList<fc::SearchMatchRecord> accentMatches = fc::SearchEngine::runSearchSync(diacritics);
    QCOMPARE(accentMatches.size(), 1);
    QVERIFY(accentMatches.first().path.endsWith(QStringLiteral("/alpha.txt")));

    // JSON round-trip keeps the new options.
    fc::SearchQuery roundTrip;
    roundTrip.includeDirectories = true;
    roundTrip.skipSystemDirectories = true;
    roundTrip.contentRegex = true;
    roundTrip.contentUtf8Only = true;
    roundTrip.contentIgnoreDiacritics = true;
    roundTrip.contentWholeMatch = true;
    roundTrip.timeAfterSeconds = 3600;
    roundTrip.timeBeforeSeconds = 7200;
    const fc::SearchQuery restored = fc::searchQueryFromJson(fc::searchQueryToJson(roundTrip));
    QCOMPARE(restored.includeDirectories, true);
    QCOMPARE(restored.skipSystemDirectories, true);
    QCOMPARE(restored.contentRegex, true);
    QCOMPARE(restored.contentUtf8Only, true);
    QCOMPARE(restored.contentIgnoreDiacritics, true);
    QCOMPARE(restored.contentWholeMatch, true);
    QCOMPARE(restored.timeAfterSeconds, 3600);
    QCOMPARE(restored.timeBeforeSeconds, 7200);
}

QTEST_GUILESS_MAIN(FcsearchTest)
#include "tst_fcsearch.moc"
