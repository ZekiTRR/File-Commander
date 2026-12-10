#pragma once

#include <QAbstractItemModel>
#include <QString>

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

    void setRootPath(const QString& path);
    [[nodiscard]] QString rootPath() const;
    [[nodiscard]] QModelIndex indexForPath(const QString& path);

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
    [[nodiscard]] Node* findNode(const QString& path) const;

    std::unique_ptr<Node> m_root;
    quint64 m_generation = 0;
};

} // namespace fc
