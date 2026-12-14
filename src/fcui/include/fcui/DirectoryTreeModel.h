#pragma once

#include <QAbstractItemModel>
#include <QIcon>
#include <QSet>
#include <QString>

#include <cstdint>
#include <memory>

namespace fc {

// Lazy directory tree. Children of a node are read asynchronously on first
// expansion (the UI thread never touches the disk), which also keeps network
// paths from freezing the window.
class DirectoryTreeModel final : public QAbstractItemModel
{
    Q_OBJECT

public:
    explicit DirectoryTreeModel(QObject* parent = nullptr);
    ~DirectoryTreeModel() override;

    DirectoryTreeModel(const DirectoryTreeModel&) = delete;
    DirectoryTreeModel& operator=(const DirectoryTreeModel&) = delete;

    // Adds the drive/UNC root for `path` as a new top-level child of the
    // dummy root if it is not present yet. Existing roots (and their loaded
    // subtrees) are kept, so switching drives never resets the model.
    void ensureRootForPath(const QString& path);
    // First drive root added to the tree, or empty when there is none.
    [[nodiscard]] QString rootPath() const;
    [[nodiscard]] QModelIndex indexForPath(const QString& path);
    // Paths that appeared this session (cleaned lowercased absolute):
    // the node itself and every ancestor folder paint red.
    void setAppearedPaths(const QSet<QString>& paths);

    [[nodiscard]] QModelIndex index(int row, int column, const QModelIndex& parent = {}) const override;
    [[nodiscard]] QModelIndex parent(const QModelIndex& child) const override;
    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] bool hasChildren(const QModelIndex& parent = {}) const override;
    [[nodiscard]] bool canFetchMore(const QModelIndex& parent) const override;
    void fetchMore(const QModelIndex& parent) override;

private:
    struct Node;

    [[nodiscard]] Node* nodeFor(const QModelIndex& index) const;
    [[nodiscard]] QModelIndex indexForNode(const Node* node) const;
    void reloadHighlightSettings();

    // Dummy parent of the drive roots; never exposed as an index itself.
    std::unique_ptr<Node> m_root;
    quint64 m_generation = 0;

    mutable QIcon m_folderIcon;
    mutable bool m_folderIconLoaded = false;

    bool m_highlightNewItems = false;
    std::int64_t m_highlightThresholdTicks = 0; // FILETIME ticks; creation >= threshold is "new"
    QSet<QString> m_appearedPaths; // cleaned lowercased absolute paths that appeared this session
    void emitAllNodesChanged();

    // Deepest prefix resolved by the last indexForPath() walk. Nodes are
    // never removed individually and roots are only appended, so the cached
    // node stays valid for the model's lifetime.
    QString m_walkCachePath;
    Node* m_walkCacheNode = nullptr;
};

} // namespace fc
