#pragma once

#include "fccore/DirectorySnapshot.h"

#include <QAbstractTableModel>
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
        ColumnCount
    };

    explicit FileTableModel(QObject* parent = nullptr);

    void setSnapshot(DirectorySnapshotPtr snapshot);
    [[nodiscard]] DirectorySnapshotPtr snapshot() const noexcept;
    void setDirectory(const QString& directory);
    [[nodiscard]] QString directory() const;
    void setDirectorySizeService(class DirectorySizeService* service);
    void setFilter(const QString& filter);
    [[nodiscard]] QString filter() const;
    void setShowHidden(bool show);
    [[nodiscard]] bool showHidden() const;
    [[nodiscard]] QStringView nameView(const QModelIndex& index) const noexcept;
    [[nodiscard]] const Entry* entryAt(const QModelIndex& index) const noexcept;

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    [[nodiscard]] Qt::ItemFlags flags(const QModelIndex& index) const override;
    [[nodiscard]] QStringList mimeTypes() const override;
    [[nodiscard]] QMimeData* mimeData(const QModelIndexList& indexes) const override;
    [[nodiscard]] Qt::DropActions supportedDragActions() const override;
    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override;

private:
    [[nodiscard]] const Entry& entryForRow(int row) const noexcept;
    [[nodiscard]] std::string_view nameKey(std::uint32_t entryIndex) const noexcept;
    [[nodiscard]] int compareEntries(std::uint32_t lhs, std::uint32_t rhs, int column) const noexcept;
    [[nodiscard]] bool matchesFilter(std::uint32_t entryIndex) const;
    void buildNameKeys();
    void fillOrder();
    void sortOrder();
    void rebuildUnsafe(); // fill + sort without emitting change signals (inside a reset)

    DirectorySnapshotPtr m_snapshot;
    QString m_directory;
    QString m_filter;
    bool m_showHidden = false;
    DirectorySizeService* m_directorySizes = nullptr;
    std::vector<std::uint32_t> m_order;
    std::vector<char> m_nameKeyArena;
    std::vector<std::uint32_t> m_nameKeyOffsets; // entry index -> offset in m_nameKeyArena (+ sentinel)
    int m_sortColumn = NameColumn;
    Qt::SortOrder m_sortOrder = Qt::AscendingOrder;
};

// Migrations for view settings written before the Extension and Folder Size
// columns were removed. Folder sizes are now computed into the Size column,
// exactly like file sizes. Column numbering by generation:
//   original: Name=0, Extension=1, Size=2, Type=3, Modified=4, Attributes=5, FolderSize=6
//   after Extension removal (V2): Name=0, Size=1, Type=2, Modified=3, Attributes=4, FolderSize=5
//   current: Name=0, Size=1, Type=2, Modified=3, Attributes=4
// Maps an original-generation sort column to the current numbering; a sort by
// Extension becomes a sort by Type and a sort by Folder Size becomes a sort
// by Size, which preserves the user's intent.
[[nodiscard]] int migratedSortColumn(int oldSortColumn);

// Same for a V2-generation sort column (FolderSize=5 becomes Size).
[[nodiscard]] int migratedSortColumnV2(int oldSortColumn);

// Maps old persisted width lists (7 values with Extension at index 1, or
// 6 values with Folder Size last) to the current 5-value list. A list that
// already has the current length passes through; anything else yields an
// empty list (caller falls back to defaults).
[[nodiscard]] QStringList migratedColumnWidths(const QStringList& oldWidths);

} // namespace fc
