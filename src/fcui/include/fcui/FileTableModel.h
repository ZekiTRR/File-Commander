#pragma once

#include "fccore/DirectorySnapshot.h"

#include <QAbstractTableModel>
#include <QString>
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
        ExtensionColumn,
        SizeColumn,
        TypeColumn,
        ModifiedColumn,
        AttributesColumn,
        FolderSizeColumn,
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

} // namespace fc
