#pragma once

#include "fccore/DirectorySnapshot.h"
#include "fcui/NameFilter.h"

#include <QAbstractTableModel>
#include <QBrush>
#include <QColor>
#include <QHash>
#include <QList>
#include <QTimer>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QStringView>

#include <cstdint>
#include <string_view>
#include <vector>

namespace fc {

// Flat table model over an immutable snapshot. Sorting and filtering are an
// index permutation over m_order; there is intentionally no proxy model.
class FileTableModel final : public QAbstractTableModel
{
    Q_OBJECT

public:
    enum Column : int
    {
        NameColumn = 0,
        SizeColumn,
        TypeColumn,
        ModifiedColumn,
        AttributesColumn,
        // Appended after the original five so their indices (and any persisted
        // sort columns / width lists referencing them) stay stable.
        OwnerColumn,
        VersionColumn,
        ManufacturerColumn,
        HashColumn,
        CountColumn,
        GitColumn,
        ColumnCount
    };

    // Custom role carrying the row entry's raw FILE_ATTRIBUTE_* bits
    // (Entry::attributes). FileItemDelegate reads it to draw cloud
    // placeholder badges in the Name column.
    static constexpr int AttributesRole = Qt::UserRole + 1;

    // One sort key of a (possibly multi-key) sort. The first key is primary.
    struct SortKey
    {
        int column = NameColumn;
        Qt::SortOrder order = Qt::AscendingOrder;
        bool operator==(const SortKey&) const = default;
    };

    enum class GroupMode : int
    {
        None = 0,
        Extension,
        Type,
        Size,
        ModifiedDay,
        ModifiedMonth,
        Attributes
    };

    // One file-type highlight rule: wildcard pattern matched against the
    // file name (a bare pattern without wildcards is treated as "*.pattern",
    // i.e. an extension), drawn in the given color.
    struct FileColorRule
    {
        QString pattern;
        QColor color;
        bool operator==(const FileColorRule&) const = default;
    };

    explicit FileTableModel(QObject* parent = nullptr);

    void setSnapshot(DirectorySnapshotPtr snapshot);
    [[nodiscard]] DirectorySnapshotPtr snapshot() const noexcept;
    // Applies directory, snapshot and the synthetic ".." row in ONE model
    // reset: one filter pass, one sort, one display-row/row-index build.
    // The separate setters below stay available for callers that change a
    // single aspect (tests, async services).
    void setListing(const QString& directory, const DirectorySnapshotPtr& snapshot, bool showUpEntry);
    void setDirectory(const QString& directory);
    [[nodiscard]] QString directory() const;
    // Display row for an absolute path, or -1. O(1): the model maintains a
    // path -> row index for async service results and selection restore.
    [[nodiscard]] int rowForPath(const QString& path) const;
    void setDirectorySizeService(class DirectorySizeService* service);
    // True when the directory size service reported sizeUnavailable() for
    // path (traversal limit hit, nothing cached): the Size cell shows a
    // placeholder instead of the pending "<DIR>" marker forever.
    [[nodiscard]] bool isDirectorySizeUnavailable(const QString& path) const;
    void setEntryInfoService(class EntryInfoService* service);
    void setGitStatusService(class GitStatusService* service);

    // Paths currently cut to the clipboard (shown gray), cleaned absolute.
    void setCutPaths(const QStringList& paths);

    // Multi-key sorting: keys are compared in order (directories always
    // first); a final natural name comparison breaks remaining ties.
    void setSortKeys(const QList<SortKey>& keys);
    [[nodiscard]] QList<SortKey> sortKeys() const;
    void setGroupingMode(GroupMode mode);
    [[nodiscard]] GroupMode groupingMode() const;
    [[nodiscard]] bool isGroupRow(int row) const;
    // Synthetic ".." row (parent directory / flat root) shown first
    // when enabled; it has no snapshot entry.
    [[nodiscard]] bool isUpRow(int row) const;
    void setShowUpEntry(bool show);
    [[nodiscard]] bool showUpEntry() const { return m_showUpEntry; }

    // Additional filters, combined with the name substring filter: entries
    // must carry one of the given extensions (lowercase, without dot; empty
    // list disables) and satisfy the attribute required/forbidden masks.
    void setExtensionFilter(const QStringList& extensions);
    [[nodiscard]] QStringList extensionFilter() const;
    void setAttributeFilter(std::uint32_t required, std::uint32_t forbidden);
    [[nodiscard]] std::uint32_t attributeRequired() const;
    [[nodiscard]] std::uint32_t attributeForbidden() const;

    void setFileColorRules(const QList<FileColorRule>& rules);

    // Highlight each entry's own modification time, below cut-to-clipboard
    // gray and above file color rules and tags. now is UTC FILETIME.
    void setHighlightNewItems(bool enabled, int maxAgeHours);
    void refreshRecentHighlights(quint64 now);
    // Exact byte counts in the Size column ("3072 B") instead of the
    // lossy human format ("3.0 KB"); folders use it too (behavior/exactFileSizes).
    void setExactFileSizes(bool exact);
    [[nodiscard]] bool exactFileSizes() const { return m_exactFileSizes; }
    // Display toggles ported from Total Commander: ShowCentury (four-digit
    // years in the Modified column) and DirBrackets ([folder] in the name).
    void setShowCentury(bool show);
    [[nodiscard]] bool showCentury() const { return m_showCentury; }
    void setDirBrackets(bool brackets);
    [[nodiscard]] bool dirBrackets() const { return m_dirBrackets; }
    // Repaints the Hash column and lets the cells re-request their digest:
    // called after the hash algorithm changed.
    void refreshHashes();
    void setFilter(const QString& filter);
    [[nodiscard]] QString filter() const;
    // Live name filter (smart regex / wildcard / prefix matcher): applied to
    // every entry, files and folders alike, on top of the legacy substring
    // filter above. An empty NameFilter matches everything.
    void setNameFilter(const NameFilter& filter);
    [[nodiscard]] const NameFilter& nameFilter() const;
    void setShowHidden(bool show);
    [[nodiscard]] bool showHidden() const;
    // True when the current snapshot holds an entry with this exact full path
    // (filters are ignored). Used by pending-select to tell "missing" from
    // "hidden".
    [[nodiscard]] bool hasEntry(const QString& fullPath) const;
    // Temporarily shows the entry at fullPath even when a base filter
    // (extension/attribute/hidden/legacy substring) or the live name filter
    // would hide it; returns false (without changing anything) when the entry
    // is not in the current snapshot. An empty path clears the reveal. A new
    // directory clears it automatically; the caller clears it on filter
    // changes.
    bool setTransientRevealPath(const QString& fullPath);
    [[nodiscard]] QString transientRevealPath() const;
    [[nodiscard]] QStringView nameView(const QModelIndex& index) const noexcept;
    [[nodiscard]] const Entry* entryAt(const QModelIndex& index) const noexcept;

    // Totals over the currently displayed entry rows (group headers and the
    // ".." row excluded), maintained while display rows are rebuilt: O(1)
    // status-bar accounting instead of a full row scan.
    struct ListingTotals
    {
        quint64 fileBytes = 0;
        int fileCount = 0;
        int dirCount = 0;
    };
    [[nodiscard]] ListingTotals listingTotals() const noexcept { return m_listingTotals; }

    // Side-effect-free display text for column-width fitting: the same text
    // data(DisplayRole) shows, but it never starts a lazy service request
    // (folder size, owner/version/count, hash, git) and never consults color
    // roles. Cached service values are still included when already known.
    [[nodiscard]] QString widthSampleText(int row, int column) const;

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    [[nodiscard]] Qt::ItemFlags flags(const QModelIndex& index) const override;
    [[nodiscard]] QStringList mimeTypes() const override;
    [[nodiscard]] QMimeData* mimeData(const QModelIndexList& indexes) const override;
    [[nodiscard]] Qt::DropActions supportedDragActions() const override;
    [[nodiscard]] Qt::DropActions supportedDropActions() const override;
    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override;

private:
    // One display row: either a snapshot entry, a grouping header row,
    // or the synthetic ".." up row (isUp).
    struct DisplayRow
    {
        bool isGroup = false;
        std::uint32_t entryIndex = 0;
        QString groupTitle;
        bool isUp = false;
    };

    [[nodiscard]] const Entry& entryForRow(int row) const noexcept;
    [[nodiscard]] std::uint32_t entryIndexForRow(int row) const noexcept;
    [[nodiscard]] std::string_view nameKey(std::uint32_t entryIndex) const noexcept;
    [[nodiscard]] int compareEntries(std::uint32_t lhs, std::uint32_t rhs, int column) const noexcept;
    [[nodiscard]] bool matchesBaseFilter(std::uint32_t entryIndex) const;
    [[nodiscard]] bool matchesNameFilter(std::uint32_t entryIndex) const;
    [[nodiscard]] bool isRevealedEntry(std::uint32_t entryIndex) const;
    [[nodiscard]] int entryIndexForPath(const QString& fullPath) const;
    void buildNameKeys();
    // Per-entry full path key (rowIndexKey of directory/name), rebuilt once
    // per snapshot/directory change; rowIndex, cut highlighting
    // and tag lookup all reuse it instead of re-joining paths per row.
    void rebuildEntryKeys();
    // First matching file-color rule / tag color per entry (index into
    // m_entryStyles), rebuilt on snapshot or rule changes.
    void rebuildEntryStyles();
    void rebuildCutFlags();
    // Rebuilds cached tag text/suffix colors after FileTags changes.
    void refreshTagStyles();
    // Releases capacity of large per-entry containers when the current
    // listing is much smaller than what they were sized for (e.g. 100k
    // entries -> empty folder). Normal same-size refreshes are untouched.
    void shrinkSparseContainers();
    void updateRecentHighlights(quint64 now, int maxAgeHours);
    // Sorted order of entries matching every filter except the live name
    // filter. The name filter is applied as a cheap pass over this already
    // sorted list, so typing never re-sorts the directory.
    void fillBaseOrder();
    void filterNameOrder();
    void sortOrder();
    void rebuildUnsafe(); // fill + sort + group rows, without emitting change signals (inside a reset)
    void buildDisplayRows();
    void buildDisplayRowsFor(const std::vector<std::uint32_t>& order, QList<DisplayRow>& rows,
                             ListingTotals& totals) const;
    // Emits minimal row insert/remove signals for a live name-filter change
    // and updates the display-row mapping, order and totals in place.
    void applyDisplayRows(QList<DisplayRow>&& newRows, std::vector<std::uint32_t>&& newOrder,
                          const ListingTotals& totals);
    void clearPendingRowWork();
    // Rebuilds m_rowByPath from the current display rows + directory.
    // Called by buildDisplayRows() (snapshot/filter/sort changes) and by
    // setDirectory(), so async-result lookups never use a stale index.
    void rebuildRowIndex();
    void scheduleChangeFlush();
    void flushPendingChanges();
    [[nodiscard]] QString groupTitleFor(std::uint32_t entryIndex) const;
    [[nodiscard]] int groupBucketFor(std::uint32_t entryIndex) const;
    [[nodiscard]] int compareGroupKeys(std::uint32_t lhs, std::uint32_t rhs) const noexcept;

    DirectorySnapshotPtr m_snapshot;
    QString m_directory;
    QString m_filter;
    NameFilter m_nameFilter;
    QString m_revealPathKey; // rowIndexKey of a transiently revealed entry (empty = none)
    bool m_showHidden = false;
    DirectorySizeService* m_directorySizes = nullptr;
    QSet<QString> m_cutPaths; // lowercased cleaned absolute paths
    class EntryInfoService* m_entryInfos = nullptr;
    class GitStatusService* m_gitStatuses = nullptr;
    std::vector<std::uint32_t> m_baseOrder; // sorted entries matching all filters except the name filter
    std::vector<std::uint32_t> m_order;     // filtered+sorted entry indices (no group rows)
    QList<DisplayRow> m_displayRows; // m_order expanded with group header rows when grouping
    QHash<QString, int> m_rowByPath; // joined absolute path -> display row (async result lookup)
    QSet<int> m_dirtySizeRows;
    QSet<int> m_dirtyInfoRows;
    QSet<int> m_dirtyHashRows;
    QSet<int> m_dirtyGitRows;
    QSet<QString> m_unavailableSizePaths; // rowIndexKey()s reported via sizeUnavailable()
    QTimer* m_changeFlushTimer = nullptr; // NOLINT: Qt-parented timer
    std::vector<char> m_nameKeyArena;
    std::vector<std::uint32_t> m_nameKeyOffsets; // entry index -> offset in m_nameKeyArena (+ sentinel)
    QList<SortKey> m_sortKeys{{NameColumn, Qt::AscendingOrder}};
    GroupMode m_groupMode = GroupMode::None;
    QStringList m_extensionFilter;
    std::uint32_t m_attributeRequired = 0;
    std::uint32_t m_attributeForbidden = 0;
    struct CompiledColorRule
    {
        QRegularExpression pattern;
        QBrush brush;
    };
    QList<CompiledColorRule> m_compiledColorRules;
    QTimer m_recentTimer;
    int m_recentMaxAgeHours = 0; // zero disables highlighting
    quint64 m_recentNow = 0;
    bool m_exactFileSizes = false;
    bool m_showCentury = true;
    bool m_dirBrackets = false;
    bool m_showUpEntry = false;
    // Per-entry caches, all indexed by snapshot entry index (so sorting the
    // display order never invalidates them). Rebuilt only on the events that
    // can change them, never from data().
    std::vector<QString> m_entryKeys;         // rowIndexKey(joinPath(dir, name)), exact case
    std::vector<std::uint8_t> m_cutFlags;
    std::vector<std::uint16_t> m_entryStyleIndex; // 0 = none, else 1 + index into m_entryStyles
    QList<QBrush> m_entryStyles;                 // brushes for color rules/tag colors
    // Tag annotation suffix per tagged entry ("Important, Work"), keyed by
    // snapshot entry index and built once per snapshot/style rebuild, so
    // data() never normalizes a path or consults FileTags per paint.
    QHash<std::uint32_t, QString> m_entryTagSuffixes;
    ListingTotals m_listingTotals;
};

// Migrations for view settings written before the Extension and Folder Size
// columns were removed. Folder sizes are now computed into the Size column,
// exactly like file sizes. Column numbering by generation:
//   original: Name=0, Extension=1, Size=2, Type=3, Modified=4, Attributes=5, FolderSize=6
//   after Extension removal (V2): Name=0, Size=1, Type=2, Modified=3, Attributes=4, FolderSize=5
//   five-column: Name=0, Size=1, Type=2, Modified=3, Attributes=4
//   current: the five above plus Owner=5, Version=6, Manufacturer=7, Hash=8, Count=9
// Maps an original-generation sort column to the current numbering; a sort by
// Extension becomes a sort by Type and a sort by Folder Size becomes a sort
// by Size, which preserves the user's intent.
[[nodiscard]] int migratedSortColumn(int oldSortColumn);

// Same for a V2-generation sort column (FolderSize=5 becomes Size). Values
// are clamped into the original five-column range.
[[nodiscard]] int migratedSortColumnV2(int oldSortColumn);

// Maps old persisted width lists (7 values with Extension at index 1, 6
// values with Folder Size last, or the five-column list) to the current
// ColumnCount-value list, padding with the default widths of the appended
// columns. A list that already has the current length passes through;
// anything else yields an empty list (caller falls back to defaults).
[[nodiscard]] QStringList migratedColumnWidths(const QStringList& oldWidths);

} // namespace fc
