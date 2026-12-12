#include "fcui/DirectoryTree.h"

#include "fcui/DirectoryTreeModel.h"

#include <QHeaderView>
#include <QSignalBlocker>

namespace fc {

DirectoryTree::DirectoryTree(QWidget* parent)
    : QTreeView(parent)
    , m_model(new DirectoryTreeModel(this))
{
    setModel(m_model);
    setHeaderHidden(true);
    setUniformRowHeights(true);
    setAnimated(false);
    setExpandsOnDoubleClick(false);
    setEditTriggers(QAbstractItemView::NoEditTriggers);

    connect(this, &QTreeView::activated, this, [this](const QModelIndex& index) {
        const QString path = index.data(Qt::UserRole).toString();
        if (!path.isEmpty())
        {
            emit pathActivated(path);
        }
    });
    // indexForPath() expands levels asynchronously; retry whenever rows arrive.
    connect(m_model, &QAbstractItemModel::rowsInserted, this, [this] { syncToPendingPath(); });
}

void DirectoryTree::setCurrentPath(const QString& path)
{
    m_pendingPath = path;
    syncToPendingPath();
}

void DirectoryTree::syncToPendingPath()
{
    if (m_pendingPath.isEmpty())
    {
        return;
    }
    // Keeps every drive root and its loaded subtree; only a drive that has
    // not been visited yet gets a new top-level root.
    m_model->ensureRootForPath(m_pendingPath);

    const QModelIndex index = m_model->indexForPath(m_pendingPath);
    if (!index.isValid())
    {
        return; // retried when the pending level finishes loading
    }
    m_pendingPath.clear();

    const QSignalBlocker blocker(this);
    for (QModelIndex parent = index.parent(); parent.isValid(); parent = parent.parent())
    {
        expand(parent);
    }
    setCurrentIndex(index);
    scrollTo(index, QAbstractItemView::EnsureVisible);
}

} // namespace fc
