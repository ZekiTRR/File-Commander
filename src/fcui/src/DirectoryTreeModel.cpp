#include "fcui/DirectoryTreeModel.h"

#include "fccore/NaturalCompare.h"
#include "fccore/PathUtils.h"
#include "fcwin/DirectoryReader.h"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QStyle>
#include <QtConcurrentRun>

#include <algorithm>
#include <expected>
#include <vector>

namespace fc {

struct DirectoryTreeModel::Node
{
    QString path;
    QString name;
    Node* parent = nullptr;
    std::vector<std::unique_ptr<Node>> children;
    bool populated = false;
    bool loading = false;
};

namespace {

using DirectoryResult = std::expected<DirectorySnapshotPtr, win::WinError>;

} // namespace

DirectoryTreeModel::DirectoryTreeModel(QObject* parent)
    : QAbstractItemModel(parent)
    , m_root(std::make_unique<Node>())
{
}

DirectoryTreeModel::~DirectoryTreeModel()
{
    ++m_generation; // pending watchers become stale
}

void DirectoryTreeModel::setRootPath(const QString& path)
{
    beginResetModel();
    ++m_generation;
    m_root = std::make_unique<Node>();
    m_root->path = path;
    m_root->name = path;

    auto child = std::make_unique<Node>();
    child->path = path;
    child->name = QFileInfo(path).fileName();
    if (child->name.isEmpty())
    {
        child->name = QDir::toNativeSeparators(path);
    }
    child->parent = m_root.get();
    m_root->children.push_back(std::move(child));
    endResetModel();
}

QString DirectoryTreeModel::rootPath() const
{
    if (m_root == nullptr || m_root->children.empty())
    {
        return {};
    }
    return m_root->children.front()->path;
}

DirectoryTreeModel::Node* DirectoryTreeModel::nodeFor(const QModelIndex& index) const
{
    return index.isValid() ? static_cast<Node*>(index.internalPointer()) : m_root.get();
}

QModelIndex DirectoryTreeModel::indexForNode(const Node* node) const
{
    if (node == nullptr || node->parent == nullptr)
    {
        return {};
    }
    const auto& siblings = node->parent->children;
    for (std::size_t row = 0; row < siblings.size(); ++row)
    {
        if (siblings[row].get() == node)
        {
            return createIndex(static_cast<int>(row), 0, const_cast<Node*>(node));
        }
    }
    return {};
}

QModelIndex DirectoryTreeModel::index(int row, int column, const QModelIndex& parent) const
{
    if (!hasIndex(row, column, parent))
    {
        return {};
    }
    Node* parentNode = nodeFor(parent);
    if (row < 0 || static_cast<std::size_t>(row) >= parentNode->children.size())
    {
        return {};
    }
    return createIndex(row, column, parentNode->children[static_cast<std::size_t>(row)].get());
}

QModelIndex DirectoryTreeModel::parent(const QModelIndex& child) const
{
    if (!child.isValid())
    {
        return {};
    }
    const Node* node = nodeFor(child);
    return indexForNode(node->parent);
}

int DirectoryTreeModel::rowCount(const QModelIndex& parent) const
{
    if (parent.column() > 0)
    {
        return 0;
    }
    return static_cast<int>(nodeFor(parent)->children.size());
}

int DirectoryTreeModel::columnCount(const QModelIndex&) const
{
    return 1;
}

QVariant DirectoryTreeModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid())
    {
        return {};
    }
    const Node* node = nodeFor(index);
    switch (role)
    {
    case Qt::DisplayRole:
        return node->name;
    case Qt::DecorationRole:
        return QApplication::style()->standardIcon(QStyle::SP_DirIcon);
    case Qt::UserRole:
        return node->path;
    default:
        return {};
    }
}

bool DirectoryTreeModel::hasChildren(const QModelIndex& parent) const
{
    const Node* node = nodeFor(parent);
    if (!node->populated)
    {
        return true; // unknown yet: show the expander, the fetch may find none
    }
    return !node->children.empty();
}

bool DirectoryTreeModel::canFetchMore(const QModelIndex& parent) const
{
    const Node* node = nodeFor(parent);
    return !node->populated && !node->loading;
}

void DirectoryTreeModel::fetchMore(const QModelIndex& parent)
{
    Node* node = nodeFor(parent);
    if (node == nullptr || node->populated || node->loading)
    {
        return;
    }
    node->loading = true;
    const QString path = node->path;
    const quint64 generation = m_generation;

    auto* watcher = new QFutureWatcher<DirectoryResult>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, path, generation] {
        watcher->deleteLater();
        if (generation != m_generation)
        {
            return;
        }
        Node* target = findNode(path);
        if (target == nullptr)
        {
            return;
        }
        target->loading = false;
        target->populated = true;

        const DirectoryResult result = watcher->result();
        if (!result)
        {
            emit dataChanged(indexForNode(target), indexForNode(target));
            return;
        }

        std::vector<std::unique_ptr<Node>> children;
        for (const Entry& entry : (*result)->entries())
        {
            if (entry.kind != EntryKind::Directory)
            {
                continue; // skip files and reparse points (avoids junction cycles)
            }
            auto child = std::make_unique<Node>();
            child->name = (*result)->name(entry).toString();
            child->path = joinPath(target->path, child->name);
            child->parent = target;
            children.push_back(std::move(child));
        }
        std::ranges::sort(children, [](const auto& lhs, const auto& rhs) {
            return naturalCompare(lhs->name, rhs->name) < 0;
        });

        if (!children.empty())
        {
            const QModelIndex parentIndex = indexForNode(target);
            beginInsertRows(parentIndex, 0, static_cast<int>(children.size()) - 1);
            target->children = std::move(children);
            endInsertRows();
        }
        else
        {
            emit dataChanged(indexForNode(target), indexForNode(target));
        }
    });
    watcher->setFuture(QtConcurrent::run(&win::readDirectory, path));
}

DirectoryTreeModel::Node* DirectoryTreeModel::findNode(const QString& path) const
{
    std::vector<Node*> stack{m_root.get()};
    while (!stack.empty())
    {
        Node* node = stack.back();
        stack.pop_back();
        if (QString::compare(node->path, path, Qt::CaseInsensitive) == 0)
        {
            return node;
        }
        for (const auto& child : node->children)
        {
            stack.push_back(child.get());
        }
    }
    return nullptr;
}

QModelIndex DirectoryTreeModel::indexForPath(const QString& path)
{
    if (m_root == nullptr || m_root->children.empty())
    {
        return {};
    }
    const QString normalized = QDir::cleanPath(QDir::fromNativeSeparators(path));
    const QString root = m_root->children.front()->path;
    if (!normalized.startsWith(root, Qt::CaseInsensitive))
    {
        return {};
    }

    QModelIndex current = index(0, 0, {});
    const QStringList parts = normalized.mid(root.size()).split(u'/', Qt::SkipEmptyParts);
    for (const QString& part : parts)
    {
        if (!current.isValid())
        {
            return {};
        }
        if (canFetchMore(current))
        {
            fetchMore(current); // asynchronous: the caller retries on rowsInserted
            return {};
        }
        const Node* node = nodeFor(current);
        int row = -1;
        for (int i = 0; i < static_cast<int>(node->children.size()); ++i)
        {
            if (node->children[static_cast<std::size_t>(i)]->name.compare(part, Qt::CaseInsensitive) == 0)
            {
                row = i;
                break;
            }
        }
        if (row < 0)
        {
            return {};
        }
        current = index(row, 0, current);
    }
    return current;
}

} // namespace fc
