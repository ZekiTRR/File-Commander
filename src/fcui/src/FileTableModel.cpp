#include "fcui/FileTableModel.h"

#include "AppearanceRuntime.h"
#include "RecentHighlight.h"
#include "fccore/NameUtils.h"
#include "fccore/NaturalCompare.h"
#include "fccore/PathUtils.h"
#include "fccore/TimeUtils.h"
#include "fcui/ActionIcons.h"
#include "fcui/DirectorySizeService.h"
#include "fcui/EntryInfoService.h"
#include "fcui/FileTags.h"
#include "fcui/Formatting.h"
#include "fcui/GitStatusService.h"

#include <QApplication>
#include <QDateTime>
#include <QFont>
#include <QDir>
#include <QIcon>
#include <QMimeData>
#include <QStyle>
#include <QUrl>

#include <algorithm>
#include <execution>
#include <limits>
#include <numeric>
#include <string>
#include <vector>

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
    // TC Attr column: four positions readonly/hidden/system/archive,
    // '-' when absent (TCClone panel.cpp AttrString).
    QString text;
    text.append((attributes & attributeReadOnly) != 0 ? u'r' : u'-');
    text.append((attributes & attributeHidden) != 0 ? u'h' : u'-');
    text.append((attributes & attributeSystem) != 0 ? u's' : u'-');
    text.append((attributes & attributeArchive) != 0 ? u'a' : u'-');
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

// Total Commander's parent-directory glyph (WCMICONS idx015) for the
// synthetic ".." row; the delegate paints it (this role is for hosts
// that do use the model icon, and for tests).
const QIcon& upRowIcon()
{
    static const QIcon icon = actionIcons::resolvedActionIcon(QStringLiteral("up"));
    return icon;
}

// Key normalisation for the path -> row index. Local paths are cleaned so
// equivalent spellings ("C:\\a\\b", "C:/a/./b", "C:/a/b") hit the same row
// (services are fed cleaned paths from some callers, joinPath() output from
// others). Case is preserved: a case-sensitive share (Samba/WSL) can hold
// both "readme" and "README", and lowercasing would collapse them. Scheme
// paths (archive://, vfs://, virtual folders) must stay verbatim: QDir::
// cleanPath would collapse their "://" authority.
QString rowIndexKey(const QString& path)
{
    if (path.contains(QStringLiteral("://")))
    {
        return path;
    }
    return QDir::cleanPath(QDir::fromNativeSeparators(path));
}

// Local path keys are compared case-insensitively on Windows (the normal
// spelling difference between shell and panel paths); scheme paths keep
// their case verbatim.
bool pathKeysEqual(const QString& lhs, const QString& rhs)
{
    if (lhs == rhs)
    {
        return true;
    }
    if (lhs.contains(QStringLiteral("://")) || rhs.contains(QStringLiteral("://")))
    {
        return false;
    }
#ifdef Q_OS_WIN
    return lhs.compare(rhs, Qt::CaseInsensitive) == 0;
#else
    return false;
#endif
}

// Structural equality of two immutable snapshots: same entries in the same
// order with identical names, sizes, timestamps, attributes and kinds.
// Pointers equal short-circuits; a reload of an unchanged folder compares
// equal so setListing() can skip the model reset.
bool snapshotsEqual(const DirectorySnapshotPtr& lhs, const DirectorySnapshotPtr& rhs)
{
    if (lhs == rhs)
    {
        return true;
    }
    if (!lhs || !rhs || lhs->size() != rhs->size())
    {
        return false;
    }
    const std::span<const Entry> left = lhs->entries();
    const std::span<const Entry> right = rhs->entries();
    for (std::size_t i = 0; i < left.size(); ++i)
    {
        const Entry& a = left[i];
        const Entry& b = right[i];
        if (a.size != b.size || a.attributes != b.attributes || a.kind != b.kind
            || a.times.modified != b.times.modified || a.times.creation != b.times.creation
            || a.times.accessed != b.times.accessed)
        {
            return false;
        }
        if (lhs->nameAt(i) != rhs->nameAt(i))
        {
            return false;
        }
    }
    return true;
}

recent::Age recentAge(const Entry& entry, QStringView name, quint64 now, int maxAgeHours)
{
    if (maxAgeHours == 0 || entry.times.modified <= 0 || name == u"..")
    {
        return recent::Age::Normal;
    }
    return recent::classify(static_cast<quint64>(entry.times.modified), now, maxAgeHours);
}

// Frees capacity when a container holds far fewer elements than it was sized
// for (e.g. the model went from a 100k-entry folder to an empty one). Small
// size differences and same-size refreshes keep their capacity untouched.
template <typename Container>
void shrinkIfSparse(Container& container, std::size_t threshold = 1024)
{
    const std::size_t current = static_cast<std::size_t>(container.size());
    const std::size_t capacity = static_cast<std::size_t>(container.capacity());
    if (capacity <= 4 * current + threshold)
    {
        return;
    }
    if constexpr (requires { container.squeeze(); })
    {
        container.squeeze();
    }
    else
    {
        container.shrink_to_fit();
    }
}

} // namespace

FileTableModel::FileTableModel(QObject* parent)
    : QAbstractTableModel(parent)
{
    m_recentTimer.setInterval(60'000);
    connect(&m_recentTimer, &QTimer::timeout, this, [this] { refreshRecentHighlights(recent::nowTicks()); });
    connect(&FileTagsNotifier::instance(), &FileTagsNotifier::changed, this, [this] { refreshTagStyles(); });
}

void FileTableModel::setSnapshot(DirectorySnapshotPtr snapshot)
{
    beginResetModel();
    m_snapshot = std::move(snapshot);
    buildNameKeys();
    rebuildEntryKeys();
    rebuildUnsafe();
    rebuildEntryStyles();
    rebuildCutFlags();
    m_recentNow = recent::nowTicks();
    endResetModel();
    shrinkSparseContainers();
}

void FileTableModel::setListing(const QString& directory, const DirectorySnapshotPtr& snapshot,
                                bool showUpEntry)
{
    if (m_directory == directory && m_showUpEntry == showUpEntry && m_snapshot == snapshot)
    {
        return;
    }
    if (m_directory == directory && m_showUpEntry == showUpEntry
        && snapshotsEqual(m_snapshot, snapshot))
    {
        // Same folder, same visible content (e.g. a watcher reload with no
        // actual change): keep the old snapshot/model reset untouched.
        return;
    }
    const bool directoryChanged = m_directory != directory;
    beginResetModel();
    m_directory = directory;
    m_snapshot = snapshot;
    m_showUpEntry = showUpEntry;
    if (directoryChanged)
    {
        m_revealPathKey.clear();
    }
    buildNameKeys();
    rebuildEntryKeys();
    rebuildUnsafe(); // one filter pass, one sort, one display-row/row-index build
    rebuildEntryStyles();
    rebuildCutFlags();
    m_recentNow = recent::nowTicks();
    endResetModel();
    shrinkSparseContainers();
}

DirectorySnapshotPtr FileTableModel::snapshot() const noexcept
{
    return m_snapshot;
}

void FileTableModel::setDirectory(const QString& directory)
{
    if (m_directory == directory)
    {
        return;
    }
    m_directory = directory;
    m_revealPathKey.clear();
    // The row index keys are joined paths; a directory change alone (no new
    // snapshot yet) would leave them pointing at the old directory.
    rebuildEntryKeys();
    rebuildEntryStyles(); // tag lookup keys off the full path
    rebuildCutFlags();
    rebuildRowIndex();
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
    m_unavailableSizePaths.clear();
    if (m_directorySizes == nullptr)
    {
        return;
    }
    connect(m_directorySizes, &DirectorySizeService::sizeReady, this, [this](const QString& path, quint64) {
        m_unavailableSizePaths.remove(rowIndexKey(path));
        const int row = rowForPath(path);
        if (row >= 0 && entryForRow(row).isDirectory())
        {
            m_dirtySizeRows.insert(row);
            scheduleChangeFlush();
        }
    });
    // A truncated walk caches nothing and is remembered as failed by the
    // service, so without this the cell would show "<DIR>" forever. Mark
    // the path unavailable: data() then shows the placeholder instead of
    // re-requesting, and the row repaints via the dirty-size flush.
    connect(m_directorySizes, &DirectorySizeService::sizeUnavailable, this, [this](const QString& path) {
        m_unavailableSizePaths.insert(rowIndexKey(path));
        const int row = rowForPath(path);
        if (row >= 0 && entryForRow(row).isDirectory())
        {
            m_dirtySizeRows.insert(row);
            scheduleChangeFlush();
        }
    });
    connect(m_directorySizes, &DirectorySizeService::sizesCleared, this, [this] {
        m_unavailableSizePaths.clear();
        if (rowCount() > 0)
        {
            emit dataChanged(index(0, 0), index(rowCount() - 1, ColumnCount - 1));
        }
    });
}

bool FileTableModel::isDirectorySizeUnavailable(const QString& path) const
{
    return m_unavailableSizePaths.contains(rowIndexKey(path));
}

void FileTableModel::setCutPaths(const QStringList& paths)
{
    QSet<QString> next;
    for (const QString& path : paths)
    {
        next.insert(QDir::cleanPath(path).toLower());
    }
    if (next == m_cutPaths)
    {
        return;
    }
    m_cutPaths = std::move(next);
    rebuildCutFlags();
    if (rowCount() > 0)
    {
        emit dataChanged(index(0, 0), index(rowCount() - 1, ColumnCount - 1));
    }
}

void FileTableModel::setEntryInfoService(EntryInfoService* service)
{
    if (m_entryInfos == service)
    {
        return;
    }
    if (m_entryInfos != nullptr)
    {
        disconnect(m_entryInfos, nullptr, this, nullptr);
    }
    m_entryInfos = service;
    if (m_entryInfos == nullptr)
    {
        return;
    }
    connect(m_entryInfos, &EntryInfoService::infoReady, this, [this](const QString& path) {
        const int row = rowForPath(path);
        if (row >= 0)
        {
            m_dirtyInfoRows.insert(row);
            scheduleChangeFlush();
        }
    });
    connect(m_entryInfos, &EntryInfoService::hashReady, this, [this](const QString& path) {
        const int row = rowForPath(path);
        if (row >= 0)
        {
            m_dirtyHashRows.insert(row);
            scheduleChangeFlush();
        }
    });
}

void FileTableModel::setGitStatusService(GitStatusService* service)
{
    if (m_gitStatuses == service)
    {
        return;
    }
    if (m_gitStatuses != nullptr)
    {
        disconnect(m_gitStatuses, nullptr, this, nullptr);
    }
    m_gitStatuses = service;
    if (m_gitStatuses == nullptr)
    {
        return;
    }
    connect(m_gitStatuses, &GitStatusService::statusReady, this, [this](const QString& directory) {
        if (directory != m_directory)
        {
            return;
        }
        for (int row = 0; row < rowCount(); ++row)
        {
            const DisplayRow& displayRow = m_displayRows.at(static_cast<std::size_t>(row));
            if (!displayRow.isGroup && !displayRow.isUp)
            {
                m_dirtyGitRows.insert(row);
            }
        }
        scheduleChangeFlush();
    });
}

void FileTableModel::setSortKeys(const QList<SortKey>& keys)
{
    QList<SortKey> effective = keys.isEmpty() ? QList<SortKey>{{NameColumn, Qt::AscendingOrder}} : keys;
    for (SortKey& key : effective)
    {
        key.column = std::clamp(key.column, 0, ColumnCount - 1);
    }
    if (effective == m_sortKeys)
    {
        return;
    }
    beginResetModel();
    m_sortKeys = std::move(effective);
    rebuildUnsafe();
    endResetModel();
}

QList<FileTableModel::SortKey> FileTableModel::sortKeys() const
{
    return m_sortKeys;
}

void FileTableModel::setGroupingMode(GroupMode mode)
{
    if (mode == m_groupMode)
    {
        return;
    }
    beginResetModel();
    m_groupMode = mode;
    rebuildUnsafe();
    endResetModel();
}

FileTableModel::GroupMode FileTableModel::groupingMode() const
{
    return m_groupMode;
}

bool FileTableModel::isGroupRow(int row) const
{
    return row >= 0 && row < static_cast<int>(m_displayRows.size())
           && m_displayRows.at(static_cast<std::size_t>(row)).isGroup;
}

bool FileTableModel::isUpRow(int row) const
{
    return row >= 0 && row < static_cast<int>(m_displayRows.size())
           && m_displayRows.at(static_cast<std::size_t>(row)).isUp;
}

void FileTableModel::setShowUpEntry(bool show)
{
    if (show == m_showUpEntry)
    {
        return;
    }
    m_showUpEntry = show;
    beginResetModel();
    rebuildUnsafe();
    endResetModel();
}

void FileTableModel::setExtensionFilter(const QStringList& extensions)
{
    QStringList normalized;
    for (const QString& raw : extensions)
    {
        QString ext = raw.trimmed();
        while (ext.startsWith(u'.'))
        {
            ext.removeFirst();
        }
        ext = ext.toLower();
        if (!ext.isEmpty() && !normalized.contains(ext))
        {
            normalized.append(ext);
        }
    }
    if (normalized == m_extensionFilter)
    {
        return;
    }
    beginResetModel();
    m_extensionFilter = std::move(normalized);
    m_revealPathKey.clear();
    rebuildUnsafe();
    endResetModel();
}

QStringList FileTableModel::extensionFilter() const
{
    return m_extensionFilter;
}

void FileTableModel::setAttributeFilter(std::uint32_t required, std::uint32_t forbidden)
{
    if (required == m_attributeRequired && forbidden == m_attributeForbidden)
    {
        return;
    }
    beginResetModel();
    m_attributeRequired = required;
    m_attributeForbidden = forbidden;
    m_revealPathKey.clear();
    rebuildUnsafe();
    endResetModel();
}

std::uint32_t FileTableModel::attributeRequired() const
{
    return m_attributeRequired;
}

std::uint32_t FileTableModel::attributeForbidden() const
{
    return m_attributeForbidden;
}

void FileTableModel::setFileColorRules(const QList<FileColorRule>& rules)
{
    m_compiledColorRules.clear();
    for (const FileColorRule& rule : rules)
    {
        const QString pattern = rule.pattern.trimmed();
        if (pattern.isEmpty() || !rule.color.isValid())
        {
            continue;
        }
        QString wildcard = pattern;
        if (!wildcard.contains(u'*') && !wildcard.contains(u'?'))
        {
            wildcard = QStringLiteral("*.") + wildcard;
        }
        m_compiledColorRules.append(
            {QRegularExpression(QRegularExpression::wildcardToRegularExpression(wildcard),
                                QRegularExpression::CaseInsensitiveOption),
             QBrush(rule.color)});
    }
    rebuildEntryStyles();
    if (!m_displayRows.isEmpty())
    {
        emit dataChanged(index(0, 0), index(static_cast<int>(m_displayRows.size()) - 1, ColumnCount - 1));
    }
}

void FileTableModel::setHighlightNewItems(bool enabled, int maxAgeHours)
{
    if (enabled && !m_recentTimer.isActive())
    {
        m_recentTimer.start();
    }
    else if (!enabled)
    {
        m_recentTimer.stop();
    }
    updateRecentHighlights(recent::nowTicks(), enabled ? std::clamp(maxAgeHours, 1, 8760) : 0);
}

void FileTableModel::refreshRecentHighlights(quint64 now)
{
    updateRecentHighlights(now, m_recentMaxAgeHours);
}

void FileTableModel::updateRecentHighlights(quint64 now, int maxAgeHours)
{
    const quint64 previousNow = m_recentNow;
    const int previousHours = m_recentMaxAgeHours;
    m_recentNow = now;
    m_recentMaxAgeHours = maxAgeHours;
    if (!m_snapshot || (previousHours == 0 && maxAgeHours == 0))
    {
        return;
    }

    int first = -1;
    const int count = rowCount();
    for (int row = 0; row < count; ++row)
    {
        const DisplayRow& display = m_displayRows.at(row);
        if (!display.isGroup && !display.isUp && !m_cutFlags[display.entryIndex])
        {
            const Entry& entry = entryForRow(row);
            const QStringView name = m_snapshot->name(entry);
            if (recentAge(entry, name, previousNow, previousHours) != recentAge(entry, name, now, maxAgeHours))
            {
                if (first < 0)
                {
                    first = row;
                }
                continue;
            }
        }
        if (first >= 0)
        {
            emit dataChanged(index(first, 0), index(row - 1, ColumnCount - 1), {Qt::ForegroundRole});
            first = -1;
        }
    }
    if (first >= 0)
    {
        emit dataChanged(index(first, 0), index(count - 1, ColumnCount - 1), {Qt::ForegroundRole});
    }
}

void FileTableModel::setExactFileSizes(bool exact)
{
    if (exact == m_exactFileSizes)
    {
        return;
    }
    m_exactFileSizes = exact;
    if (!m_displayRows.isEmpty())
    {
        emit dataChanged(index(0, SizeColumn),
                         index(static_cast<int>(m_displayRows.size()) - 1, SizeColumn));
    }
}

void FileTableModel::setShowCentury(bool show)
{
    if (show == m_showCentury)
    {
        return;
    }
    m_showCentury = show;
    if (!m_displayRows.isEmpty())
    {
        emit dataChanged(index(0, ModifiedColumn),
                         index(static_cast<int>(m_displayRows.size()) - 1, ModifiedColumn));
    }
}

void FileTableModel::setDirBrackets(bool brackets)
{
    if (brackets == m_dirBrackets)
    {
        return;
    }
    m_dirBrackets = brackets;
    if (!m_displayRows.isEmpty())
    {
        emit dataChanged(index(0, NameColumn), index(static_cast<int>(m_displayRows.size()) - 1, NameColumn));
    }
}

void FileTableModel::refreshHashes()
{
    emit headerDataChanged(Qt::Horizontal, HashColumn, HashColumn);
    if (m_displayRows.isEmpty())
    {
        return;
    }
    emit dataChanged(index(0, HashColumn), index(static_cast<int>(m_displayRows.size()) - 1, HashColumn));
}

void FileTableModel::setFilter(const QString& filter)
{
    if (m_filter == filter)
    {
        return;
    }
    beginResetModel();
    m_filter = filter;
    m_revealPathKey.clear();
    rebuildUnsafe();
    endResetModel();
}

QString FileTableModel::filter() const
{
    return m_filter;
}

void FileTableModel::setNameFilter(const NameFilter& filter)
{
    if (m_nameFilter == filter)
    {
        return;
    }
    const NameFilter previous = m_nameFilter;
    m_nameFilter = filter;
    // Any filter change ends a transient pending-select reveal.
    m_revealPathKey.clear();
    if (m_snapshot == nullptr)
    {
        return;
    }
    // Narrowing (the usual case while typing: a longer literal prefix, or
    // the first pattern applied over the match-all filter) only needs to
    // check the rows already visible. Widening / mode changes scan the
    // pre-sorted base order, so the directory is never re-sorted here.
    const auto collect = [this](const std::vector<std::uint32_t>& source,
                                std::vector<std::uint32_t>& destination) {
        destination.clear();
        destination.reserve(source.size());
        for (const std::uint32_t entryIndex : source)
        {
            if (matchesNameFilter(entryIndex))
            {
                destination.push_back(entryIndex);
            }
        }
    };
    std::vector<std::uint32_t> newOrder;
    if (filter.isRefinementOf(previous))
    {
        collect(m_order, newOrder);
    }
    else
    {
        collect(m_baseOrder, newOrder);
    }
    QList<DisplayRow> newRows;
    ListingTotals totals;
    buildDisplayRowsFor(newOrder, newRows, totals);
    applyDisplayRows(std::move(newRows), std::move(newOrder), totals);
}

const NameFilter& FileTableModel::nameFilter() const
{
    return m_nameFilter;
}

void FileTableModel::setShowHidden(bool show)
{
    if (m_showHidden == show)
    {
        return;
    }
    beginResetModel();
    m_showHidden = show;
    m_revealPathKey.clear();
    rebuildUnsafe();
    endResetModel();
}

bool FileTableModel::showHidden() const
{
    return m_showHidden;
}

bool FileTableModel::isRevealedEntry(std::uint32_t entryIndex) const
{
    if (m_revealPathKey.isEmpty() || m_snapshot == nullptr)
    {
        return false;
    }
    if (entryIndex >= m_snapshot->size())
    {
        return false;
    }
    if (entryIndex < m_entryKeys.size() && pathKeysEqual(m_entryKeys[entryIndex], m_revealPathKey))
    {
        return true;
    }
    // Virtual folders store the full local path as the entry name, so the
    // joined directory key above is not the path the caller passed.
    const QStringView name = m_snapshot->nameAt(entryIndex);
    if (name.contains(u'/') || name.contains(u'\\') || name.contains(u':'))
    {
        return pathKeysEqual(rowIndexKey(name.toString()), m_revealPathKey);
    }
    return false;
}

int FileTableModel::entryIndexForPath(const QString& fullPath) const
{
    if (m_snapshot == nullptr || fullPath.trimmed().isEmpty())
    {
        return -1;
    }
    const QString key = rowIndexKey(QDir::fromNativeSeparators(fullPath));
    for (std::uint32_t index = 0; index < static_cast<std::uint32_t>(m_entryKeys.size()); ++index)
    {
        if (pathKeysEqual(m_entryKeys[index], key))
        {
            return static_cast<int>(index);
        }
    }
    const std::span<const Entry> entries = m_snapshot->entries();
    for (std::uint32_t index = 0; index < static_cast<std::uint32_t>(entries.size()); ++index)
    {
        const QStringView name = m_snapshot->name(entries[index]);
        if ((name.contains(u'/') || name.contains(u'\\') || name.contains(u':'))
            && pathKeysEqual(rowIndexKey(name.toString()), key))
        {
            return static_cast<int>(index);
        }
    }
    return -1;
}

bool FileTableModel::hasEntry(const QString& fullPath) const
{
    return entryIndexForPath(fullPath) >= 0;
}

QString FileTableModel::transientRevealPath() const
{
    return m_revealPathKey;
}

bool FileTableModel::setTransientRevealPath(const QString& fullPath)
{
    const QString key =
        fullPath.trimmed().isEmpty() ? QString{} : rowIndexKey(QDir::fromNativeSeparators(fullPath));
    if (key.isEmpty())
    {
        if (m_revealPathKey.isEmpty())
        {
            return true;
        }
        m_revealPathKey.clear();
        if (m_snapshot != nullptr)
        {
            beginResetModel();
            rebuildUnsafe();
            endResetModel();
        }
        return true;
    }
    if (entryIndexForPath(fullPath) < 0)
    {
        return false; // not in the current listing: leave everything untouched
    }
    if (pathKeysEqual(m_revealPathKey, key))
    {
        return true;
    }
    m_revealPathKey = key;
    beginResetModel();
    rebuildUnsafe();
    endResetModel();
    return true;
}

bool FileTableModel::matchesBaseFilter(std::uint32_t entryIndex) const
{
    if (isRevealedEntry(entryIndex))
    {
        return true;
    }
    const Entry& entry = m_snapshot->entries()[entryIndex];
    if (!m_showHidden && (entry.attributes & attributeHidden) != 0)
    {
        return false;
    }
    // Extension filters apply to files only: like Total Commander, folders
    // stay visible so the user can still browse into them.
    if (!m_extensionFilter.isEmpty() && !entry.isDirectory())
    {
        // Flat listings store relative paths; the extension belongs to the
        // leaf name after the last separator.
        const QStringView fullName = m_snapshot->name(entry);
        const qsizetype slash = fullName.lastIndexOf(u'/');
        const QStringView leaf = slash >= 0 ? fullName.sliced(slash + 1) : fullName;
        if (!m_extensionFilter.contains(extensionOf(leaf).toString().toLower()))
        {
            return false;
        }
    }
    if ((entry.attributes & m_attributeRequired) != m_attributeRequired
        || (entry.attributes & m_attributeForbidden) != 0)
    {
        return false;
    }
    if (m_filter.isEmpty())
    {
        return true;
    }
    return m_snapshot->name(entry).contains(QStringView(m_filter), Qt::CaseInsensitive);
}

bool FileTableModel::matchesNameFilter(std::uint32_t entryIndex) const
{
    if (m_nameFilter.isEmpty() || isRevealedEntry(entryIndex))
    {
        return true;
    }
    const Entry& entry = m_snapshot->entries()[entryIndex];
    const QStringView fullName = m_snapshot->name(entry);
    // Flat listings store relative paths ("sub/file.txt"): match the leaf
    // name instead of trying to prefix-match the whole relative path.
    const qsizetype slash = fullName.lastIndexOf(u'/');
    const QStringView leaf = slash >= 0 ? fullName.sliced(slash + 1) : fullName;
    return m_nameFilter.matches(fullName, leaf, entry.isDirectory());
}

void FileTableModel::fillBaseOrder()
{
    m_baseOrder.clear();
    if (m_snapshot == nullptr)
    {
        return;
    }
    m_baseOrder.reserve(m_snapshot->size());
    for (std::uint32_t index = 0; index < static_cast<std::uint32_t>(m_snapshot->size()); ++index)
    {
        if (matchesBaseFilter(index))
        {
            m_baseOrder.push_back(index);
        }
    }
}

void FileTableModel::filterNameOrder()
{
    m_order.clear();
    if (m_snapshot == nullptr)
    {
        return;
    }
    m_order.reserve(m_baseOrder.size());
    for (const std::uint32_t entryIndex : m_baseOrder)
    {
        if (matchesNameFilter(entryIndex))
        {
            m_order.push_back(entryIndex);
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
    if (m_snapshot == nullptr || m_baseOrder.size() < 2)
    {
        return;
    }

    const std::size_t entryCount = m_snapshot->size();
    const bool grouped = m_groupMode != GroupMode::None;
    const auto needsColumn = [this](int column) {
        for (const SortKey& key : m_sortKeys)
        {
            if (key.column == column)
            {
                return true;
            }
        }
        return false;
    };
    const auto pathOf = [this](const Entry& entry) {
        return joinPath(m_directory, m_snapshot->name(entry).toString());
    };

    // Precompute everything the comparator would otherwise rebuild on every
    // one of the O(n log n) comparisons: group identities, joined paths and
    // text sort keys. Only columns that are actually sorted are built.
    std::vector<std::uint32_t> groupIndex(entryCount, 0);
    std::vector<int> groupBucket(entryCount, 0);
    QList<std::string> groupTitleKeys;
    if (grouped)
    {
        if (m_groupMode == GroupMode::Size)
        {
            for (const std::uint32_t entryIndex : m_baseOrder)
            {
                groupBucket[entryIndex] = groupBucketFor(entryIndex);
            }
        }
        else
        {
            QHash<QString, std::uint32_t> titleIndex;
            for (const std::uint32_t entryIndex : m_baseOrder)
            {
                const QString title = groupTitleFor(entryIndex);
                auto it = titleIndex.constFind(title);
                std::uint32_t index = 0;
                if (it == titleIndex.cend())
                {
                    index = static_cast<std::uint32_t>(groupTitleKeys.size());
                    std::string key;
                    appendNaturalKey(title, key);
                    groupTitleKeys.append(std::move(key));
                    titleIndex.insert(title, index);
                }
                else
                {
                    index = *it;
                }
                groupIndex[entryIndex] = index;
            }
        }
    }

    std::vector<std::uint64_t> sizeKeys;
    if (needsColumn(SizeColumn))
    {
        sizeKeys.assign(entryCount, 0);
        for (const std::uint32_t entryIndex : m_baseOrder)
        {
            const Entry& entry = m_snapshot->entries()[entryIndex];
            sizeKeys[entryIndex] = !entry.isDirectory()
                                       ? entry.size
                                       : (m_directorySizes != nullptr
                                              ? m_directorySizes->cachedSize(pathOf(entry)).value_or(0)
                                              : 0);
        }
    }
    std::vector<std::uint64_t> countKeys;
    if (needsColumn(CountColumn))
    {
        countKeys.assign(entryCount, 0);
        for (const std::uint32_t entryIndex : m_baseOrder)
        {
            const Entry& entry = m_snapshot->entries()[entryIndex];
            if (entry.isDirectory() && m_entryInfos != nullptr)
            {
                const auto info = m_entryInfos->cachedInfo(pathOf(entry));
                countKeys[entryIndex] = info && info->hasChildCount ? info->childCount : 0;
            }
        }
    }

    const auto buildNaturalKeys = [&](int column) {
        std::vector<std::string> keys(entryCount);
        for (const std::uint32_t entryIndex : m_baseOrder)
        {
            const Entry& entry = m_snapshot->entries()[entryIndex];
            const QStringView name = m_snapshot->name(entry);
            QString text;
            if (column == TypeColumn)
            {
                text = extensionOf(name).toString();
            }
            else if (m_entryInfos != nullptr)
            {
                const auto info = m_entryInfos->cachedInfo(pathOf(entry));
                if (info)
                {
                    switch (column)
                    {
                    case OwnerColumn:
                        text = info->owner;
                        break;
                    case VersionColumn:
                        text = info->version;
                        break;
                    default:
                        text = info->manufacturer;
                        break;
                    }
                }
            }
            appendNaturalKey(text, keys[entryIndex]);
        }
        return keys;
    };
    const auto buildRawKeys = [&](int column) {
        std::vector<std::string> keys(entryCount);
        for (const std::uint32_t entryIndex : m_baseOrder)
        {
            const Entry& entry = m_snapshot->entries()[entryIndex];
            const QString path = pathOf(entry);
            QString text;
            if (column == HashColumn && m_entryInfos != nullptr)
            {
                text = m_entryInfos->cachedHash(path).value_or(QString{});
            }
            else if (column == GitColumn && m_gitStatuses != nullptr)
            {
                text = m_gitStatuses->cachedStatus(m_directory, path).value_or(QString{});
            }
            // Big-endian UTF-16: byte order == QString::compare code-unit order.
            for (const QChar unit : text)
            {
                keys[entryIndex].push_back(static_cast<char>(unit.unicode() >> 8));
                keys[entryIndex].push_back(static_cast<char>(unit.unicode() & 0xFF));
            }
        }
        return keys;
    };

    std::vector<std::string> typeKeys;
    std::vector<std::string> ownerKeys;
    std::vector<std::string> versionKeys;
    std::vector<std::string> manufacturerKeys;
    std::vector<std::string> hashKeys;
    std::vector<std::string> gitKeys;
    if (needsColumn(TypeColumn))
    {
        typeKeys = buildNaturalKeys(TypeColumn);
    }
    if (needsColumn(OwnerColumn))
    {
        ownerKeys = buildNaturalKeys(OwnerColumn);
    }
    if (needsColumn(VersionColumn))
    {
        versionKeys = buildNaturalKeys(VersionColumn);
    }
    if (needsColumn(ManufacturerColumn))
    {
        manufacturerKeys = buildNaturalKeys(ManufacturerColumn);
    }
    if (needsColumn(HashColumn))
    {
        hashKeys = buildRawKeys(HashColumn);
    }
    if (needsColumn(GitColumn))
    {
        gitKeys = buildRawKeys(GitColumn);
    }

    const auto compare = [this, grouped, &groupIndex, &groupBucket, &groupTitleKeys, &sizeKeys, &countKeys,
                          &typeKeys, &ownerKeys, &versionKeys, &manufacturerKeys, &hashKeys,
                          &gitKeys](std::uint32_t lhs, std::uint32_t rhs) {
        const Entry& lhsEntry = m_snapshot->entries()[lhs];
        const Entry& rhsEntry = m_snapshot->entries()[rhs];
        if (lhsEntry.isDirectory() != rhsEntry.isDirectory())
        {
            return lhsEntry.isDirectory(); // directories stay on top in both orders
        }
        if (grouped)
        {
            int result = 0;
            if (m_groupMode == GroupMode::Size)
            {
                result = groupBucket[lhs] < groupBucket[rhs] ? -1 : (groupBucket[lhs] > groupBucket[rhs] ? 1 : 0);
            }
            else
            {
                result = compareNaturalKeys(groupTitleKeys.at(groupIndex[lhs]), groupTitleKeys.at(groupIndex[rhs]));
            }
            if (result != 0)
            {
                return result < 0;
            }
        }
        for (const SortKey& key : m_sortKeys)
        {
            int result = 0;
            switch (key.column)
            {
            case NameColumn:
                result = compareNaturalKeys(nameKey(lhs), nameKey(rhs));
                break;
            case TypeColumn:
                result = compareNaturalKeys(typeKeys[lhs], typeKeys[rhs]);
                break;
            case SizeColumn:
                result = sizeKeys[lhs] < sizeKeys[rhs] ? -1 : (sizeKeys[lhs] > sizeKeys[rhs] ? 1 : 0);
                break;
            case ModifiedColumn:
                result = lhsEntry.times.modified < rhsEntry.times.modified
                             ? -1
                             : (lhsEntry.times.modified > rhsEntry.times.modified ? 1 : 0);
                break;
            case AttributesColumn:
                result = lhsEntry.attributes < rhsEntry.attributes
                             ? -1
                             : (lhsEntry.attributes > rhsEntry.attributes ? 1 : 0);
                break;
            case OwnerColumn:
                result = compareNaturalKeys(ownerKeys[lhs], ownerKeys[rhs]);
                break;
            case VersionColumn:
                result = compareNaturalKeys(versionKeys[lhs], versionKeys[rhs]);
                break;
            case ManufacturerColumn:
                result = compareNaturalKeys(manufacturerKeys[lhs], manufacturerKeys[rhs]);
                break;
            case HashColumn:
                result = hashKeys[lhs].compare(hashKeys[rhs]);
                break;
            case CountColumn:
                result = countKeys[lhs] < countKeys[rhs] ? -1 : (countKeys[lhs] > countKeys[rhs] ? 1 : 0);
                break;
            case GitColumn:
                result = gitKeys[lhs].compare(gitKeys[rhs]);
                break;
            default:
                break;
            }
            if (result != 0)
            {
                return key.order == Qt::AscendingOrder ? result < 0 : result > 0;
            }
        }
        const int byName = compareNaturalKeys(nameKey(lhs), nameKey(rhs));
        const bool ascending = m_sortKeys.isEmpty() ? true : m_sortKeys.first().order == Qt::AscendingOrder;
        return ascending ? byName < 0 : byName > 0;
    };

    // Parallel sort for big directories; the comparator only reads the
    // precomputed immutable vectors, so concurrent execution is safe.
    if (m_baseOrder.size() >= parallelSortThreshold)
    {
        std::sort(std::execution::par_unseq, m_baseOrder.begin(), m_baseOrder.end(), compare);
    }
    else
    {
        std::ranges::sort(m_baseOrder, compare);
    }
}

void FileTableModel::rebuildUnsafe()
{
    fillBaseOrder();
    sortOrder();
    filterNameOrder();
    buildDisplayRows();
}

void FileTableModel::buildDisplayRowsFor(const std::vector<std::uint32_t>& order,
                                         QList<DisplayRow>& rows, ListingTotals& totals) const
{
    rows.clear();
    rows.reserve(static_cast<qsizetype>(order.size()) + 8);
    totals = {};
    if (m_showUpEntry && m_snapshot != nullptr)
    {
        rows.append(DisplayRow{false, 0, {}, true});
    }
    QString lastTitle;
    bool haveLast = false;
    for (const std::uint32_t entryIndex : order)
    {
        if (m_groupMode != GroupMode::None)
        {
            QString title = groupTitleFor(entryIndex);
            if (!haveLast || title != lastTitle)
            {
                rows.append(DisplayRow{true, 0, title});
                lastTitle = std::move(title);
                haveLast = true;
            }
        }
        rows.append(DisplayRow{false, entryIndex, {}});
        const Entry& entry = m_snapshot->entries()[entryIndex];
        if (entry.isDirectory())
        {
            ++totals.dirCount;
        }
        else
        {
            ++totals.fileCount;
            totals.fileBytes += entry.size;
        }
    }
}

void FileTableModel::clearPendingRowWork()
{
    // Pending async notifications referred to the previous display rows.
    m_dirtySizeRows.clear();
    m_dirtyInfoRows.clear();
    m_dirtyHashRows.clear();
    m_dirtyGitRows.clear();
    if (m_changeFlushTimer != nullptr)
    {
        m_changeFlushTimer->stop();
    }
}

void FileTableModel::buildDisplayRows()
{
    QList<DisplayRow> rows;
    ListingTotals totals;
    buildDisplayRowsFor(m_order, rows, totals);
    m_displayRows = std::move(rows);
    m_listingTotals = totals;
    clearPendingRowWork();
    rebuildRowIndex();
}

void FileTableModel::applyDisplayRows(QList<DisplayRow>&& newRows, std::vector<std::uint32_t>&& newOrder,
                                      const ListingTotals& totals)
{
    const QList<DisplayRow> oldRows = m_displayRows;
    const auto sameRow = [](const DisplayRow& lhs, const DisplayRow& rhs) {
        if (lhs.isUp != rhs.isUp || lhs.isGroup != rhs.isGroup)
        {
            return false;
        }
        if (lhs.isUp)
        {
            return true;
        }
        if (lhs.isGroup)
        {
            return lhs.groupTitle == rhs.groupTitle;
        }
        return lhs.entryIndex == rhs.entryIndex;
    };

    // Identify which new rows already existed (same entry / same group header
    // / ".." row). Both sequences keep the underlying sorted order, so shared
    // rows stay in the same relative order. A group header is identified by
    // the entry that starts the group (the same title can appear twice: once
    // for directories, once for files), so filtering out a directory group
    // never moves its header next to the file group of the same title.
    const auto groupOwner = [](const QList<DisplayRow>& rows) {
        std::vector<std::uint32_t> owner(static_cast<std::size_t>(rows.size()), 0);
        int pending = -1;
        for (int row = 0; row < rows.size(); ++row)
        {
            const DisplayRow& displayRow = rows.at(row);
            if (displayRow.isGroup)
            {
                pending = row;
                continue;
            }
            if (pending >= 0 && !displayRow.isUp)
            {
                owner[static_cast<std::size_t>(pending)] = displayRow.entryIndex;
            }
            pending = -1;
        }
        return owner;
    };
    const std::vector<std::uint32_t> oldGroupOwner = groupOwner(oldRows);
    const std::vector<std::uint32_t> newGroupOwner = groupOwner(newRows);
    QHash<std::uint32_t, int> newEntryRows;
    QHash<std::uint32_t, int> newGroupRows;
    int newUpRow = -1;
    newEntryRows.reserve(newRows.size());
    for (int row = 0; row < newRows.size(); ++row)
    {
        const DisplayRow& displayRow = newRows.at(row);
        if (displayRow.isUp)
        {
            newUpRow = row;
        }
        else if (displayRow.isGroup)
        {
            newGroupRows.insert(newGroupOwner[static_cast<std::size_t>(row)], row);
        }
        else
        {
            newEntryRows.insert(displayRow.entryIndex, row);
        }
    }
    std::vector<char> newMatched(static_cast<std::size_t>(newRows.size()), 0);
    QList<int> removedOldRows;
    for (int row = 0; row < oldRows.size(); ++row)
    {
        const DisplayRow& displayRow = oldRows.at(row);
        int newIndex = -1;
        if (displayRow.isUp)
        {
            newIndex = newUpRow;
        }
        else if (displayRow.isGroup)
        {
            const auto it = newGroupRows.constFind(oldGroupOwner[static_cast<std::size_t>(row)]);
            if (it != newGroupRows.cend())
            {
                newIndex = *it;
            }
        }
        else
        {
            const auto it = newEntryRows.constFind(displayRow.entryIndex);
            if (it != newEntryRows.cend())
            {
                newIndex = *it;
            }
        }
        if (newIndex >= 0 && newMatched[static_cast<std::size_t>(newIndex)] == 0)
        {
            newMatched[static_cast<std::size_t>(newIndex)] = 1;
        }
        else
        {
            removedOldRows.append(row);
        }
    }

    // Contiguous ranges of removed old rows and inserted new rows.
    QList<QPair<int, int>> removeRanges;
    for (const int row : removedOldRows)
    {
        if (!removeRanges.isEmpty() && removeRanges.last().second + 1 == row)
        {
            removeRanges.last().second = row;
        }
        else
        {
            removeRanges.append({row, row});
        }
    }
    QList<QPair<int, int>> insertRanges;
    for (int row = 0; row < newRows.size(); ++row)
    {
        if (newMatched[static_cast<std::size_t>(row)] != 0)
        {
            continue;
        }
        if (!insertRanges.isEmpty() && insertRanges.last().second + 1 == row)
        {
            insertRanges.last().second = row;
        }
        else
        {
            insertRanges.append({row, row});
        }
    }

    if (removeRanges.isEmpty() && insertRanges.isEmpty())
    {
        // Same visible set (e.g. an invalid or equivalent filter): keep the
        // selection, row index and pending async row work untouched.
        m_order = std::move(newOrder);
        m_listingTotals = totals;
        return;
    }

    // Remove from the bottom so earlier indices stay stable during emission.
    for (int index = removeRanges.size() - 1; index >= 0; --index)
    {
        const auto [first, last] = removeRanges.at(index);
        beginRemoveRows({}, first, last);
        m_displayRows.erase(m_displayRows.begin() + first, m_displayRows.begin() + last + 1);
        endRemoveRows();
    }
    // Insert unmatched new rows in ascending order; the current prefix before
    // each range already equals the new layout. QList has no iterator-range
    // insert, so the intermediate list is rebuilt once per range.
    for (const auto& [first, last] : insertRanges)
    {
        beginInsertRows({}, first, last);
        QList<DisplayRow> merged;
        merged.reserve(m_displayRows.size() + (last - first + 1));
        merged.append(m_displayRows.constBegin(), m_displayRows.constBegin() + first);
        merged.append(newRows.constBegin() + first, newRows.constBegin() + last + 1);
        merged.append(m_displayRows.constBegin() + first, m_displayRows.constEnd());
        m_displayRows = std::move(merged);
        endInsertRows();
    }

    // Drop paths of removed entries and refresh only the row indices that
    // changed (the unchanged prefix keeps its mapping). No path join or hash
    // rebuild is needed: the keys come from m_entryKeys.
    for (const int oldRow : removedOldRows)
    {
        const DisplayRow& displayRow = oldRows.at(oldRow);
        if (!displayRow.isUp && !displayRow.isGroup && displayRow.entryIndex < m_entryKeys.size())
        {
            m_rowByPath.remove(m_entryKeys[displayRow.entryIndex]);
        }
    }
    const int commonPrefix = std::min(static_cast<int>(oldRows.size()),
                                      static_cast<int>(newRows.size()));
    int firstChanged = 0;
    while (firstChanged < commonPrefix
           && sameRow(oldRows.at(firstChanged), newRows.at(firstChanged)))
    {
        ++firstChanged;
    }
    for (int row = firstChanged; row < newRows.size(); ++row)
    {
        const DisplayRow& displayRow = newRows.at(row);
        if (!displayRow.isUp && !displayRow.isGroup && displayRow.entryIndex < m_entryKeys.size())
        {
            m_rowByPath.insert(m_entryKeys[displayRow.entryIndex], row);
        }
    }

    m_order = std::move(newOrder);
    m_listingTotals = totals;
    clearPendingRowWork();
}

void FileTableModel::rebuildEntryKeys()
{
    m_entryKeys.clear();
    if (m_snapshot == nullptr)
    {
        return;
    }
    const std::span<const Entry> entries = m_snapshot->entries();
    m_entryKeys.reserve(entries.size());
    // Normalize the directory ONCE (instead of per entry): local paths are
    // cleaned to forward slashes, exactly like rowIndexKey() would do for
    // each joined path. Entry names never contain separators or "." segments,
    // so joining onto the cleaned base is equivalent. Case is kept (the row
    // index is exact-case; see rowIndexKey()). Scheme paths stay verbatim
    // (authority and case are significant).
    const bool schemePath = m_directory.contains(QStringLiteral("://"));
    const QString base =
        schemePath ? m_directory : QDir::cleanPath(QDir::fromNativeSeparators(m_directory));
    const bool needsSeparator = !base.isEmpty() && !base.endsWith(u'/');
    for (const Entry& entry : entries)
    {
        const QStringView name = m_snapshot->name(entry);
        QString path;
        path.reserve(base.size() + 1 + name.size());
        path += base;
        if (needsSeparator)
        {
            path += u'/';
        }
        path += QString::fromRawData(reinterpret_cast<const QChar*>(name.data()), name.size());
        m_entryKeys.push_back(std::move(path));
    }
}

void FileTableModel::rebuildEntryStyles()
{
    m_entryStyles.clear();
    m_entryTagSuffixes.clear();
    m_entryStyleIndex.assign(m_entryKeys.size(), 0);
    if (m_snapshot == nullptr)
    {
        return;
    }
    // One brush per distinct color, not per entry: a match-all color rule on
    // a 100k folder must not overflow the per-entry 16-bit index.
    QHash<QRgb, std::uint16_t> palette;
    const auto brushIndexFor = [this, &palette](const QBrush& brush) -> std::uint16_t {
        const QRgb key = brush.color().rgba();
        const auto it = palette.constFind(key);
        if (it != palette.cend())
        {
            return *it;
        }
        const auto index = static_cast<std::uint16_t>(m_entryStyles.size() + 1);
        m_entryStyles.append(brush);
        palette.insert(key, index);
        return index;
    };
    // Without any assigned tag, skip the per-entry path normalization and
    // lookup completely (the common case over large folders).
    const bool anyTags = FileTags::hasAnyAssignments();
    const std::span<const Entry> entries = m_snapshot->entries();
    for (std::size_t i = 0; i < entries.size() && i < m_entryKeys.size(); ++i)
    {
        const QStringView name = m_snapshot->name(entries[i]);
        QBrush brush;
        for (const CompiledColorRule& rule : m_compiledColorRules)
        {
            if (rule.pattern.match(name.toString()).hasMatch())
            {
                brush = rule.brush;
                break;
            }
        }
        if (anyTags)
        {
            // Tags are keyed by full path; m_entryKeys already holds it, so
            // normalize once per entry here instead of per painted cell.
            const QStringList tags =
                FileTags::tagsForNormalizedPath(FileTags::normalizedPathKey(m_entryKeys[i]));
            if (!tags.isEmpty())
            {
                m_entryTagSuffixes.insert(static_cast<std::uint32_t>(i),
                                          tags.join(QStringLiteral(", ")));
                if (brush.style() == Qt::NoBrush)
                {
                    if (const QColor tagColor = FileTags::colorForTag(tags.constFirst()); tagColor.isValid())
                    {
                        brush = QBrush(tagColor);
                    }
                }
            }
        }
        if (brush.style() != Qt::NoBrush)
        {
            m_entryStyleIndex[i] = brushIndexFor(brush);
        }
    }
}

void FileTableModel::refreshTagStyles()
{
    if (m_snapshot == nullptr)
    {
        return;
    }
    rebuildEntryStyles();
    if (!m_displayRows.isEmpty())
    {
        emit dataChanged(index(0, 0), index(static_cast<int>(m_displayRows.size()) - 1, ColumnCount - 1));
    }
}

void FileTableModel::shrinkSparseContainers()
{
    shrinkIfSparse(m_baseOrder);
    shrinkIfSparse(m_order);
    shrinkIfSparse(m_displayRows);
    shrinkIfSparse(m_rowByPath);
    shrinkIfSparse(m_nameKeyArena);
    shrinkIfSparse(m_nameKeyOffsets);
    shrinkIfSparse(m_entryKeys);
    shrinkIfSparse(m_cutFlags);
    shrinkIfSparse(m_entryStyleIndex);
    shrinkIfSparse(m_entryStyles);
    shrinkIfSparse(m_entryTagSuffixes);
    shrinkIfSparse(m_dirtySizeRows);
    shrinkIfSparse(m_dirtyInfoRows);
    shrinkIfSparse(m_dirtyHashRows);
    shrinkIfSparse(m_dirtyGitRows);
    shrinkIfSparse(m_unavailableSizePaths);
}

void FileTableModel::rebuildCutFlags()
{
    m_cutFlags.assign(m_entryKeys.size(), 0);
    if (m_cutPaths.isEmpty())
    {
        return;
    }
    for (std::size_t i = 0; i < m_entryKeys.size(); ++i)
    {
        m_cutFlags[i] = m_cutPaths.contains(m_entryKeys[i].toLower());
    }
}

void FileTableModel::rebuildRowIndex()
{
    // Path -> display row index for O(1) async-result lookup (replaces the
    // former linear scan per size/info/hash result). Rebuilt whenever the
    // display rows or the directory change: snapshot, filter, sort,
    // grouping, hidden/extension/attribute filters and setDirectory().
    // The keys are precomputed once per snapshot (m_entryKeys), so this is
    // a plain hash build, without any per-row path joining.
    m_rowByPath.clear();
    if (m_snapshot == nullptr)
    {
        return;
    }
    m_rowByPath.reserve(static_cast<qsizetype>(m_displayRows.size()));
    for (int row = 0; row < m_displayRows.size(); ++row)
    {
        const DisplayRow& displayRow = m_displayRows.at(static_cast<std::size_t>(row));
        if (displayRow.isGroup || displayRow.isUp || displayRow.entryIndex >= m_entryKeys.size())
        {
            continue;
        }
        m_rowByPath.insert(m_entryKeys[displayRow.entryIndex], row);
    }
}

int FileTableModel::rowForPath(const QString& path) const
{
    const QString key = rowIndexKey(path);
    const auto exact = m_rowByPath.constFind(key);
    if (exact != m_rowByPath.cend())
    {
        return *exact;
    }
    // Fallback for a spelling that differs only in case (Windows paths are
    // normally case-insensitive): accepted only when exactly one row matches.
    // Two entries differing only by case (possible on case-sensitive shares)
    // stay ambiguous instead of silently picking one.
    int match = -1;
    for (auto it = m_rowByPath.cbegin(); it != m_rowByPath.cend(); ++it)
    {
        if (it.key().compare(key, Qt::CaseInsensitive) != 0)
        {
            continue;
        }
        if (match >= 0)
        {
            return -1; // ambiguous
        }
        match = it.value();
    }
    return match;
}

void FileTableModel::scheduleChangeFlush()
{
    if (m_changeFlushTimer == nullptr)
    {
        m_changeFlushTimer = new QTimer(this);
        m_changeFlushTimer->setSingleShot(true);
        m_changeFlushTimer->setInterval(20);
        connect(m_changeFlushTimer, &QTimer::timeout, this, &FileTableModel::flushPendingChanges);
    }
    if (!m_changeFlushTimer->isActive())
    {
        m_changeFlushTimer->start();
    }
}

void FileTableModel::flushPendingChanges()
{
    const auto emitRanges = [this](QSet<int>& rows, int firstColumn, int lastColumn) {
        if (rows.isEmpty())
        {
            return;
        }
        QList<int> sorted(rows.begin(), rows.end());
        std::sort(sorted.begin(), sorted.end());
        rows.clear();
        int rangeStart = sorted.first();
        int previous = rangeStart;
        const auto emitRange = [this, firstColumn, lastColumn](int first, int last) {
            const int maxRow = rowCount() - 1;
            if (first <= maxRow)
            {
                emit dataChanged(index(first, firstColumn), index(qMin(last, maxRow), lastColumn));
            }
        };
        for (int i = 1; i < sorted.size(); ++i)
        {
            if (sorted.at(i) == previous + 1)
            {
                previous = sorted.at(i);
                continue;
            }
            emitRange(rangeStart, previous);
            rangeStart = previous = sorted.at(i);
        }
        emitRange(rangeStart, previous);
    };
    emitRanges(m_dirtySizeRows, SizeColumn, SizeColumn);
    emitRanges(m_dirtyInfoRows, OwnerColumn, CountColumn);
    emitRanges(m_dirtyHashRows, HashColumn, HashColumn);
    emitRanges(m_dirtyGitRows, GitColumn, GitColumn);
}

int FileTableModel::groupBucketFor(std::uint32_t entryIndex) const
{
    const Entry& entry = m_snapshot->entries()[entryIndex];
    if (entry.isDirectory())
    {
        return 0;
    }
    if (entry.size < 1024ULL)
    {
        return 1;
    }
    if (entry.size < 1024ULL * 1024ULL)
    {
        return 2;
    }
    if (entry.size < 1024ULL * 1024ULL * 1024ULL)
    {
        return 3;
    }
    return 4;
}

QString FileTableModel::groupTitleFor(std::uint32_t entryIndex) const
{
    const Entry& entry = m_snapshot->entries()[entryIndex];
    const QStringView name = m_snapshot->name(entry);
    switch (m_groupMode)
    {
    case GroupMode::Extension:
    {
        const QStringView ext = extensionOf(name);
        return ext.isEmpty() ? tr("No extension") : u'.' + ext.toString().toUpper();
    }
    case GroupMode::Type:
        return typeText(entry, name);
    case GroupMode::Size:
        switch (groupBucketFor(entryIndex))
        {
        case 0:
            return tr("Folders");
        case 1:
            return tr("Under 1 KB");
        case 2:
            return tr("1 KB to 1 MB");
        case 3:
            return tr("1 MB to 1 GB");
        default:
            return tr("Over 1 GB");
        }
    case GroupMode::ModifiedDay:
    {
        const QDateTime dateTime = fileTimeToDateTime(entry.times.modified);
        return dateTime.isValid() ? dateTime.toString(QStringLiteral("yyyy-MM-dd")) : tr("No date");
    }
    case GroupMode::ModifiedMonth:
    {
        const QDateTime dateTime = fileTimeToDateTime(entry.times.modified);
        return dateTime.isValid() ? dateTime.toString(QStringLiteral("yyyy-MM")) : tr("No date");
    }
    case GroupMode::Attributes:
    {
        const QString text = attributesText(entry.attributes);
        return text.isEmpty() ? tr("None") : text;
    }
    case GroupMode::None:
        return {};
    }
    return {};
}

int FileTableModel::compareGroupKeys(std::uint32_t lhs, std::uint32_t rhs) const noexcept
{
    if (m_groupMode == GroupMode::Size)
    {
        const int lhsBucket = groupBucketFor(lhs);
        const int rhsBucket = groupBucketFor(rhs);
        return lhsBucket < rhsBucket ? -1 : (lhsBucket > rhsBucket ? 1 : 0);
    }
    return naturalCompare(groupTitleFor(lhs), groupTitleFor(rhs));
}

const Entry& FileTableModel::entryForRow(int row) const noexcept
{
    return m_snapshot->entries()[m_displayRows.at(static_cast<std::size_t>(row)).entryIndex];
}

std::uint32_t FileTableModel::entryIndexForRow(int row) const noexcept
{
    return m_displayRows.at(static_cast<std::size_t>(row)).entryIndex;
}

QStringView FileTableModel::nameView(const QModelIndex& index) const noexcept
{
    if (!index.isValid() || m_snapshot == nullptr || isGroupRow(index.row()) || isUpRow(index.row()))
    {
        return {};
    }
    return m_snapshot->name(entryForRow(index.row()));
}

const Entry* FileTableModel::entryAt(const QModelIndex& index) const noexcept
{
    if (!index.isValid() || m_snapshot == nullptr || isGroupRow(index.row()) || isUpRow(index.row()))
    {
        return nullptr;
    }
    return &entryForRow(index.row());
}

QString FileTableModel::widthSampleText(int row, int column) const
{
    if (m_snapshot == nullptr || row < 0 || row >= static_cast<int>(m_displayRows.size()) || column < 0
        || column >= ColumnCount)
    {
        return {};
    }
    const DisplayRow& displayRow = m_displayRows.at(static_cast<std::size_t>(row));
    if (displayRow.isUp)
    {
        return column == NameColumn ? QStringLiteral("..") : QString{};
    }
    if (displayRow.isGroup)
    {
        return column == NameColumn ? displayRow.groupTitle : QString{};
    }
    const Entry& entry = m_snapshot->entries()[displayRow.entryIndex];
    const QStringView name = m_snapshot->name(entry);
    // Only this row's text matters, so the exact-case path is built here;
    // unlike data() this never requests anything from a lazy service.
    const auto exactPath = [this, name] { return joinPath(m_directory, name.toString()); };
    switch (column)
    {
    case NameColumn:
    {
        QString text = name.toString();
        if (m_dirBrackets && entry.isDirectory())
        {
            text = u'[' + text + u']';
        }
        return text; // tag annotations are omitted: Name is the flexible column
    }
    case SizeColumn:
        if (!entry.isDirectory())
        {
            return formatFileSize(entry.size, m_exactFileSizes);
        }
        if (m_directorySizes != nullptr)
        {
            if (const auto size = m_directorySizes->cachedSize(exactPath()))
            {
                return formatFileSize(*size, m_exactFileSizes);
            }
        }
        return QStringLiteral("<DIR>");
    case TypeColumn:
        return typeText(entry, name);
    case ModifiedColumn:
        return fileTimeToDateTime(entry.times.modified)
            .toString(m_showCentury ? QStringLiteral("dd.MM.yyyy HH:mm") : QStringLiteral("dd.MM.yy HH:mm"));
    case AttributesColumn:
        return attributesText(entry.attributes);
    case HashColumn:
        if (entry.isDirectory() || m_entryInfos == nullptr)
        {
            return {};
        }
        return m_entryInfos->cachedHash(exactPath()).value_or(QString{});
    case GitColumn:
        if (m_gitStatuses == nullptr)
        {
            return {};
        }
        return m_gitStatuses->cachedStatus(m_directory, exactPath()).value_or(QString{});
    default: // Owner/Version/Manufacturer/Count: cached entry info only
        if (m_entryInfos == nullptr)
        {
            return {};
        }
        if (const auto info = m_entryInfos->cachedInfo(exactPath()))
        {
            switch (column)
            {
            case OwnerColumn:
                return info->owner;
            case VersionColumn:
                return info->version;
            case ManufacturerColumn:
                return info->manufacturer;
            case CountColumn:
                return entry.isDirectory() && info->hasChildCount ? QString::number(info->childCount) : QString{};
            default:
                return {};
            }
        }
        return {};
    }
}

int FileTableModel::rowCount(const QModelIndex& parent) const
{
    if (parent.isValid())
    {
        return 0;
    }
    return static_cast<int>(m_displayRows.size());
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
    if (!index.isValid() || m_snapshot == nullptr || index.row() >= static_cast<int>(m_displayRows.size()))
    {
        return {};
    }

    if (isGroupRow(index.row()) || isUpRow(index.row()))
    {
        const bool upRow = isUpRow(index.row());
        switch (role)
        {
        case Qt::DisplayRole:
            if (index.column() != NameColumn)
            {
                return {};
            }
            return upRow ? QVariant(QStringLiteral(".."))
                         : m_displayRows.at(static_cast<std::size_t>(index.row())).groupTitle;
        case Qt::FontRole:
        {
            if (upRow)
            {
                return {};
            }
            QFont font;
            font.setBold(true);
            return font;
        }
        case Qt::BackgroundRole:
            return upRow ? QVariant{}
                         : QBrush(QApplication::palette().color(QPalette::Active, QPalette::Midlight));
        case Qt::TextAlignmentRole:
            return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
        case Qt::DecorationRole:
            return (upRow && index.column() == NameColumn) ? QVariant(upRowIcon()) : QVariant{};
        default:
            return {};
        }
    }

    const Entry& entry = entryForRow(index.row());
    const QStringView name = m_snapshot->name(entry);

    switch (role)
    {
    case Qt::DisplayRole:
        switch (index.column())
        {
        case NameColumn: {
            // Zero-copy for untagged rows: wraps the arena pointer without
            // allocating. Tagged rows append their cached tag names.
            QString nameText = QString::fromRawData(reinterpret_cast<const QChar*>(name.data()), name.size());
            if (m_dirBrackets && entry.isDirectory())
            {
                nameText = u'[' + nameText + u']';
            }
            const std::uint32_t entryIndex = entryIndexForRow(index.row());
            const auto tagIt = m_entryTagSuffixes.constFind(entryIndex);
            if (tagIt != m_entryTagSuffixes.cend())
            {
                nameText += QStringLiteral(" [") + *tagIt + u']';
            }
            return nameText;
        }
        case SizeColumn:
        {
            if (!entry.isDirectory())
            {
                return formatFileSize(entry.size, m_exactFileSizes);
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
                return formatFileSize(*size, m_exactFileSizes);
            }
            if (m_unavailableSizePaths.contains(rowIndexKey(path)))
            {
                // The service gave up on this tree (traversal limit): show
                // a placeholder instead of spinning on "<DIR>" forever.
                return QStringLiteral("\u2014");
            }
            m_directorySizes->request(path); // filled asynchronously, then dataChanged
            return QStringLiteral("<DIR>");
        }
        case TypeColumn:
            return typeText(entry, name);
        case ModifiedColumn:
            return fileTimeToDateTime(entry.times.modified)
                .toString(m_showCentury ? QStringLiteral("dd.MM.yyyy HH:mm") : QStringLiteral("dd.MM.yy HH:mm"));
        case AttributesColumn:
            return attributesText(entry.attributes);
        case OwnerColumn:
        case VersionColumn:
        case ManufacturerColumn:
        case CountColumn:
        {
            if (m_entryInfos == nullptr)
            {
                return {};
            }
            const QString path = joinPath(m_directory, name.toString());
            const auto info = m_entryInfos->cachedInfo(path);
            if (!info)
            {
                m_entryInfos->request(path); // filled asynchronously, then dataChanged
                return {};
            }
            switch (index.column())
            {
            case OwnerColumn:
                return info->owner;
            case VersionColumn:
                return info->version;
            case ManufacturerColumn:
                return info->manufacturer;
            default: // CountColumn
                return entry.isDirectory() && info->hasChildCount ? QString::number(info->childCount)
                                                                     : QString{};
            }
        }
        case HashColumn:
        {
            if (entry.isDirectory() || m_entryInfos == nullptr)
            {
                return {};
            }
            const QString path = joinPath(m_directory, name.toString());
            if (const auto hash = m_entryInfos->cachedHash(path))
            {
                return *hash;
            }
            m_entryInfos->requestHash(path); // filled asynchronously, then dataChanged
            return {};
        }
        case GitColumn:
        {
            if (m_gitStatuses == nullptr)
            {
                return {};
            }
            const QString path = joinPath(m_directory, name.toString());
            if (const auto status = m_gitStatuses->cachedStatus(m_directory, path))
            {
                return *status;
            }
            m_gitStatuses->request(m_directory); // filled asynchronously, then dataChanged
            return {};
        }
        default:
            return {};
        }
    case Qt::ForegroundRole:
    {
        // Cut flags and styles are cached. Age uses the same clock sample
        // across columns and rows until the next refresh.
        const std::uint32_t entryIndex = entryIndexForRow(index.row());
        if (entryIndex >= m_cutFlags.size() || entryIndex >= m_entryStyleIndex.size())
        {
            return {};
        }
        if (m_cutFlags[entryIndex])
        {
            return QBrush(fcappearance::customColor(QStringLiteral("panels"), QStringLiteral("CutFile"),
                                                    QColor(128, 128, 128)));
        }
        const recent::Age age = recentAge(entry, name, m_recentNow, m_recentMaxAgeHours);
        if (age != recent::Age::Normal)
        {
            return QBrush(recent::color(age));
        }
        const std::uint16_t style = m_entryStyleIndex[entryIndex];
        if (style != 0 && style <= m_entryStyles.size())
        {
            return m_entryStyles.at(style - 1);
        }
        if (index.column() == NameColumn && entry.isDirectory())
        {
            const QColor folder = fcappearance::customColor(QStringLiteral("panels"), QStringLiteral("Folder"), {});
            if (folder.isValid())
            {
                return QBrush(folder);
            }
        }
        return {};
    }
    case Qt::DecorationRole:
        if (index.column() == NameColumn)
        {
            return entry.isDirectory() ? folderIcon() : fileIcon();
        }
        return {};
    case Qt::TextAlignmentRole:
        if (index.column() == SizeColumn || index.column() == CountColumn)
        {
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        }
        return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
    case Qt::ToolTipRole:
        if (index.column() == HashColumn && m_entryInfos != nullptr)
        {
            const auto hash = m_entryInfos->cachedHash(joinPath(m_directory, name.toString()));
            if (hash.has_value() && !hash->isEmpty())
            {
                const QString algorithm = m_entryInfos->hashAlgorithm();
                const QString display =
                    algorithm.startsWith(QStringLiteral("SHA")) && algorithm.size() > 3
                        ? QStringLiteral("SHA-%1").arg(algorithm.mid(3))
                        : algorithm;
                return tr("%1: %2").arg(display, *hash);
            }
            return {};
        }
        if (index.column() == GitColumn && m_gitStatuses != nullptr)
        {
            const auto status =
                m_gitStatuses->cachedStatus(m_directory, joinPath(m_directory, name.toString()));
            return status.has_value() ? QVariant(GitStatusService::statusDescription(*status)) : QVariant{};
        }
        return {};
    case AttributesRole:
        return entry.attributes;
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
        // Headers align like their data: Size/Count are right-aligned, the rest left.
        const bool rightAligned = section == SizeColumn || section == CountColumn;
        return static_cast<int>((rightAligned ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    }
    if (role == Qt::ToolTipRole)
    {
        if (section == HashColumn)
        {
            return tr("Click the header to switch the hash algorithm");
        }
        if (section == GitColumn)
        {
            return tr("Git status of the entry (M modified, ?? untracked, ! ignored, = unmodified)");
        }
        return QAbstractTableModel::headerData(section, orientation, role);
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
        return tr("Date");
    case AttributesColumn:
        return tr("Attr");
    case OwnerColumn:
        return tr("Owner");
    case VersionColumn:
        return tr("Version");
    case ManufacturerColumn:
        return tr("Manufacturer");
    case HashColumn:
    {
        if (m_entryInfos == nullptr)
        {
            return tr("Hash");
        }
        const QString algorithm = m_entryInfos->hashAlgorithm();
        const QString display = algorithm.startsWith(QStringLiteral("SHA")) && algorithm.size() > 3
                                    ? QStringLiteral("SHA-%1").arg(algorithm.mid(3))
                                    : algorithm;
        return tr("Hash (%1)").arg(display);
    }
    case CountColumn:
        return tr("Items");
    case GitColumn:
        return tr("Git");
    default:
        return {};
    }
}

Qt::ItemFlags FileTableModel::flags(const QModelIndex& index) const
{
    if (index.isValid() && isGroupRow(index.row()))
    {
        return Qt::ItemIsEnabled; // visible header, but not selectable/draggable
    }
    if (index.isValid() && isUpRow(index.row()))
    {
        return Qt::ItemIsEnabled | Qt::ItemIsSelectable; // ".." activates on double-click only
    }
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
        if (!index.isValid() || index.column() != NameColumn || isUpRow(index.row()))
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
    return Qt::CopyAction | Qt::MoveAction | Qt::LinkAction;
}

Qt::DropActions FileTableModel::supportedDropActions() const
{
    return Qt::CopyAction | Qt::MoveAction | Qt::LinkAction;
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
    case OwnerColumn:
    case VersionColumn:
    case ManufacturerColumn:
    {
        if (m_entryInfos == nullptr)
        {
            return 0;
        }
        const auto textOf = [this, column](const Entry&, const QStringView entryName) {
            const auto info = m_entryInfos->cachedInfo(joinPath(m_directory, entryName.toString()));
            if (!info)
            {
                return QString{};
            }
            switch (column)
            {
            case OwnerColumn:
                return info->owner;
            case VersionColumn:
                return info->version;
            default:
                return info->manufacturer;
            }
        };
        return naturalCompare(textOf(lhs, lhsName), textOf(rhs, rhsName));
    }
    case HashColumn:
    {
        if (m_entryInfos == nullptr)
        {
            return 0;
        }
        const QString lhsHash =
            m_entryInfos->cachedHash(joinPath(m_directory, lhsName.toString())).value_or(QString{});
        const QString rhsHash =
            m_entryInfos->cachedHash(joinPath(m_directory, rhsName.toString())).value_or(QString{});
        return lhsHash.compare(rhsHash);
    }
    case CountColumn:
    {
        const auto countOf = [this](const Entry& entry, const QStringView entryName) -> quint64 {
            if (!entry.isDirectory() || m_entryInfos == nullptr)
            {
                return 0;
            }
            const auto info = m_entryInfos->cachedInfo(joinPath(m_directory, entryName.toString()));
            return info && info->hasChildCount ? info->childCount : 0;
        };
        const quint64 lhsCount = countOf(lhs, lhsName);
        const quint64 rhsCount = countOf(rhs, rhsName);
        return lhsCount < rhsCount ? -1 : (lhsCount > rhsCount ? 1 : 0);
    }
    case GitColumn:
    {
        const auto statusOf = [this](const QStringView entryName) -> QString {
            if (m_gitStatuses == nullptr)
            {
                return {};
            }
            return m_gitStatuses->cachedStatus(m_directory, joinPath(m_directory, entryName.toString()))
                .value_or(QString{});
        };
        return statusOf(lhsName).compare(statusOf(rhsName));
    }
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
    // The Qt view calls this for plain header clicks: a single sort key.
    // (Multi-key sorting goes through setSortKeys.)
    m_sortKeys = {{column, order}};
    if (m_snapshot == nullptr || m_baseOrder.size() < 2)
    {
        return;
    }
    if (m_groupMode != GroupMode::None)
    {
        // With group header rows the display-row mapping changes wholesale;
        // a model reset is simpler and safe enough for a re-sort.
        beginResetModel();
        rebuildUnsafe();
        endResetModel();
        return;
    }

    emit layoutAboutToBeChanged();
    const QModelIndexList persistent = persistentIndexList();
    // Persistent rows are display rows (they include the ".." row and group
    // headers), not entry indices, so map through the old display layout.
    const QList<DisplayRow> oldDisplayRows = m_displayRows;

    sortOrder();
    filterNameOrder();
    buildDisplayRows();

    std::vector<std::uint32_t> newPosition(m_snapshot->size());
    for (std::uint32_t row = 0; row < static_cast<std::uint32_t>(m_order.size()); ++row)
    {
        newPosition[m_order[row]] = row;
    }
    std::vector<int> newDisplayRow(m_snapshot->size(), -1);
    for (int row = 0; row < static_cast<int>(m_displayRows.size()); ++row)
    {
        const DisplayRow& displayRow = m_displayRows.at(static_cast<std::size_t>(row));
        if (!displayRow.isGroup && !displayRow.isUp)
        {
            newDisplayRow[displayRow.entryIndex] = row;
        }
    }

    QModelIndexList updated;
    updated.reserve(persistent.size());
    for (const QModelIndex& index : persistent)
    {
        const int oldRow = index.row();
        if (oldRow < 0 || oldRow >= static_cast<int>(oldDisplayRows.size()))
        {
            updated.push_back(index);
            continue;
        }
        const DisplayRow& displayRow = oldDisplayRows.at(static_cast<std::size_t>(oldRow));
        if (displayRow.isGroup || displayRow.isUp)
        {
            updated.push_back(index); // the ".." row stays first
            continue;
        }
        const int row = newDisplayRow[displayRow.entryIndex];
        updated.push_back(row >= 0 ? this->index(row, index.column()) : index);
    }
    changePersistentIndexList(persistent, updated);

    emit layoutChanged();
}

int migratedSortColumn(int oldSortColumn)
{
    // Original: Name=0, Extension=1, Size=2, Type=3, Modified=4, Attributes=5, FolderSize=6.
    // Current:  Name=0, Size=1, Type=2, Modified=3, Attributes=4 (+ appended columns).
    if (oldSortColumn == 1)
    {
        return FileTableModel::TypeColumn; // was Extension; Type sorts by extension too
    }
    if (oldSortColumn == 6)
    {
        return FileTableModel::SizeColumn; // was Folder Size; sizes now live in Size
    }
    const int mapped = oldSortColumn > 1 ? oldSortColumn - 1 : oldSortColumn;
    return std::clamp(mapped, 0, static_cast<int>(FileTableModel::AttributesColumn));
}

int migratedSortColumnV2(int oldSortColumn)
{
    // V2: Name=0, Size=1, Type=2, Modified=3, Attributes=4, FolderSize=5.
    if (oldSortColumn == 5) // was FolderSize in the V2 numbering
    {
        return FileTableModel::SizeColumn; // folder sizes now live in Size
    }
    return std::clamp(oldSortColumn, 0, static_cast<int>(FileTableModel::AttributesColumn));
}

QStringList migratedColumnWidths(const QStringList& oldWidths)
{
    // Default widths of the appended columns (Owner, Version, Manufacturer,
    // Hash, Count, Git), matching PanelWidget's defaults.
    static const QStringList appendedDefaults = {QStringLiteral("120"), QStringLiteral("110"),
                                                 QStringLiteral("140"), QStringLiteral("110"),
                                                 QStringLiteral("90"), QStringLiteral("60")};
    if (static_cast<int>(oldWidths.size()) == FileTableModel::ColumnCount)
    {
        return oldWidths; // already in the current numbering
    }

    QStringList migrated;
    if (oldWidths.size() == 5)
    {
        migrated = oldWidths; // five-column generation; just append defaults
    }
    else if (oldWidths.size() == 6)
    {
        migrated = oldWidths.mid(0, 5); // V2 list: drop the trailing Folder Size width
    }
    else if (oldWidths.size() == FileTableModel::ColumnCount - 1)
    {
        migrated = oldWidths; // pre-Git current list; only the Git width is appended below
        migrated.append(appendedDefaults.last());
        return migrated;
    }
    else if (oldWidths.size() == 7)
    {
        // Original list: drop the Extension width (index 1) and the trailing
        // Folder Size width.
        for (qsizetype index = 0; index < oldWidths.size() - 1; ++index)
        {
            if (index != 1)
            {
                migrated.append(oldWidths.at(index));
            }
        }
    }
    else
    {
        return {}; // unknown shape: caller falls back to defaults
    }
    migrated.append(appendedDefaults);
    return migrated;
}

} // namespace fc
