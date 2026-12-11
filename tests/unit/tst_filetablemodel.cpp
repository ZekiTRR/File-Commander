#include "fcui/FileTableModel.h"

#include <QHeaderView>
#include <QTableView>
#include <QTest>

#include <vector>

namespace {

struct TestEntry
{
    const char16_t* name;
    bool directory;
    std::uint64_t size;
    std::uint32_t attributes = 0;
};

fc::DirectorySnapshotPtr makeSnapshot(const std::vector<TestEntry>& items)
{
    std::vector<fc::Entry> entries;
    std::vector<char16_t> names;
    for (const TestEntry& item : items)
    {
        fc::Entry entry;
        const QStringView name(item.name);
        entry.nameOffset = static_cast<std::uint32_t>(names.size());
        entry.nameLength = static_cast<std::uint16_t>(name.size());
        entry.size = item.size;
        entry.attributes = item.attributes;
        entry.kind = item.directory ? fc::EntryKind::Directory : fc::EntryKind::File;
        names.insert(names.end(), name.utf16(), name.utf16() + name.size());
        entries.push_back(entry);
    }
    return std::make_shared<const fc::DirectorySnapshot>(std::move(entries), std::move(names));
}

std::vector<TestEntry> sampleItems()
{
    return {{u"beta.txt", false, 40},
            {u"alpha.txt", false, 10},
            {u"gamma.log", false, 30},
            {u"subdir", true, 0},
            {u"Alpha2.txt", false, 20},
            {u"alpha10.txt", false, 25},
            {u"hidden.dat", false, 5, 0x2}};
}

QString nameAt(const fc::FileTableModel& model, int row)
{
    return model.index(row, fc::FileTableModel::NameColumn).data().toString();
}

} // namespace

class FileTableModelTest final : public QObject
{
    Q_OBJECT

private slots:
    void filtersByName();
    void hidesHiddenEntries();
    void sortsDirectoriesFirst();
    void sortsBySize();
    void columnLayout();
    void migratesLegacyColumnSettings();
    void headerClickSortsByColumn();
};

void FileTableModelTest::filtersByName()
{
    fc::FileTableModel model;
    model.setSnapshot(makeSnapshot(sampleItems()));
    QCOMPARE(model.rowCount(), 6);

    model.setFilter(QStringLiteral("TXT")); // case-insensitive
    QCOMPARE(model.rowCount(), 4);
    for (int row = 0; row < model.rowCount(); ++row)
    {
        QVERIFY(nameAt(model, row).endsWith(QStringLiteral(".txt"), Qt::CaseInsensitive));
    }

    model.setFilter(QString());
    QCOMPARE(model.rowCount(), 6);
}

void FileTableModelTest::hidesHiddenEntries()
{
    fc::FileTableModel model;
    model.setSnapshot(makeSnapshot(sampleItems()));
    QCOMPARE(model.rowCount(), 6); // hidden.dat is filtered by default

    model.setShowHidden(true);
    QCOMPARE(model.rowCount(), 7);

    model.setShowHidden(false);
    QCOMPARE(model.rowCount(), 6);
}

void FileTableModelTest::sortsDirectoriesFirst()
{
    fc::FileTableModel model;
    model.setSnapshot(makeSnapshot(sampleItems()));
    model.sort(fc::FileTableModel::NameColumn, Qt::AscendingOrder);

    QCOMPARE(nameAt(model, 0), QStringLiteral("subdir"));
    QCOMPARE(nameAt(model, 1), QStringLiteral("alpha.txt"));
    // natural order: alpha2 < alpha10
    QCOMPARE(nameAt(model, 2), QStringLiteral("Alpha2.txt"));
    QCOMPARE(nameAt(model, 3), QStringLiteral("alpha10.txt"));

    // Directories stay on top when the order is reversed.
    model.sort(fc::FileTableModel::NameColumn, Qt::DescendingOrder);
    QCOMPARE(nameAt(model, 0), QStringLiteral("subdir"));
}

void FileTableModelTest::sortsBySize()
{
    fc::FileTableModel model;
    model.setSnapshot(makeSnapshot(sampleItems()));
    model.sort(fc::FileTableModel::SizeColumn, Qt::AscendingOrder);

    QCOMPARE(nameAt(model, 0), QStringLiteral("subdir")); // directory first
    QCOMPARE(nameAt(model, 1), QStringLiteral("alpha.txt"));
    QCOMPARE(nameAt(model, 2), QStringLiteral("Alpha2.txt"));
    QCOMPARE(nameAt(model, 3), QStringLiteral("alpha10.txt"));
    QCOMPARE(nameAt(model, 4), QStringLiteral("gamma.log"));
    QCOMPARE(nameAt(model, 5), QStringLiteral("beta.txt"));
}

void FileTableModelTest::columnLayout()
{
    // The Extension column was removed: Name shows the full name including
    // the extension, and ColumnCount reflects the remaining six columns.
    QCOMPARE(fc::FileTableModel::ColumnCount, 6);
    QCOMPARE(fc::FileTableModel::NameColumn, 0);
    QCOMPARE(fc::FileTableModel::SizeColumn, 1);
    QCOMPARE(fc::FileTableModel::TypeColumn, 2);

    fc::FileTableModel model;
    model.setSnapshot(makeSnapshot(sampleItems()));
    model.sort(fc::FileTableModel::NameColumn, Qt::AscendingOrder);
    QCOMPARE(nameAt(model, 1), QStringLiteral("alpha.txt")); // extension included
    QCOMPARE(model.index(1, fc::FileTableModel::SizeColumn).data().toString(), QStringLiteral("10 B"));
}

void FileTableModelTest::migratesLegacyColumnSettings()
{
    // Old indices: Name=0, Extension=1, Size=2, Type=3, Modified=4, Attributes=5, FolderSize=6.
    QCOMPARE(fc::migratedSortColumn(0), fc::FileTableModel::NameColumn);
    QCOMPARE(fc::migratedSortColumn(1), fc::FileTableModel::TypeColumn); // Extension -> Type
    QCOMPARE(fc::migratedSortColumn(2), fc::FileTableModel::SizeColumn);
    QCOMPARE(fc::migratedSortColumn(3), fc::FileTableModel::TypeColumn);
    QCOMPARE(fc::migratedSortColumn(4), fc::FileTableModel::ModifiedColumn);
    QCOMPARE(fc::migratedSortColumn(5), fc::FileTableModel::AttributesColumn);
    QCOMPARE(fc::migratedSortColumn(6), fc::FileTableModel::FolderSizeColumn);
    QCOMPARE(fc::migratedSortColumn(-3), fc::FileTableModel::NameColumn);
    QCOMPARE(fc::migratedSortColumn(99), fc::FileTableModel::FolderSizeColumn);

    const QStringList oldWidths = {QStringLiteral("260"), QStringLiteral("80"), QStringLiteral("110"),
                                   QStringLiteral("140"), QStringLiteral("150"), QStringLiteral("110"),
                                   QStringLiteral("100")};
    QCOMPARE(fc::migratedColumnWidths(oldWidths),
             QStringList({QStringLiteral("260"), QStringLiteral("110"), QStringLiteral("140"),
                          QStringLiteral("150"), QStringLiteral("110"), QStringLiteral("100")}));
    const QStringList newWidths = {QStringLiteral("300"), QStringLiteral("90"), QStringLiteral("120"),
                                   QStringLiteral("145"), QStringLiteral("95"), QStringLiteral("85")};
    QCOMPARE(fc::migratedColumnWidths(newWidths), newWidths); // already new: passes through
    QVERIFY(fc::migratedColumnWidths({QStringLiteral("1"), QStringLiteral("2")}).isEmpty());
}

void FileTableModelTest::headerClickSortsByColumn()
{
    // Regression test: PanelWidget replaces the table's built-in header with
    // a custom one. A replacement header is not clickable by default, so
    // header clicks never reach QTableView::sortByColumn() and sorting gets
    // stuck on whatever column was initial. setSectionsClickable(true) on
    // the replacement header restores click sorting for every column.
    QTableView view;
    auto* model = new fc::FileTableModel(&view);
    model->setSnapshot(makeSnapshot(sampleItems()));
    view.setModel(model);

    auto* header = new QHeaderView(Qt::Horizontal, &view);
    view.setHorizontalHeader(header);
    header->setSectionsClickable(true); // after replacement, as in PanelWidget
    view.setSortingEnabled(true);

    view.resize(900, 400);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));

    const auto clickSection = [&view, header](int logical) {
        const int x = header->sectionPosition(logical) + header->sectionSize(logical) / 2;
        const QPoint point(x, header->height() / 2);
        // Real mouse clicks land on the header's viewport child, whose
        // viewportEvent() forwards to QHeaderView's mouse handling.
        QTest::mouseClick(header->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    };

    clickSection(fc::FileTableModel::TypeColumn);
    QCOMPARE(header->sortIndicatorSection(), fc::FileTableModel::TypeColumn);

    clickSection(fc::FileTableModel::SizeColumn);
    QCOMPARE(header->sortIndicatorSection(), fc::FileTableModel::SizeColumn);
    QCOMPARE(nameAt(*model, 0), QStringLiteral("subdir")); // directories first
    QCOMPARE(nameAt(*model, 1), QStringLiteral("alpha.txt")); // 10 bytes
    QCOMPARE(nameAt(*model, 2), QStringLiteral("Alpha2.txt")); // 20 bytes
    QCOMPARE(nameAt(*model, 5), QStringLiteral("beta.txt")); // 40 bytes

    clickSection(fc::FileTableModel::ModifiedColumn);
    QCOMPARE(header->sortIndicatorSection(), fc::FileTableModel::ModifiedColumn);

    clickSection(fc::FileTableModel::NameColumn);
    QCOMPARE(header->sortIndicatorSection(), fc::FileTableModel::NameColumn);
}

QTEST_MAIN(FileTableModelTest)
#include "tst_filetablemodel.moc"
