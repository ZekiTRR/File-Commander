#include "fccore/PathUtils.h"
#include "fcui/DirectorySizeService.h"
#include "fcui/FileTableModel.h"
#include "fcui/FileTags.h"

#include <QElapsedTimer>
#include <QHeaderView>
#include <QSignalSpy>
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
    std::int64_t modified = 0;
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
        entry.times.modified = item.modified;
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
    void folderSizesShownInSizeColumn();
    void multiSortsByMultipleKeys();
    void groupsByExtension();
    void filtersByExtensionAndAttributes();
    void headerClickSortsByColumn();
    void rowForPathFindsDisplayRow();
    void sortMapsPersistentIndexWithUpRow();
    void directoryBrackets();
    void dateCenturyToggle();
    void smartNameFilterFiltersFilesAndFolders();
    void nameFilterOptions();
    void nameFilterEmptyEqualityAndIncrementalReset();
    void nameFilterFlatLeafAndSmartModes();
    void nameFilterRedosTimeout();
    void shrinksSparseContainersAfterLargeListing();
    void tagsAppearInNameColumnAndRefreshOnChange();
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
    // The Extension and Folder Size columns were removed: Name shows the
    // full name including the extension, folder sizes live in Size. The
    // original five columns keep their indices; Owner/Version/Manufacturer/
    // Hash/Count were appended after them.
    QCOMPARE(fc::FileTableModel::ColumnCount, 11);
    QCOMPARE(fc::FileTableModel::OwnerColumn, 5);
    QCOMPARE(fc::FileTableModel::CountColumn, 9);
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
    // Original indices: Name=0, Extension=1, Size=2, Type=3, Modified=4, Attributes=5, FolderSize=6.
    QCOMPARE(fc::migratedSortColumn(0), fc::FileTableModel::NameColumn);
    QCOMPARE(fc::migratedSortColumn(1), fc::FileTableModel::TypeColumn); // Extension -> Type
    QCOMPARE(fc::migratedSortColumn(2), fc::FileTableModel::SizeColumn);
    QCOMPARE(fc::migratedSortColumn(3), fc::FileTableModel::TypeColumn);
    QCOMPARE(fc::migratedSortColumn(4), fc::FileTableModel::ModifiedColumn);
    QCOMPARE(fc::migratedSortColumn(5), fc::FileTableModel::AttributesColumn);
    QCOMPARE(fc::migratedSortColumn(6), fc::FileTableModel::SizeColumn); // FolderSize -> Size
    QCOMPARE(fc::migratedSortColumn(-3), fc::FileTableModel::NameColumn);
    QCOMPARE(fc::migratedSortColumn(99), fc::FileTableModel::AttributesColumn);

    // V2 indices (after Extension removal): Name=0, Size=1, Type=2, Modified=3, Attributes=4, FolderSize=5.
    QCOMPARE(fc::migratedSortColumnV2(0), fc::FileTableModel::NameColumn);
    QCOMPARE(fc::migratedSortColumnV2(1), fc::FileTableModel::SizeColumn);
    QCOMPARE(fc::migratedSortColumnV2(2), fc::FileTableModel::TypeColumn);
    QCOMPARE(fc::migratedSortColumnV2(3), fc::FileTableModel::ModifiedColumn);
    QCOMPARE(fc::migratedSortColumnV2(4), fc::FileTableModel::AttributesColumn);
    QCOMPARE(fc::migratedSortColumnV2(5), fc::FileTableModel::SizeColumn); // FolderSize -> Size
    QCOMPARE(fc::migratedSortColumnV2(-3), fc::FileTableModel::NameColumn);
    QCOMPARE(fc::migratedSortColumnV2(99), fc::FileTableModel::AttributesColumn);

    const QStringList appendedDefaults = {QStringLiteral("120"), QStringLiteral("110"), QStringLiteral("140"),
                                          QStringLiteral("110"), QStringLiteral("90"), QStringLiteral("60")};
    const QStringList originalWidths = {QStringLiteral("260"), QStringLiteral("80"), QStringLiteral("110"),
                                        QStringLiteral("140"), QStringLiteral("150"), QStringLiteral("110"),
                                        QStringLiteral("100")};
    QCOMPARE(fc::migratedColumnWidths(originalWidths),
             QStringList({QStringLiteral("260"), QStringLiteral("110"), QStringLiteral("140"),
                          QStringLiteral("150"), QStringLiteral("110")})
                 + appendedDefaults);
    const QStringList v2Widths = {QStringLiteral("300"), QStringLiteral("90"), QStringLiteral("120"),
                                  QStringLiteral("145"), QStringLiteral("95"), QStringLiteral("85")};
    QCOMPARE(fc::migratedColumnWidths(v2Widths),
             QStringList({QStringLiteral("300"), QStringLiteral("90"), QStringLiteral("120"),
                          QStringLiteral("145"), QStringLiteral("95")})
                 + appendedDefaults);
    const QStringList fiveWidths = {QStringLiteral("310"), QStringLiteral("95"), QStringLiteral("125"),
                                    QStringLiteral("150"), QStringLiteral("100")};
    QCOMPARE(fc::migratedColumnWidths(fiveWidths), fiveWidths + appendedDefaults);
    const QStringList currentWidths = fiveWidths + appendedDefaults;
    QCOMPARE(fc::migratedColumnWidths(currentWidths), currentWidths); // already current: passes through
    QVERIFY(fc::migratedColumnWidths({QStringLiteral("1"), QStringLiteral("2")}).isEmpty());
}

void FileTableModelTest::multiSortsByMultipleKeys()
{
    fc::FileTableModel model;
    model.setSnapshot(makeSnapshot(sampleItems()));
    // Primary: extension ascending (.log before .txt), secondary: size descending.
    model.setSortKeys({{fc::FileTableModel::TypeColumn, Qt::AscendingOrder},
                       {fc::FileTableModel::SizeColumn, Qt::DescendingOrder}});

    QCOMPARE(nameAt(model, 0), QStringLiteral("subdir")); // directories first
    QCOMPARE(nameAt(model, 1), QStringLiteral("gamma.log"));
    QCOMPARE(nameAt(model, 2), QStringLiteral("beta.txt")); // 40
    QCOMPARE(nameAt(model, 3), QStringLiteral("alpha10.txt")); // 25
    QCOMPARE(nameAt(model, 4), QStringLiteral("Alpha2.txt")); // 20
    QCOMPARE(nameAt(model, 5), QStringLiteral("alpha.txt")); // 10
    QCOMPARE(model.sortKeys().size(), 2);
}

void FileTableModelTest::groupsByExtension()
{
    fc::FileTableModel model;
    model.setSnapshot(makeSnapshot(sampleItems()));
    model.sort(fc::FileTableModel::NameColumn, Qt::AscendingOrder);
    model.setGroupingMode(fc::FileTableModel::GroupMode::Extension);

    // 6 entries + 3 group headers (No extension, .LOG, .TXT).
    QCOMPARE(model.rowCount(), 9);
    QVERIFY(model.isGroupRow(0));
    QCOMPARE(model.index(0, fc::FileTableModel::NameColumn).data().toString(), QStringLiteral("No extension"));
    QVERIFY(model.entryAt(model.index(0, fc::FileTableModel::NameColumn)) == nullptr);
    QCOMPARE(nameAt(model, 1), QStringLiteral("subdir"));
    QVERIFY(model.isGroupRow(2));
    QCOMPARE(model.index(2, fc::FileTableModel::NameColumn).data().toString(), QStringLiteral(".LOG"));
    QCOMPARE(nameAt(model, 3), QStringLiteral("gamma.log"));
    QVERIFY(model.isGroupRow(4));
    QCOMPARE(model.index(4, fc::FileTableModel::NameColumn).data().toString(), QStringLiteral(".TXT"));
    QCOMPARE(nameAt(model, 5), QStringLiteral("alpha.txt"));

    model.setGroupingMode(fc::FileTableModel::GroupMode::None);
    QCOMPARE(model.rowCount(), 6);
    QCOMPARE(nameAt(model, 0), QStringLiteral("subdir"));
}

void FileTableModelTest::filtersByExtensionAndAttributes()
{
    fc::FileTableModel model;
    model.setSnapshot(makeSnapshot(sampleItems()));

    // Extension filters apply to files only: folders stay visible.
    model.setExtensionFilter({QStringLiteral("log")});
    QCOMPARE(model.rowCount(), 2);
    QCOMPARE(nameAt(model, 0), QStringLiteral("subdir"));
    QCOMPARE(nameAt(model, 1), QStringLiteral("gamma.log"));

    model.setExtensionFilter({});
    QCOMPARE(model.rowCount(), 6);

    model.setShowHidden(true);
    model.setAttributeFilter(0x2, 0); // required: FILE_ATTRIBUTE_HIDDEN
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(nameAt(model, 0), QStringLiteral("hidden.dat"));

    model.setAttributeFilter(0, 0x2); // forbidden: hidden
    QCOMPARE(model.rowCount(), 6);
}

void FileTableModelTest::folderSizesShownInSizeColumn()
{
    const std::vector<TestEntry> items = {
        {u"bigdir", true, 0}, {u"smalldir", true, 0}, {u"afile.txt", false, 10}, {u"bfile.txt", false, 20}};

    // Without a size service a folder keeps the <DIR> marker in Size.
    {
        fc::FileTableModel model;
        model.setSnapshot(makeSnapshot(items));
        model.sort(fc::FileTableModel::NameColumn, Qt::AscendingOrder);
        QCOMPARE(nameAt(model, 0), QStringLiteral("bigdir"));
        QCOMPARE(model.index(0, fc::FileTableModel::SizeColumn).data().toString(), QStringLiteral("<DIR>"));
        QCOMPARE(model.index(2, fc::FileTableModel::SizeColumn).data().toString(), QStringLiteral("10 B"));
    }

    // With computed sizes cached, Size shows the folder total exactly like a
    // file size, and sorting by Size orders folders (still first as a group)
    // by those totals.
    fc::DirectorySizeService service;
    fc::FileTableModel model;
    const QString directory = QStringLiteral("C:/fc-test");
    model.setDirectory(directory);
    model.setDirectorySizeService(&service);
    model.setSnapshot(makeSnapshot(items));
    service.onSizeReady(fc::joinPath(directory, QStringLiteral("bigdir")), 3072);
    service.onSizeReady(fc::joinPath(directory, QStringLiteral("smalldir")), 1024);

    model.sort(fc::FileTableModel::NameColumn, Qt::AscendingOrder);
    QCOMPARE(nameAt(model, 0), QStringLiteral("bigdir"));
    QCOMPARE(model.index(0, fc::FileTableModel::SizeColumn).data().toString(), QStringLiteral("3.0 KB"));
    QCOMPARE(nameAt(model, 1), QStringLiteral("smalldir"));
    QCOMPARE(model.index(1, fc::FileTableModel::SizeColumn).data().toString(), QStringLiteral("1.0 KB"));

    // Exact-bytes mode renders TC-style thousands with a B suffix.
    model.setExactFileSizes(true);
    QCOMPARE(model.index(0, fc::FileTableModel::SizeColumn).data().toString(),
             QStringLiteral("3") + QChar(0x00A0) + QStringLiteral("072 B"));
    QCOMPARE(model.index(1, fc::FileTableModel::SizeColumn).data().toString(),
             QStringLiteral("1") + QChar(0x00A0) + QStringLiteral("024 B"));
    QCOMPARE(model.index(2, fc::FileTableModel::SizeColumn).data().toString(), QStringLiteral("10 B"));
    model.setExactFileSizes(false);
    QCOMPARE(model.index(0, fc::FileTableModel::SizeColumn).data().toString(), QStringLiteral("3.0 KB"));

    model.sort(fc::FileTableModel::SizeColumn, Qt::AscendingOrder);
    QCOMPARE(nameAt(model, 0), QStringLiteral("smalldir")); // folders first, by computed size
    QCOMPARE(nameAt(model, 1), QStringLiteral("bigdir"));
    QCOMPARE(nameAt(model, 2), QStringLiteral("afile.txt"));
    QCOMPARE(nameAt(model, 3), QStringLiteral("bfile.txt"));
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

void FileTableModelTest::rowForPathFindsDisplayRow()
{
    fc::FileTableModel model;
    model.setDirectory(QStringLiteral("C:/dir"));
    model.setSnapshot(makeSnapshot(sampleItems()));

    int expectedRow = -1;
    for (int row = 0; row < model.rowCount(); ++row)
    {
        const QString path = fc::joinPath(QStringLiteral("C:/dir"), nameAt(model, row));
        QCOMPARE(model.rowForPath(path), row);
        if (nameAt(model, row) == QStringLiteral("alpha.txt"))
        {
            expectedRow = row;
        }
    }
    QVERIFY(expectedRow >= 0);
    // Equivalent spellings hit the same row (native separators, dot segment).
    QCOMPARE(model.rowForPath(QStringLiteral("C:\\dir\\.\\alpha.txt")), expectedRow);
    QCOMPARE(model.rowForPath(QStringLiteral("C:/dir/missing.txt")), -1);
}

void FileTableModelTest::sortMapsPersistentIndexWithUpRow()
{
    fc::FileTableModel model;
    model.setShowUpEntry(true);
    model.setSnapshot(makeSnapshot(sampleItems()));
    model.sort(fc::FileTableModel::NameColumn, Qt::AscendingOrder);
    QVERIFY(model.rowCount() > 1);

    const int oldRow = model.rowCount() - 1;
    const QString trackedName = nameAt(model, oldRow);
    QPersistentModelIndex tracked(model.index(oldRow, 0));
    QVERIFY(tracked.isValid());

    model.sort(fc::FileTableModel::SizeColumn, Qt::AscendingOrder);

    // The ".." row shifts every entry by one; the persistent index must
    // follow the entry, not the raw display row.
    QVERIFY(tracked.isValid());
    QCOMPARE(nameAt(model, tracked.row()), trackedName);

    int expectedRow = -1;
    for (int row = 0; row < model.rowCount(); ++row)
    {
        if (nameAt(model, row) == trackedName)
        {
            expectedRow = row;
        }
    }
    QVERIFY(expectedRow >= 0);
    QCOMPARE(tracked.row(), expectedRow);
}

void FileTableModelTest::directoryBrackets()
{
    fc::FileTableModel model;
    model.setSnapshot(makeSnapshot(sampleItems()));
    model.sort(fc::FileTableModel::NameColumn, Qt::AscendingOrder);
    QCOMPARE(nameAt(model, 0), QStringLiteral("subdir"));

    model.setDirBrackets(true);
    QCOMPARE(nameAt(model, 0), QStringLiteral("[subdir]"));
    // Files keep their plain names.
    QVERIFY(!nameAt(model, 1).startsWith(u'['));

    model.setDirBrackets(false);
    QCOMPARE(nameAt(model, 0), QStringLiteral("subdir"));
}

void FileTableModelTest::dateCenturyToggle()
{
    fc::FileTableModel model;
    // A valid FILETIME is required for the Modified column to render.
    model.setSnapshot(makeSnapshot({{u"dated.txt", false, 1, 0, 133000000000000000LL}}));
    const QModelIndex modified = model.index(0, fc::FileTableModel::ModifiedColumn);
    const QString withCentury = modified.data().toString();
    QCOMPARE(withCentury.size(), 16); // dd.MM.yyyy HH:mm

    model.setShowCentury(false);
    QCOMPARE(modified.data().toString().size(), 14); // dd.MM.yy HH:mm

    model.setShowCentury(true);
    QCOMPARE(modified.data().toString(), withCentury);
}

void FileTableModelTest::smartNameFilterFiltersFilesAndFolders()
{
    fc::FileTableModel model;
    model.setSnapshot(makeSnapshot({{u"asm", true, 0},
                                    {u"free", true, 0},
                                    {u"lol", true, 0},
                                    {u"cool", true, 0},
                                    {u"file.exe", false, 10},
                                    {u"file.dll", false, 10},
                                    {u"youaregood.exe", false, 10}}));
    const auto visibleNames = [&model] {
        QStringList names;
        for (int row = 0; row < model.rowCount(); ++row)
        {
            names.append(nameAt(model, row));
        }
        names.sort();
        return names;
    };

    QCOMPARE(model.rowCount(), 7);

    // Plain text is a prefix match: "a" leaves only the asm folder (not
    // youaregood.exe, which merely contains an "a").
    model.setNameFilter(fc::NameFilter(QStringLiteral("a")));
    QCOMPARE(visibleNames(), QStringList({QStringLiteral("asm")}));

    // "f" matches both the folder and the files starting with f.
    model.setNameFilter(fc::NameFilter(QStringLiteral("f")));
    QCOMPARE(visibleNames(), QStringList({QStringLiteral("file.dll"), QStringLiteral("file.exe"),
                                          QStringLiteral("free")}));

    // *ext selects by extension (wildcard mode).
    model.setNameFilter(fc::NameFilter(QStringLiteral("*exe")));
    QCOMPARE(visibleNames(), QStringList({QStringLiteral("file.exe"), QStringLiteral("youaregood.exe")}));
    model.setNameFilter(fc::NameFilter(QStringLiteral("*dll")));
    QCOMPARE(visibleNames(), QStringList({QStringLiteral("file.dll")}));

    // Full regex: anchored alternation and suffix expression.
    model.setNameFilter(fc::NameFilter(QStringLiteral("^file\\.(exe|dll)$")));
    QCOMPARE(visibleNames(), QStringList({QStringLiteral("file.dll"), QStringLiteral("file.exe")}));
    model.setNameFilter(fc::NameFilter(QStringLiteral("\\.exe$")));
    QCOMPARE(visibleNames(), QStringList({QStringLiteral("file.exe"), QStringLiteral("youaregood.exe")}));

    // Invalid regex matches nothing and reports the error.
    const fc::NameFilter broken(QStringLiteral("(unterminated"));
    QVERIFY(!broken.isValid());
    QVERIFY(!broken.errorString().isEmpty());
    model.setNameFilter(broken);
    QCOMPARE(model.rowCount(), 0);

    // Clearing the filter shows everything again.
    model.setNameFilter(fc::NameFilter());
    QCOMPARE(model.rowCount(), 7);
}

void FileTableModelTest::nameFilterOptions()
{
    const auto matches = [](const QString& pattern, const fc::NameFilterOptions& options, const QString& name) {
        return fc::NameFilter(pattern, options).matches(name);
    };

    // Case sensitivity.
    fc::NameFilterOptions options;
    QVERIFY(matches(QStringLiteral("ASM"), options, QStringLiteral("asm")));
    options.caseSensitive = true;
    QVERIFY(!matches(QStringLiteral("ASM"), options, QStringLiteral("asm")));
    QVERIFY(matches(QStringLiteral("asm"), options, QStringLiteral("asm")));

    // Whole-name mode (partial off) for plain text and regex.
    options = {};
    options.partial = false;
    QVERIFY(matches(QStringLiteral("asm"), options, QStringLiteral("asm")));
    QVERIFY(!matches(QStringLiteral("as"), options, QStringLiteral("asm")));
    options.regex = true;
    QVERIFY(matches(QStringLiteral("a.m"), options, QStringLiteral("asm")));
    QVERIFY(!matches(QStringLiteral("a.m"), options, QStringLiteral("asm.txt")));

    // Explicit regex mode treats plain text as a substring regex.
    options = {};
    options.regex = true;
    QVERIFY(matches(QStringLiteral("are"), options, QStringLiteral("youaregood.exe")));

    // Wildcards are anchored globs.
    options = {};
    options.wildcards = true;
    QVERIFY(matches(QStringLiteral("file.*"), options, QStringLiteral("file.exe")));
    QVERIFY(!matches(QStringLiteral("file.*"), options, QStringLiteral("profile.exe")));

    // Any word: any whitespace-separated token may match.
    options = {};
    options.anyWord = true;
    QVERIFY(matches(QStringLiteral("dll exe"), options, QStringLiteral("file.dll")));
    QVERIFY(matches(QStringLiteral("dll exe"), options, QStringLiteral("file.exe")));
    QVERIFY(!matches(QStringLiteral("dll exe"), options, QStringLiteral("asm")));

    // Ignore diacritics.
    options = {};
    options.ignoreDiacritics = true;
    QVERIFY(matches(QStringLiteral("cafe"), options, QStringLiteral("caf\u00e9.txt")));
    QVERIFY(!matches(QStringLiteral("cafe"), fc::NameFilterOptions{}, QStringLiteral("caf\u00e9.txt")));

    // toRegexPattern mirrors the matcher for the search engine.
    const fc::NameFilter prefix(QStringLiteral("file"));
    QCOMPARE(prefix.toRegexPattern(), QStringLiteral("\\A(?:file)"));
    const fc::NameFilter glob(QStringLiteral("*exe"));
    QVERIFY(QRegularExpression(glob.toRegexPattern()).match(QStringLiteral("file.exe")).hasMatch());
    QVERIFY(!QRegularExpression(glob.toRegexPattern()).match(QStringLiteral("file.exe.bak")).hasMatch());
}

void FileTableModelTest::nameFilterEmptyEqualityAndIncrementalReset()
{
    fc::NameFilterOptions options;
    options.regex = true;
    options.caseSensitive = true;
    QVERIFY(fc::NameFilter() == fc::NameFilter(QString(), options));
    QVERIFY(fc::NameFilter(QString(), options) == fc::NameFilter());
    QVERIFY(fc::NameFilter(QStringLiteral("a")) != fc::NameFilter());
    QVERIFY(fc::NameFilter(QString(), options).isEmpty());

    fc::FileTableModel model;
    model.setSnapshot(makeSnapshot(sampleItems()));
    QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
    QSignalSpy removed(&model, &QAbstractItemModel::rowsRemoved);
    QSignalSpy inserted(&model, &QAbstractItemModel::rowsInserted);

    // Applying a live filter never resets the model; narrowing removes rows.
    model.setNameFilter(fc::NameFilter(QStringLiteral("a")));
    QCOMPARE(resets.count(), 0);
    QCOMPARE(model.rowCount(), 3); // alpha.txt, Alpha2.txt, alpha10.txt
    QVERIFY(removed.count() > 0);

    const qsizetype removedAfterFirst = removed.count();
    const qsizetype insertedAfterFirst = inserted.count();
    model.setNameFilter(fc::NameFilter(QStringLiteral("a")));
    QCOMPARE(resets.count(), 0);
    QCOMPARE(removed.count(), removedAfterFirst);
    QCOMPARE(inserted.count(), insertedAfterFirst);

    // Clearing restores rows incrementally too.
    model.setNameFilter(fc::NameFilter());
    QCOMPARE(model.rowCount(), 6);
    QCOMPARE(resets.count(), 0);
    QVERIFY(inserted.count() > insertedAfterFirst);

    // An empty pattern is the match-all filter regardless of mode options:
    // repeating it with different flags must be a no-op.
    const qsizetype removedAfterClear = removed.count();
    const qsizetype insertedAfterClear = inserted.count();
    model.setNameFilter(fc::NameFilter(QString(), options));
    QCOMPARE(model.rowCount(), 6);
    QCOMPARE(resets.count(), 0);
    QCOMPARE(removed.count(), removedAfterClear);
    QCOMPARE(inserted.count(), insertedAfterClear);
}

void FileTableModelTest::nameFilterFlatLeafAndSmartModes()
{
    const auto matches = [](const QString& pattern, const fc::NameFilterOptions& options, const QString& name) {
        return fc::NameFilter(pattern, options).matches(name);
    };

    // Smart literal mode is a prefix match and treats dots literally.
    QVERIFY(matches(QStringLiteral("file.txt"), {}, QStringLiteral("file.txt.bak")));
    QVERIFY(!matches(QStringLiteral("file.txt"), {}, QStringLiteral("fileXtxt")));
    // Anchors switch the smart mode to regex.
    QVERIFY(matches(QStringLiteral("^file"), {}, QStringLiteral("file.txt")));
    QVERIFY(!matches(QStringLiteral("^file"), {}, QStringLiteral("myfile.txt")));
    QVERIFY(matches(QStringLiteral("exe$"), {}, QStringLiteral("file.exe")));
    QVERIFY(!matches(QStringLiteral("exe$"), {}, QStringLiteral("file.exe.bak")));
    // Leading/trailing wildcards.
    QVERIFY(matches(QStringLiteral("*dll"), {}, QStringLiteral("file.dll")));
    QVERIFY(!matches(QStringLiteral("*dll"), {}, QStringLiteral("file.dll.bak")));
    QVERIFY(matches(QStringLiteral("file*"), {}, QStringLiteral("file.exe")));
    QVERIFY(!matches(QStringLiteral("file*"), {}, QStringLiteral("profile.exe")));

    // Explicit wildcards: ? is one char and regex metacharacters are escaped.
    fc::NameFilterOptions options;
    options.wildcards = true;
    QVERIFY(matches(QStringLiteral("file?.txt"), options, QStringLiteral("file1.txt")));
    QVERIFY(!matches(QStringLiteral("file?.txt"), options, QStringLiteral("file12.txt")));
    QVERIFY(matches(QStringLiteral("a+b.txt"), options, QStringLiteral("a+b.txt")));
    QVERIFY(!matches(QStringLiteral("a+b.txt"), options, QStringLiteral("aab.txt")));

    // Flat leaf matching: files match by leaf name, folders also keep their
    // full relative path match so they do not disappear unexpectedly.
    const fc::NameFilter leafFilter(QStringLiteral("alpha"));
    QVERIFY(leafFilter.matches(QStringLiteral("sub/alpha.txt"), QStringLiteral("alpha.txt"), false));
    QVERIFY(!leafFilter.matches(QStringLiteral("sub/beta.txt"), QStringLiteral("beta.txt"), false));
    const fc::NameFilter dirFilter(QStringLiteral("sub"));
    QVERIFY(dirFilter.matches(QStringLiteral("sub/nested"), QStringLiteral("nested"), true));
    QVERIFY(!dirFilter.matches(QStringLiteral("sub/nested"), QStringLiteral("nested"), false));

    fc::FileTableModel model;
    model.setSnapshot(makeSnapshot({{u"sub/alpha.txt", false, 10},
                                    {u"sub/beta.dll", false, 10},
                                    {u"sub/nested", true, 0}}));
    model.setNameFilter(fc::NameFilter(QStringLiteral("alpha")));
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(nameAt(model, 0), QStringLiteral("sub/alpha.txt"));
    model.setNameFilter(fc::NameFilter(QStringLiteral("*dll")));
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(nameAt(model, 0), QStringLiteral("sub/beta.dll"));
    model.setNameFilter(fc::NameFilter(QStringLiteral("sub")));
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(nameAt(model, 0), QStringLiteral("sub/nested"));
}

void FileTableModelTest::nameFilterRedosTimeout()
{
    // Catastrophic backtracking pattern: must abort after the match timeout
    // and report "no match" instead of hanging the UI thread.
    const fc::NameFilter pathological(QStringLiteral("(a+)+$"));
    QVERIFY(pathological.isValid());
    QString name(64, u'a');
    name += u'b';
    QElapsedTimer timer;
    timer.start();
    QVERIFY(!pathological.matches(name));
    QVERIFY2(timer.elapsed() < 2000, qPrintable(QStringLiteral("match took %1 ms").arg(timer.elapsed())));
}

void FileTableModelTest::shrinksSparseContainersAfterLargeListing()
{
    // OPT-M06: replacing a large listing with an empty/small one must keep
    // all model operations correct after the containers were shrunk.
    constexpr int largeCount = 10000;
    std::vector<QString> names;
    names.reserve(largeCount);
    std::vector<TestEntry> items;
    items.reserve(largeCount);
    for (int i = 0; i < largeCount; ++i)
    {
        names.push_back(QStringLiteral("file_%1.txt").arg(i, 6, 10, QLatin1Char('0')));
        items.push_back({reinterpret_cast<const char16_t*>(names.back().utf16()), false,
                         static_cast<std::uint64_t>(i + 1)});
    }

    const QString directory = QStringLiteral("C:/big");
    const QString firstPath = fc::joinPath(directory, QStringLiteral("file_000000.txt"));
    const QString lastPath = fc::joinPath(directory, QStringLiteral("file_009999.txt"));

    fc::FileTableModel model;
    model.setListing(directory, makeSnapshot(items), false);
    QCOMPARE(model.rowCount(), largeCount);
    const int firstRow = model.rowForPath(firstPath);
    const int lastRow = model.rowForPath(lastPath);
    QVERIFY(firstRow >= 0);
    QVERIFY(lastRow >= 0);
    QCOMPARE(nameAt(model, firstRow), QStringLiteral("file_000000.txt"));
    QCOMPARE(nameAt(model, lastRow), QStringLiteral("file_009999.txt"));

    // Same directory, now empty: shrink path must leave an empty, consistent model.
    model.setListing(directory, makeSnapshot(std::vector<TestEntry>{}), false);
    QCOMPARE(model.rowCount(), 0);
    QCOMPARE(model.rowForPath(firstPath), -1);
    QCOMPARE(model.rowForPath(lastPath), -1);
    QVERIFY(!model.index(0, 0).isValid());
    QVERIFY(!model.index(0, fc::FileTableModel::NameColumn).data().isValid());

    // Loading a small listing afterwards must not resurrect any old rows.
    model.setListing(directory, makeSnapshot({{u"fresh.txt", false, 7}}), false);
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(nameAt(model, 0), QStringLiteral("fresh.txt"));
    QCOMPARE(model.index(0, fc::FileTableModel::SizeColumn).data().toString(), QStringLiteral("7 B"));
    QCOMPARE(model.rowForPath(fc::joinPath(directory, QStringLiteral("fresh.txt"))), 0);
    QCOMPARE(model.rowForPath(firstPath), -1);
    QCOMPARE(model.rowForPath(lastPath), -1);
    QCOMPARE(model.isUpRow(0), false);
    QCOMPARE(model.isGroupRow(0), false);
}

void FileTableModelTest::tagsAppearInNameColumnAndRefreshOnChange()
{
    // OPT-G03: tags are cached per entry and refreshed through the FileTags
    // notification, with the same rendered text/color as before.
    const QString directory = QStringLiteral("C:/tagsdir");
    const QString alphaPath = fc::joinPath(directory, QStringLiteral("alpha.txt"));
    fc::FileTableModel model;
    model.setDirectory(directory);
    model.setSnapshot(makeSnapshot({{u"alpha.txt", false, 10}, {u"beta.txt", false, 20}}));
    model.sort(fc::FileTableModel::NameColumn, Qt::AscendingOrder);

    QCOMPARE(nameAt(model, 0), QStringLiteral("alpha.txt"));
    QCOMPARE(nameAt(model, 1), QStringLiteral("beta.txt"));
    const QModelIndex alphaName = model.index(0, fc::FileTableModel::NameColumn);
    QVERIFY(!alphaName.data(Qt::ForegroundRole).isValid());

    // Path normalization still applies: case/native separators hit the entry.
    fc::FileTags::setTagsForPath(QStringLiteral("C:\\TAGSDIR\\Alpha.TXT"), {QStringLiteral("Important")});
    QCOMPARE(nameAt(model, 0), QStringLiteral("alpha.txt [Important]"));
    QCOMPARE(nameAt(model, 0), QStringLiteral("alpha.txt [Important]")); // cached, stable across calls
    QCOMPARE(nameAt(model, 1), QStringLiteral("beta.txt"));
    QVERIFY(alphaName.data(Qt::ForegroundRole).isValid());
    QCOMPARE(alphaName.data(Qt::ForegroundRole).value<QBrush>().color(),
             fc::FileTags::colorForTag(QStringLiteral("Important")));

    // Editing tags refreshes text and the first-tag color in place.
    fc::FileTags::setTagsForPath(alphaPath, {QStringLiteral("Work"), QStringLiteral("ToDo")});
    QCOMPARE(nameAt(model, 0), QStringLiteral("alpha.txt [Work, ToDo]"));
    QCOMPARE(alphaName.data(Qt::ForegroundRole).value<QBrush>().color(),
             fc::FileTags::colorForTag(QStringLiteral("Work")));

    // Removing all tags restores the plain name and default foreground.
    fc::FileTags::setTagsForPath(alphaPath, {});
    QCOMPARE(nameAt(model, 0), QStringLiteral("alpha.txt"));
    QVERIFY(!alphaName.data(Qt::ForegroundRole).isValid());
    QVERIFY(fc::FileTags::tagsForPath(alphaPath).isEmpty());
}

QTEST_MAIN(FileTableModelTest)
#include "tst_filetablemodel.moc"
