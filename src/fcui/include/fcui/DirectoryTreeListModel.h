#pragma once

#include "fcwin/DirectoryReader.h"

#include <QAbstractItemModel>
#include <QFutureWatcher>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <cstdint>
#include <expected>
#include <memory>

namespace fc {

struct TreeListRootEntry
{
    QString name;
    bool isDirectory = false;
    std::int64_t modified = 0; // FILETIME ticks; 0 = unknown
};

// Tree model for the "tree in list" panel view. The top level is provided
// already loaded (from the panel snapshot); subdirectories are read
// asynchronously on first expansion, so the UI thread never touches the disk.
class DirectoryTreeListModel final : public QAbstractItemModel
{
    Q_OBJECT

public:
    explicit DirectoryTreeListModel(QObject* parent = nullptr);
    ~DirectoryTreeListModel() override;

    DirectoryTreeListModel(const DirectoryTreeListModel&) = delete;
    DirectoryTreeListModel& operator=(const DirectoryTreeListModel&) = delete;

    // Replaces the whole tree. Top-level entries come from the already-loaded
    // panel snapshot (name + kind), subdirectories load lazily on expand.
    void setRoot(const QString& rootPath, const QList<TreeListRootEntry>& topLevel);
    [[nodiscard]] QString rootPath() const;
    [[nodiscard]] QString pathForIndex(const QModelIndex& index) const;
    [[nodiscard]] bool isDirectoryIndex(const QModelIndex& index) const;

    [[nodiscard]] QModelIndex index(int row, int column, const QModelIndex& parent = {}) const override;
    [[nodiscard]] QModelIndex parent(const QModelIndex& child) const override;
    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] Qt::ItemFlags flags(const QModelIndex& index) const override;
    [[nodiscard]] bool hasChildren(const QModelIndex& parent = {}) const override;
    [[nodiscard]] bool canFetchMore(const QModelIndex& parent) const override;
    void fetchMore(const QModelIndex& parent) override;
    [[nodiscard]] QStringList mimeTypes() const override;
    [[nodiscard]] QMimeData* mimeData(const QModelIndexList& indexes) const override;
    [[nodiscard]] Qt::DropActions supportedDragActions() const override;

private:
    struct Node;
    using DirectoryResult = std::expected<DirectorySnapshotPtr, win::WinError>;
    using DirectoryWatcher = QFutureWatcher<DirectoryResult>;

    [[nodiscard]] Node* nodeFor(const QModelIndex& index) const;
    [[nodiscard]] QModelIndex indexForNode(const Node* node) const;
    void cancelWatchers();

    std::unique_ptr<Node> m_root;
    QHash<Node*, DirectoryWatcher*> m_watchers;
    quint64 m_generation = 0;
    bool m_highlightNewItems = false;
    int m_highlightMaxAgeHours = 24;
    QTimer m_highlightTimer;
    void reloadHighlightSettings();
    void refreshHighlights();
};

} // namespace fc
