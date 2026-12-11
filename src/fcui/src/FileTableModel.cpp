#include "fcui/FileTableModel.h"

#include "fccore/NameUtils.h"
#include "fccore/NaturalCompare.h"
#include "fccore/PathUtils.h"
#include "fccore/TimeUtils.h"
#include "fcui/DirectorySizeService.h"

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QIcon>
#include <QMimeData>
#include <QStyle>
#include <QUrl>

#include <algorithm>
#include <array>
#include <execution>
#include <limits>
#include <numeric>

namespace fc {
namespace {

// Mirror of the FILE_ATTRIBUTE_* values we display; kept local so the UI
// layer does not include windows.h.
constexpr std::uint32_t attributeDirectory = 0x00000010;
constexpr std::uint32_t attributeArchive = 0x00000020;
constexpr std::uint32_t attributeReadOnly = 0x00000001;
constexpr std::uint32_t attributeHidden = 0x00000002;
constexpr std::uint32_t attributeSystem = 0x00000004;
constexpr std::uint32_t attributeTemporary = 0x00000100;
constexpr std::uint32_t attributeReparsePoint = 0x00000400;
constexpr std::uint32_t attributeCompressed = 0x00000800;
constexpr std::uint32_t attributeOffline = 0x00001000;
constexpr std::uint32_t attributeEncrypted = 0x00004000;

constexpr std::size_t parallelSortThreshold = 10000;

QString formatSize(std::uint64_t bytes)
{
    constexpr std::array<const char*, 5> unitNames{"B", "KB", "MB", "GB", "TB"};
    if (bytes < 1024)
    {
        return QString::number(bytes) + QStringLiteral(" B");
    }
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit + 1 < static_cast<int>(unitNames.size()))
    {
        value /= 1024.0;
        ++unit;
    }
    return QString::number(value, 'f', 1) + u' ' + QLatin1String(unitNames[static_cast<std::size_t>(unit)]);
}

QString typeText(const Entry& entry, QStringView name)
{
    if (entry.isDirectory())
    {
        return QCoreApplication::translate("FileTableModel", "Folder");
    }
    const QStringView extension = extensionOf(name);
    if (extension.isEmpty())
    {
        return QCoreApplication::translate("FileTableModel", "File");
    }
    return extension.toString().toUpper() + u' ' + QCoreApplication::translate("FileTableModel", "File");
}

QString attributesText(std::uint32_t attributes)
{
    QString text;
    const auto appendFlag = [&text](char16_t flag, std::uint32_t mask, std::uint32_t value) {
        if ((value & mask) != 0)
        {
            text.append(QChar(flag));
        }
    };
    appendFlag(u'D', attributeDirectory, attributes);
    appendFlag(u'R', attributeReadOnly, attributes);
    appendFlag(u'H', attributeHidden, attributes);
    appendFlag(u'S', attributeSystem, attributes);
    appendFlag(u'A', attributeArchive, attributes);
    appendFlag(u'T', attributeTemporary, attributes);
    appendFlag(u'P', attributeReparsePoint, attributes);
    appendFlag(u'C', attributeCompressed, attributes);
    appendFlag(u'O', attributeOffline, attributes);
    appendFlag(u'E', attributeEncrypted, attributes);
    return text;
}

const QIcon& folderIcon()
{
    static const QIcon icon = QApplication::style()->standardIcon(QStyle::SP_DirIcon);
    return icon;
}

const QIcon& fileIcon()
{
    static const QIcon icon = QApplication::style()->standardIcon(QStyle::SP_FileIcon);
    return icon;
}

} // namespace

FileTableModel::FileTableModel(QObject* parent)
    : QAbstractTableModel(parent)
{
}

void FileTableModel::setSnapshot(DirectorySnapshotPtr snapshot)
{
    beginResetModel();
    m_snapshot = std::move(snapshot);
    buildNameKeys();
    rebuildUnsafe();
    endResetModel();
}

DirectorySnapshotPtr FileTableModel::snapshot() const noexcept
{
    return m_snapshot;
}

void FileTableModel::setDirectory(const QString& directory)
{
    m_directory = directory;
}

QString FileTableModel::directory() const
{
    return m_directory;
}

void FileTableModel::setDirectorySizeService(DirectorySizeService* service)
{
    if (m_directorySizes == service)
    {
        return;
    }
    if (m_directorySizes != nullptr)
    {
        disconnect(m_directorySizes, nullptr, this, nullptr);
    }
    m_directorySizes = service;
    if (m_directorySizes == nullptr)
    {
        return;
    }
    connect(m_directorySizes, &DirectorySizeService::sizeReady, this, [this](const QString& path, quint64) {
        for (int row = 0; row < static_cast<int>(m_order.size()); ++row)
        {
            const Entry& entry = entryForRow(row);
            if (entry.isDirectory() && joinPath(m_directory, m_snapshot->name(entry).toString()) == path)
            {
                const QModelIndex changed = index(row, SizeColumn);
                emit dataChanged(changed, changed);
                break;
            }
        }
    });
}

void FileTableModel::setFilter(const QString& filter)
{
    if (m_filter == filter)
    {
        return;
    }
    beginResetModel();
    m_filter = filter;
    rebuildUnsafe();
    endResetModel();
}

QString FileTableModel::filter() const
{
    return m_filter;
}

void FileTableModel::setShowHidden(bool show)
{
    if (m_showHidden == show)
    {
        return;
    }
    beginResetModel();
    m_showHidden = show;
    rebuildUnsafe();
    endResetModel();
}

bool FileTableModel::showHidden() const
{
    return m_showHidden;
}

bool FileTableModel::matchesFilter(std::uint32_t entryIndex) const
{
    const Entry& entry = m_snapshot->entries()[entryIndex];
    if (!m_showHidden && (entry.attributes & attributeHidden) != 0)
    {
        return false;
    }
    if (m_filter.isEmpty())
    {
        return true;
    }
    return m_snapshot->name(entry).contains(QStringView(m_filter), Qt::CaseInsensitive);
}

void FileTableModel::fillOrder()
{
    m_order.clear();
    if (m_snapshot == nullptr)
    {
        return;
    }
    m_order.reserve(m_snapshot->size());
    for (std::uint32_t index = 0; index < static_cast<std::uint32_t>(m_snapshot->size()); ++index)
    {
        if (matchesFilter(index))
        {
            m_order.push_back(index);
        }
    }
}

void FileTableModel::buildNameKeys()
{
    m_nameKeyArena.clear();
    m_nameKeyOffsets.clear();
    if (m_snapshot == nullptr)
    {
        return;
    }
    m_nameKeyOffsets.reserve(m_snapshot->size() + 1);
    m_nameKeyOffsets.push_back(0);
    std::string key;
    for (std::size_t i = 0; i < m_snapshot->size(); ++i)
    {
        key.clear();
        appendNaturalKey(m_snapshot->nameAt(i), key);
        m_nameKeyArena.insert(m_nameKeyArena.end(), key.begin(), key.end());
        m_nameKeyOffsets.push_back(static_cast<std::uint32_t>(m_nameKeyArena.size()));
    }
}

std::string_view FileTableModel::nameKey(std::uint32_t entryIndex) const noexcept
{
    const std::uint32_t begin = m_nameKeyOffsets[entryIndex];
    const std::uint32_t end = m_nameKeyOffsets[entryIndex + 1];
    return std::string_view(m_nameKeyArena.data() + begin, end - begin);
}

void FileTableModel::sortOrder()
{
    if (m_order.size() < 2)
    {
        return;
    }

    const auto compare = [this](std::uint32_t lhs, std::uint32_t rhs) {
        const Entry& lhsEntry = m_snapshot->entries()[lhs];
        const Entry& rhsEntry = m_snapshot->entries()[rhs];
        if (lhsEntry.isDirectory() != rhsEntry.isDirectory())
        {
            return lhsEntry.isDirectory(); // directories stay on top in both orders
        }
        int result = compareEntries(lhs, rhs, m_sortColumn);
        if (result == 0)
        {
            result = compareNaturalKeys(nameKey(lhs), nameKey(rhs));
        }
        return m_sortOrder == Qt::AscendingOrder ? result < 0 : result > 0;
    };

    // Parallel sort for big directories; the comparator only reads immutable
    // snapshot data, so concurrent execution is safe.
    if (m_order.size() >= parallelSortThreshold)
    {
        std::sort(std::execution::par_unseq, m_order.begin(), m_order.end(), compare);
    }
    else
    {
        std::ranges::sort(m_order, compare);
    }
}

void FileTableModel::rebuildUnsafe()
{
    fillOrder();
    sortOrder();
}

const Entry& FileTableModel::entryForRow(int row) const noexcept
{
    return m_snapshot->entries()[m_order[static_cast<std::size_t>(row)]];
}

QStringView FileTableModel::nameView(const QModelIndex& index) const noexcept
{
    if (!index.isValid() || m_snapshot == nullptr)
    {
        return {};
    }
    return m_snapshot->name(entryForRow(index.row()));
}

const Entry* FileTableModel::entryAt(const QModelIndex& index) const noexcept
{
    if (!index.isValid() || m_snapshot == nullptr)
    {
        return nullptr;
    }
    return &entryForRow(index.row());
}

int FileTableModel::rowCount(const QModelIndex& parent) const
{
    if (parent.isValid())
    {
        return 0;
    }
    return static_cast<int>(m_order.size());
}

int FileTableModel::columnCount(const QModelIndex& parent) const
{
    if (parent.isValid())
    {
        return 0;
    }
    return ColumnCount;
}

QVariant FileTableModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || m_snapshot == nullptr || index.row() >= static_cast<int>(m_order.size()))
    {
        return {};
    }

    const Entry& entry = entryForRow(index.row());
    const QStringView name = m_snapshot->name(entry);

    switch (role)
    {
    case Qt::DisplayRole:
        switch (index.column())
        {
        case NameColumn:
            // Zero-copy: wraps the arena pointer in a QString without allocating.
            // The returned string is valid while this model keeps the snapshot alive.
            return QString::fromRawData(reinterpret_cast<const QChar*>(name.data()), name.size());
        case SizeColumn:
        {
            if (!entry.isDirectory())
            {
                return formatSize(entry.size);
            }
            // Folders show their computed total size here too, not a separate
            // column. While the size is still being computed (or no size
            // service is attached) the cell keeps the familiar <DIR> marker;
            // the async result replaces it through dataChanged.
            if (m_directorySizes == nullptr)
            {
                return QStringLiteral("<DIR>");
            }
            const QString path = joinPath(m_directory, name.toString());
            if (const auto size = m_directorySizes->cachedSize(path))
            {
                return formatSize(*size);
            }
            m_directorySizes->request(path); // filled asynchronously, then dataChanged
            return QStringLiteral("<DIR>");
        }
        case TypeColumn:
            return typeText(entry, name);
        case ModifiedColumn:
            return fileTimeToDateTime(entry.times.modified).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
        case AttributesColumn:
            return attributesText(entry.attributes);
        default:
            return {};
        }
    case Qt::DecorationRole:
        if (index.column() == NameColumn)
        {
            return entry.isDirectory() ? folderIcon() : fileIcon();
        }
        return {};
    case Qt::TextAlignmentRole:
        if (index.column() == SizeColumn)
        {
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        }
        return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
    default:
        return {};
    }
}

QVariant FileTableModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal)
    {
        return QAbstractTableModel::headerData(section, orientation, role);
    }
    if (role == Qt::TextAlignmentRole)
    {
        // Headers align like their data: Size is right-aligned, the rest left.
        return static_cast<int>((section == SizeColumn ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    }
    if (role != Qt::DisplayRole)
    {
        return QAbstractTableModel::headerData(section, orientation, role);
    }
    switch (section)
    {
    case NameColumn:
        return tr("Name");
    case SizeColumn:
        return tr("Size");
    case TypeColumn:
        return tr("Type");
    case ModifiedColumn:
        return tr("Modified");
    case AttributesColumn:
        return tr("Attributes");
    default:
        return {};
    }
}

Qt::ItemFlags FileTableModel::flags(const QModelIndex& index) const
{
    Qt::ItemFlags result = QAbstractTableModel::flags(index);
    if (index.isValid())
    {
        result |= Qt::ItemIsDragEnabled;
    }
    return result;
}

QStringList FileTableModel::mimeTypes() const
{
    return {QStringLiteral("text/uri-list")};
}

QMimeData* FileTableModel::mimeData(const QModelIndexList& indexes) const
{
    QList<QUrl> urls;
    for (const QModelIndex& index : indexes)
    {
        if (!index.isValid() || index.column() != NameColumn)
        {
            continue;
        }
        const QString path = joinPath(m_directory, nameView(index).toString());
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

Qt::DropActions FileTableModel::supportedDragActions() const
{
    return Qt::CopyAction | Qt::MoveAction;
}

int FileTableModel::compareEntries(std::uint32_t lhsIndex, std::uint32_t rhsIndex, int column) const noexcept
{
    const Entry& lhs = m_snapshot->entries()[lhsIndex];
    const Entry& rhs = m_snapshot->entries()[rhsIndex];
    const QStringView lhsName = m_snapshot->name(lhs);
    const QStringView rhsName = m_snapshot->name(rhs);
    switch (column)
    {
    case NameColumn:
        return compareNaturalKeys(nameKey(lhsIndex), nameKey(rhsIndex));
    case TypeColumn:
        return naturalCompare(extensionOf(lhsName), extensionOf(rhsName));
    case SizeColumn:
    {
        // Unified size: files by their own size, folders by their computed
        // total (0 while unknown). Sorting keeps the directory group first,
        // so this only ever compares sizes within one group.
        const auto effectiveSize = [this](const Entry& entry, const QStringView name) -> std::uint64_t {
            if (!entry.isDirectory())
            {
                return entry.size;
            }
            if (m_directorySizes == nullptr)
            {
                return 0;
            }
            return m_directorySizes->cachedSize(joinPath(m_directory, name.toString())).value_or(0);
        };
        const std::uint64_t lhsSize = effectiveSize(lhs, lhsName);
        const std::uint64_t rhsSize = effectiveSize(rhs, rhsName);
        return lhsSize < rhsSize ? -1 : (lhsSize > rhsSize ? 1 : 0);
    }
    case ModifiedColumn:
        return lhs.times.modified < rhs.times.modified ? -1 : (lhs.times.modified > rhs.times.modified ? 1 : 0);
    case AttributesColumn:
        return lhs.attributes < rhs.attributes ? -1 : (lhs.attributes > rhs.attributes ? 1 : 0);
    default:
        return 0;
    }
}

void FileTableModel::sort(int column, Qt::SortOrder order)
{
    if (column < 0 || column >= ColumnCount)
    {
        return;
    }
    m_sortColumn = column;
    m_sortOrder = order;
    if (m_snapshot == nullptr || m_order.size() < 2)
    {
        return;
    }

    emit layoutAboutToBeChanged();
    const QModelIndexList persistent = persistentIndexList();
    const std::vector<std::uint32_t> oldOrder = m_order;

    sortOrder();

    // All entries stay visible when only the order changes, so every
    // persistent index maps to a valid new row.
    std::vector<std::uint32_t> newPosition(m_snapshot->size());
    for (std::uint32_t row = 0; row < static_cast<std::uint32_t>(m_order.size()); ++row)
    {
        newPosition[m_order[row]] = row;
    }

    QModelIndexList updated;
    updated.reserve(persistent.size());
    for (const QModelIndex& index : persistent)
    {
        const std::uint32_t file = oldOrder[static_cast<std::size_t>(index.row())];
        updated.push_back(this->index(static_cast<int>(newPosition[file]), index.column()));
    }
    changePersistentIndexList(persistent, updated);

    emit layoutChanged();
}

int migratedSortColumn(int oldSortColumn)
{
    // Original: Name=0, Extension=1, Size=2, Type=3, Modified=4, Attributes=5, FolderSize=6.
    // Current:  Name=0, Size=1, Type=2, Modified=3, Attributes=4.
    if (oldSortColumn == 1)
    {
        return FileTableModel::TypeColumn; // was Extension; Type sorts by extension too
    }
    if (oldSortColumn == 6)
    {
        return FileTableModel::SizeColumn; // was Folder Size; sizes now live in Size
    }
    const int mapped = oldSortColumn > 1 ? oldSortColumn - 1 : oldSortColumn;
    return std::clamp(mapped, 0, FileTableModel::ColumnCount - 1);
}

int migratedSortColumnV2(int oldSortColumn)
{
    // V2: Name=0, Size=1, Type=2, Modified=3, Attributes=4, FolderSize=5.
    // Current: Name=0, Size=1, Type=2, Modified=3, Attributes=4.
    if (oldSortColumn == FileTableModel::ColumnCount) // was FolderSize (5)
    {
        return FileTableModel::SizeColumn; // folder sizes now live in Size
    }
    return std::clamp(oldSortColumn, 0, FileTableModel::ColumnCount - 1);
}

QStringList migratedColumnWidths(const QStringList& oldWidths)
{
    if (static_cast<int>(oldWidths.size()) == FileTableModel::ColumnCount)
    {
        return oldWidths; // already in the current numbering
    }
    if (oldWidths.size() == FileTableModel::ColumnCount + 1)
    {
        // V2 list: drop the trailing Folder Size width.
        return oldWidths.mid(0, FileTableModel::ColumnCount);
    }
    if (oldWidths.size() != FileTableModel::ColumnCount + 2)
    {
        return {}; // unknown shape: caller falls back to defaults
    }
    // Original list: drop the Extension width (index 1) and the trailing
    // Folder Size width.
    QStringList migrated;
    migrated.reserve(FileTableModel::ColumnCount);
    for (qsizetype index = 0; index < oldWidths.size() - 1; ++index)
    {
        if (index != 1)
        {
            migrated.append(oldWidths.at(index));
        }
    }
    return migrated;
}

} // namespace fc
