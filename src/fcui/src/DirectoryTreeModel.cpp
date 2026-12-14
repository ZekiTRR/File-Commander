#include "fcui/DirectoryTreeModel.h"

#include "fccore/NaturalCompare.h"
#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fccore/TimeUtils.h"
#include "fcwin/DirectoryReader.h"

#include <QApplication>
#include <QBrush>
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QStyle>
#include <QtConcurrentRun>

#include <algorithm>
#include <cstdint>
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
    std::int64_t creation = 0; // FILETIME ticks; 0 = unknown (drive roots)
};

namespace {

using DirectoryResult = std::expected<DirectorySnapshotPtr, win::WinError>;

} // namespace

DirectoryTreeModel::DirectoryTreeModel(QObject* parent)
    : QAbstractItemModel(parent)
    , m_root(std::make_unique<Node>())
{
    reloadHighlightSettings();
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key == QStringLiteral("view/highlightNewItems")
            || key == QStringLiteral("view/highlightNewMaxAgeHours"))
        {
            reloadHighlightSettings();
        }
    });
}

void DirectoryTreeModel::reloadHighlightSettings()
{
    const bool enabled = Settings::instance().value(QStringLiteral("view/highlightNewItems"), true).toBool();
    const int hours = std::clamp(
        Settings::instance().value(QStringLiteral("view/highlightNewMaxAgeHours"), 24).toInt(), 1, 8760);
    const std::int64_t threshold =
        dateTimeToFileTime(QDateTime::currentDateTimeUtc().addSecs(-static_cast<qint64>(hours) * 3600));
    if (enabled == m_highlightNewItems && threshold == m_highlightThresholdTicks)
    {
        return;
    }
    m_highlightNewItems = enabled;
    m_highlightThresholdTicks = threshold;
    emitAllNodesChanged();
}

void DirectoryTreeModel::emitAllNodesChanged()
{
    // Rare user action: repaint every node so ForegroundRole picks the new
    // setting up immediately.
    std::vector<Node*> stack{m_root.get()};
    while (!stack.empty())
    {
        Node* node = stack.back();
        stack.pop_back();
        if (node == nullptr)
        {
            continue;
        }
        if (node != m_root.get())
        {
            const QModelIndex nodeIndex = indexForNode(node);
            if (nodeIndex.isValid())
            {
                emit dataChanged(nodeIndex, nodeIndex);
            }
        }
        for (const auto& child : node->children)
        {
            stack.push_back(child.get());
        }
    }
}

void DirectoryTreeModel::setAppearedPaths(const QSet<QString>& paths)
{
    QSet<QString> normalized;
    normalized.reserve(paths.size());
    for (const QString& path : paths)
    {
        normalized.insert(QDir::cleanPath(path).toLower());
    }
    if (normalized == m_appearedPaths)
    {
        return;
    }
    m_appearedPaths = std::move(normalized);
    emitAllNodesChanged();
}

DirectoryTreeModel::~DirectoryTreeModel()
{
    ++m_generation; // pending watchers become stale
}

void DirectoryTreeModel::ensureRootForPath(const QString& path)
{
    if (path.isEmpty())
    {
        return;
    }
    const QString rootPath = rootPathOf(path);
    // Drive roots are never removed (only appended), so an existing root
    // keeps its loaded subtree and the walk cache stays valid.
    for (const auto& child : m_root->children)
    {
        if (QString::compare(child->path, rootPath, Qt::CaseInsensitive) == 0)
        {
            return;
        }
    }

    auto child = std::make_unique<Node>();
    child->path = rootPath;
    child->name = QFileInfo(rootPath).fileName();
    if (child->name.isEmpty())
    {
        child->name = QDir::toNativeSeparators(rootPath);
    }
    child->parent = m_root.get();
    child->creation = 0;

    const int row = static_cast<int>(m_root->children.size());
    beginInsertRows({}, row, row);
    m_root->children.push_back(std::move(child));
    endInsertRows();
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
        if (!m_folderIconLoaded)
        {
            m_folderIconLoaded = true;
            if (QApplication::style() != nullptr)
            {
                m_folderIcon = QApplication::style()->standardIcon(QStyle::SP_DirIcon);
            }
        }
        return m_folderIcon;
    case Qt::ForegroundRole:
    {
        if (m_highlightNewItems && node->creation > 0 && node->creation >= m_highlightThresholdTicks)
        {
            return QBrush(QColor(255, 0, 0));
        }
        // Appeared this session: the node itself and every ancestor folder.
        if (!m_appearedPaths.isEmpty() && !node->path.isEmpty())
        {
            const QString nodePath = QDir::cleanPath(node->path).toLower();
            const QString prefix = nodePath + u'/';
            for (const QString& appeared : m_appearedPaths)
            {
                if (appeared == nodePath || appeared.startsWith(prefix))
                {
                    return QBrush(QColor(255, 0, 0));
                }
            }
        }
        return {};
    }
    case Qt::UserRole:
        return node->path;
    default:
        return {};
    }
}

bool DirectoryTreeModel::hasChildren(const QModelIndex& parent) const
{
    if (!parent.isValid())
    {
        return !m_root->children.empty();
    }
    const Node* node = nodeFor(parent);
    if (!node->populated)
    {
        return true; // unknown yet: show the expander, the fetch may find none
    }
    return !node->children.empty();
}

bool DirectoryTreeModel::canFetchMore(const QModelIndex& parent) const
{
    // The dummy root is never fetched: its children are the drive
    // roots, added by ensureRootForPath(). Fetching it would replace
    // them (deleting live root nodes other watchers point at).
    if (!parent.isValid())
    {
        return false;
    }
    const Node* node = nodeFor(parent);
    return !node->populated && !node->loading;
}

void DirectoryTreeModel::fetchMore(const QModelIndex& parent)
{
    if (!parent.isValid())
    {
        return;
    }
    Node* node = nodeFor(parent);
    if (node == nullptr || node->populated || node->loading)
    {
        return;
    }
    node->loading = true;
    const QString path = node->path;
    const quint64 generation = m_generation;

    auto* watcher = new QFutureWatcher<DirectoryResult>(this);
    // Invariant: Node objects are heap-stable (owned via unique_ptr in the
    // parent's children vector), are never removed individually and drive
    // roots are only appended, and the model is never reset. So while the
    // generation is unchanged the captured pointer stays valid; the
    // generation check must run before it is dereferenced.
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, node, generation] {
        watcher->deleteLater();
        if (generation != m_generation)
        {
            return;
        }
        Node* target = node;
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
            child->creation = entry.times.creation;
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

QModelIndex DirectoryTreeModel::indexForPath(const QString& path)
{
    if (m_root == nullptr || m_root->children.empty() || path.isEmpty())
    {
        return {};
    }
    const QString normalized = QDir::cleanPath(QDir::fromNativeSeparators(path));
    const QString rootPath = rootPathOf(normalized);

    int rootRow = -1;
    for (int i = 0; i < static_cast<int>(m_root->children.size()); ++i)
    {
        if (QString::compare(m_root->children[static_cast<std::size_t>(i)]->path, rootPath, Qt::CaseInsensitive) == 0)
        {
            rootRow = i;
            break;
        }
    }
    if (rootRow < 0)
    {
        return {};
    }

    QModelIndex current = index(rootRow, 0, {});
    QString remaining = normalized.size() >= rootPath.size() ? normalized.mid(rootPath.size()) : QString{};

    // Continuation cache: when the previous walk resolved a prefix of this
    // path, resume at that node instead of re-walking from the drive root on
    // every rowsInserted retry. Separator-aware so "C:/foo" is not treated
    // as a prefix of "C:/foobar".
    if (m_walkCacheNode != nullptr && !m_walkCachePath.isEmpty() && normalized.size() >= m_walkCachePath.size()
        && QString::compare(normalized.left(m_walkCachePath.size()), m_walkCachePath, Qt::CaseInsensitive) == 0
        && (normalized.size() == m_walkCachePath.size() || m_walkCachePath.endsWith(u'/')
            || normalized[m_walkCachePath.size()] == u'/'))
    {
        const QModelIndex cachedIndex = indexForNode(m_walkCacheNode);
        if (cachedIndex.isValid())
        {
            current = cachedIndex;
            remaining = normalized.mid(m_walkCachePath.size());
        }
        else
        {
            m_walkCacheNode = nullptr;
            m_walkCachePath.clear();
        }
    }

    const QStringList parts = remaining.split(u'/', Qt::SkipEmptyParts);
    for (const QString& part : parts)
    {
        if (!current.isValid())
        {
            return {};
        }
        Node* node = nodeFor(current);
        if (canFetchMore(current))
        {
            // Cache the deepest fetched prefix so the rowsInserted retry
            // resumes here instead of starting over.
            m_walkCachePath = node->path;
            m_walkCacheNode = node;
            fetchMore(current); // asynchronous: the caller retries on rowsInserted
            return {};
        }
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
            m_walkCachePath = node->path;
            m_walkCacheNode = node;
            return {};
        }
        current = index(row, 0, current);
        Node* childNode = nodeFor(current);
        m_walkCachePath = childNode->path;
        m_walkCacheNode = childNode;
    }
    return current;
}

} // namespace fc
