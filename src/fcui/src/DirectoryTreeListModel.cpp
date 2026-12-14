#include "fcui/DirectoryTreeListModel.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fccore/TimeUtils.h"
#include "fcwin/DirectoryReader.h"

#include <QApplication>
#include <QBrush>
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QIcon>
#include <QMimeData>
#include <QStyle>
#include <QUrl>
#include <QtConcurrentRun>

#include <expected>
#include <memory>
#include <utility>
#include <vector>

namespace fc {

struct DirectoryTreeListModel::Node
{
    QString name;
    QString path;
    Node* parent = nullptr;
    std::vector<std::unique_ptr<Node>> children;
    std::size_t row = 0; // position in parent->children, for O(1) parent()
    bool isDirectory = false;
    bool loaded = false;
    bool loading = false;
    std::int64_t creation = 0; // FILETIME ticks; 0 = unknown
};

namespace {

using DirectoryResult = std::expected<DirectorySnapshotPtr, win::WinError>;

bool isDotName(QStringView name)
{
    return name == u"." || name == u"..";
}

const QIcon& folderIcon()
{
    static const QIcon icon = [] {
        QStyle* style = QApplication::style();
        return style != nullptr ? style->standardIcon(QStyle::SP_DirIcon) : QIcon{};
    }();
    return icon;
}

const QIcon& fileIcon()
{
    static const QIcon icon = [] {
        QStyle* style = QApplication::style();
        return style != nullptr ? style->standardIcon(QStyle::SP_FileIcon) : QIcon{};
    }();
    return icon;
}

} // namespace

DirectoryTreeListModel::DirectoryTreeListModel(QObject* parent)
    : QAbstractItemModel(parent)
    , m_root(std::make_unique<Node>())
{
    m_root->isDirectory = true;
    m_root->loaded = true;
    reloadHighlightSettings();
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key == QStringLiteral("view/highlightNewItems")
            || key == QStringLiteral("view/highlightNewMaxAgeHours"))
        {
            reloadHighlightSettings();
        }
    });
}

void DirectoryTreeListModel::reloadHighlightSettings()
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

void DirectoryTreeListModel::setAppearedPaths(const QSet<QString>& paths)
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

DirectoryTreeListModel::~DirectoryTreeListModel()
{
    ++m_generation; // pending watchers become stale
    cancelWatchers();
}

void DirectoryTreeListModel::cancelWatchers()
{
    for (DirectoryWatcher* watcher : m_watchers)
    {
        // Disconnect first: a finished signal already queued for this model
        // must not run against nodes that setRoot() is about to free.
        disconnect(watcher, nullptr, this, nullptr);
        watcher->deleteLater();
    }
    m_watchers.clear();
}

void DirectoryTreeListModel::setRoot(const QString& rootPath, const QList<TreeListRootEntry>& topLevel)
{
    beginResetModel();
    ++m_generation;
    cancelWatchers(); // before the old tree (and its Node* keys) is freed

    m_root = std::make_unique<Node>();
    m_root->path = rootPath;
    m_root->isDirectory = true;
    m_root->loaded = true;
    m_root->children.reserve(static_cast<std::size_t>(topLevel.size()));
    for (const TreeListRootEntry& entry : topLevel)
    {
        if (entry.name.isEmpty() || isDotName(entry.name))
        {
            continue;
        }
        auto child = std::make_unique<Node>();
        child->name = entry.name;
        child->path = joinPath(rootPath, entry.name);
        child->parent = m_root.get();
        child->isDirectory = entry.isDirectory;
        child->creation = entry.creation;
        child->loaded = !entry.isDirectory; // files are never fetched
        child->row = m_root->children.size();
        m_root->children.push_back(std::move(child));
    }
    endResetModel();
}

QString DirectoryTreeListModel::rootPath() const
{
    return m_root != nullptr ? m_root->path : QString{};
}

DirectoryTreeListModel::Node* DirectoryTreeListModel::nodeFor(const QModelIndex& index) const
{
    return index.isValid() ? static_cast<Node*>(index.internalPointer()) : m_root.get();
}

QModelIndex DirectoryTreeListModel::indexForNode(const Node* node) const
{
    if (node == nullptr || node->parent == nullptr)
    {
        return {};
    }
    // Qt calls parent() for every index; row is maintained on insertion, so
    // this is O(1) instead of scanning all siblings.
    return createIndex(static_cast<int>(node->row), 0, const_cast<Node*>(node));
}

QString DirectoryTreeListModel::pathForIndex(const QModelIndex& index) const
{
    if (!index.isValid())
    {
        return {};
    }
    const Node* node = nodeFor(index);
    return node != nullptr ? node->path : QString{};
}

bool DirectoryTreeListModel::isDirectoryIndex(const QModelIndex& index) const
{
    if (!index.isValid())
    {
        return false;
    }
    const Node* node = nodeFor(index);
    return node != nullptr && node->isDirectory;
}

QModelIndex DirectoryTreeListModel::index(int row, int column, const QModelIndex& parent) const
{
    if (!hasIndex(row, column, parent))
    {
        return {};
    }
    Node* parentNode = nodeFor(parent);
    if (parentNode == nullptr || row < 0 || static_cast<std::size_t>(row) >= parentNode->children.size())
    {
        return {};
    }
    return createIndex(row, column, parentNode->children[static_cast<std::size_t>(row)].get());
}

QModelIndex DirectoryTreeListModel::parent(const QModelIndex& child) const
{
    if (!child.isValid())
    {
        return {};
    }
    const Node* node = nodeFor(child);
    return node != nullptr ? indexForNode(node->parent) : QModelIndex{};
}

int DirectoryTreeListModel::rowCount(const QModelIndex& parent) const
{
    if (parent.column() > 0)
    {
        return 0;
    }
    const Node* node = nodeFor(parent);
    return node != nullptr ? static_cast<int>(node->children.size()) : 0;
}

int DirectoryTreeListModel::columnCount(const QModelIndex&) const
{
    return 1;
}

QVariant DirectoryTreeListModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid())
    {
        return {};
    }
    const Node* node = nodeFor(index);
    if (node == nullptr)
    {
        return {};
    }
    switch (role)
    {
    case Qt::DisplayRole:
        return node->name;
    case Qt::ToolTipRole:
        return QDir::toNativeSeparators(node->path);
    case Qt::DecorationRole:
        return node->isDirectory ? folderIcon() : fileIcon();
    case Qt::ForegroundRole:
    {
        if (m_highlightNewItems && node->creation > 0 && node->creation >= m_highlightThresholdTicks)
        {
            return QBrush(QColor(255, 0, 0));
        }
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
    default:
        return {};
    }
}

Qt::ItemFlags DirectoryTreeListModel::flags(const QModelIndex& index) const
{
    if (!index.isValid() || nodeFor(index) == nullptr)
    {
        return Qt::NoItemFlags;
    }
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled;
}

bool DirectoryTreeListModel::hasChildren(const QModelIndex& parent) const
{
    if (!parent.isValid())
    {
        return m_root != nullptr && !m_root->children.empty();
    }
    const Node* node = nodeFor(parent);
    if (node == nullptr || !node->isDirectory)
    {
        return false;
    }
    return !node->loaded || !node->children.empty();
}

bool DirectoryTreeListModel::canFetchMore(const QModelIndex& parent) const
{
    if (!parent.isValid())
    {
        return false;
    }
    Node* node = nodeFor(parent);
    return node != nullptr && node->isDirectory && !node->loaded && !node->loading && !m_watchers.contains(node);
}

void DirectoryTreeListModel::fetchMore(const QModelIndex& parent)
{
    if (!parent.isValid())
    {
        return;
    }
    Node* node = nodeFor(parent);
    if (node == nullptr || !node->isDirectory || node->loaded || node->loading || m_watchers.contains(node))
    {
        return;
    }
    node->loading = true;
    const QString path = node->path;
    const quint64 generation = m_generation;

    auto* watcher = new QFutureWatcher<DirectoryResult>(this);
    m_watchers.insert(node, watcher);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, node, generation] {
        // Do not dereference watcher before this check: setRoot() may have
        // disconnected and deleteLater()'d it, and freed node, already.
        if (generation != m_generation || m_watchers.value(node) != watcher)
        {
            return;
        }
        m_watchers.remove(node);
        const DirectoryResult result = watcher->result();
        watcher->deleteLater();

        node->loading = false;
        node->loaded = true;
        const QModelIndex parentIndex = indexForNode(node);
        if (!result)
        {
            emit dataChanged(parentIndex, parentIndex);
            return;
        }

        std::vector<std::unique_ptr<Node>> children;
        const DirectorySnapshotPtr snapshot = *result;
        for (const Entry& entry : snapshot->entries())
        {
            const QStringView name = snapshot->name(entry);
            if (name.isEmpty() || isDotName(name))
            {
                continue;
            }
            auto child = std::make_unique<Node>();
            child->name = name.toString();
            child->path = joinPath(node->path, child->name);
            child->parent = node;
            child->isDirectory = entry.isDirectory();
            child->creation = entry.times.creation;
            child->loaded = !child->isDirectory; // files are never fetched
            child->row = children.size();
            children.push_back(std::move(child));
        }

        if (children.empty())
        {
            emit dataChanged(parentIndex, parentIndex);
            return;
        }
        beginInsertRows(parentIndex, 0, static_cast<int>(children.size()) - 1);
        node->children = std::move(children);
        endInsertRows();
    });
    watcher->setFuture(QtConcurrent::run(&win::readDirectory, path));
}

QStringList DirectoryTreeListModel::mimeTypes() const
{
    return {QStringLiteral("text/uri-list")};
}

QMimeData* DirectoryTreeListModel::mimeData(const QModelIndexList& indexes) const
{
    QList<QUrl> urls;
    urls.reserve(indexes.size());
    for (const QModelIndex& index : indexes)
    {
        if (!index.isValid() || index.column() != 0)
        {
            continue;
        }
        const QString path = pathForIndex(index);
        if (path.isEmpty())
        {
            continue;
        }
        urls.append(QUrl::fromLocalFile(QDir::toNativeSeparators(path)));
    }
    if (urls.isEmpty())
    {
        return nullptr;
    }
    auto* mimeData = new QMimeData();
    mimeData->setUrls(urls);
    return mimeData;
}

Qt::DropActions DirectoryTreeListModel::supportedDragActions() const
{
    return Qt::CopyAction | Qt::MoveAction;
}

} // namespace fc
