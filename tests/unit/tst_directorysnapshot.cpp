#include "fccore/DirectorySnapshot.h"

#include <QTest>

#include <vector>

namespace {

void appendName(std::vector<fc::Entry>& entries, std::vector<char16_t>& names, QStringView name)
{
    fc::Entry entry;
    entry.nameOffset = static_cast<std::uint32_t>(names.size());
    entry.nameLength = static_cast<std::uint16_t>(name.size());
    names.insert(names.end(), name.utf16(), name.utf16() + name.size());
    entries.push_back(entry);
}

} // namespace

class DirectorySnapshotTest final : public QObject
{
    Q_OBJECT

private slots:
    void exposesNamesFromArena();
    void handlesEmptyDirectory();
};

void DirectorySnapshotTest::exposesNamesFromArena()
{
    std::vector<fc::Entry> entries;
    std::vector<char16_t> names;
    appendName(entries, names, u"alpha.txt");
    appendName(entries, names, u"файл2.bin");

    fc::DirectorySnapshot snapshot(std::move(entries), std::move(names));

    QCOMPARE(snapshot.size(), std::size_t{2});
    QVERIFY(snapshot.nameAt(0) == QStringView(u"alpha.txt"));
    QVERIFY(snapshot.nameAt(1) == QStringView(u"файл2.bin"));
    QVERIFY(snapshot.name(snapshot.entries()[1]) == QStringView(u"файл2.bin"));
}

void DirectorySnapshotTest::handlesEmptyDirectory()
{
    fc::DirectorySnapshot snapshot({}, {});
    QCOMPARE(snapshot.size(), std::size_t{0});
}

QTEST_APPLESS_MAIN(DirectorySnapshotTest)
#include "tst_directorysnapshot.moc"
