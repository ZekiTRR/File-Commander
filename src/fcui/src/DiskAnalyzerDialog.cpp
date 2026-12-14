#include "fcui/DiskAnalyzerDialog.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fcwin/DirectoryReader.h"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFontMetrics>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRectF>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QSizePolicy>
#include <QSplitter>
#include <QStandardPaths>
#include <QTableView>
#include <QTabWidget>
#include <QTimer>
#include <QToolTip>
#include <QUrl>
#include <QVBoxLayout>
#include <QVariant>
#include <QtConcurrentRun>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fc {

// One file of the bounded "largest files" set. Only the top N are ever kept.
struct AnalyzedFile
{
    QString name;
    QString folder;
    std::uint64_t size = 0;
};

namespace {

// FILE_ATTRIBUTE_REPARSE_POINT from windows.h, repeated here so this UI file
// stays free of <windows.h>. Junctions and directory symlinks carry it.
constexpr std::uint32_t reparsePointAttribute = 0x400;
constexpr std::size_t maxLargestFiles = 200;
constexpr std::size_t maxTreemapTiles = 64;
constexpr std::uint32_t noDirectory = std::numeric_limits<std::uint32_t>::max();

QString formatSize(std::uint64_t bytes)
{
    constexpr std::array<const char*, 5> units{"B", "KB", "MB", "GB", "TB"};
    double value = static_cast<double>(bytes);
    std::size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < units.size())
    {
        value /= 1024.0;
        ++unit;
    }
    if (unit == 0)
    {
        return DiskAnalyzerDialog::tr("%1 B").arg(static_cast<qulonglong>(bytes));
    }
    return DiskAnalyzerDialog::tr("%1 %2").arg(QString::number(value, 'f', 1), QLatin1String(units[unit]));
}

QString formatDuration(qint64 milliseconds)
{
    if (milliseconds < 1000)
    {
        return DiskAnalyzerDialog::tr("%1 ms").arg(milliseconds);
    }
    const double seconds = static_cast<double>(milliseconds) / 1000.0;
    if (seconds < 60.0)
    {
        return DiskAnalyzerDialog::tr("%1 s").arg(QString::number(seconds, 'f', 1));
    }
    const qint64 wholeSeconds = milliseconds / 1000;
    return DiskAnalyzerDialog::tr("%1 min %2 s").arg(wholeSeconds / 60).arg(wholeSeconds % 60);
}

bool sizeGreater(const AnalyzedFile& left, const AnalyzedFile& right) noexcept
{
    return left.size > right.size;
}

// Lowercase extension with dot ("" when none), WinDirStat-style.
QString extensionOf(QStringView name)
{
    const qsizetype dot = name.lastIndexOf(u'.');
    if (dot <= 0 || dot == name.size() - 1)
    {
        return {};
    }
    return QString(name.sliced(dot)).toLower();
}

// WinDirStat equalized cushion palette (TreeMap.h DefaultCushionColors
// passed through MakeBrightColor(c, 0.6)): ranks 0..17 by extension
// bytes descending, everything beyond shares the last (grey) color.
const QColor kExtensionPalette[] = {
    QColor(QStringLiteral("#6565FF")), QColor(QStringLiteral("#FF6565")), QColor(QStringLiteral("#65FF65")),
    QColor(QStringLiteral("#E5E500")), QColor(QStringLiteral("#00E5E5")), QColor(QStringLiteral("#E500E5")),
    QColor(QStringLiteral("#FFC10A")), QColor(QStringLiteral("#2C9EFF")), QColor(QStringLiteral("#FF2C9E")),
    QColor(QStringLiteral("#9EFF2C")), QColor(QStringLiteral("#C10AFF")), QColor(QStringLiteral("#2CFF9E")),
    QColor(QStringLiteral("#FF0AC1")), QColor(QStringLiteral("#0AC1FF")), QColor(QStringLiteral("#FF9E2C")),
    QColor(QStringLiteral("#0AFFC1")), QColor(QStringLiteral("#9E2CFF")), QColor(QStringLiteral("#999999")),
};
constexpr std::size_t extensionPaletteCount = std::size(kExtensionPalette);

// WinDirStat folder-branch palette (first 6 of its 8-color cycle are
// enough for sibling assignment at one level).
const QColor kFolderPalette[] = {
    QColor(QStringLiteral("#4F9DE8")), QColor(QStringLiteral("#47AD80")), QColor(QStringLiteral("#E69F00")),
    QColor(QStringLiteral("#D55E00")), QColor(QStringLiteral("#A887E0")), QColor(QStringLiteral("#56B4E9")),
    QColor(QStringLiteral("#CC79A7")), QColor(QStringLiteral("#E6CD46")),
};

QString findGitBashExecutable()
{
    QString exe = QStandardPaths::findExecutable(QStringLiteral("git-bash.exe"));
    if (!exe.isEmpty())
    {
        return exe;
    }
    const QString gitExe = QStandardPaths::findExecutable(QStringLiteral("git.exe"));
    if (!gitExe.isEmpty())
    {
        const QString candidate =
            QFileInfo(QFileInfo(gitExe).absolutePath()).absolutePath() + QStringLiteral("/git-bash.exe");
        if (QFileInfo::exists(candidate))
        {
            return candidate;
        }
    }
    const QStringList candidates = {
        QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
            + QStringLiteral("/Programs/Git/git-bash.exe"),
        QStringLiteral("C:/Program Files/Git/git-bash.exe"),
        QStringLiteral("C:/Program Files (x86)/Git/git-bash.exe"),
    };
    for (const QString& candidate : candidates)
    {
        if (QFileInfo::exists(candidate))
        {
            return candidate;
        }
    }
    return {};
}

// ';'-separated wildcard masks -> anchored case-insensitive regexes
// matched against leaf name and full native path (CompareDialog-style).
std::vector<QRegularExpression> compileExclusionPatterns(const QString& text)
{
    std::vector<QRegularExpression> patterns;
    const QStringList parts = text.split(u';', Qt::SkipEmptyParts);
    for (const QString& part : parts)
    {
        const QString pattern = part.trimmed();
        if (pattern.isEmpty())
        {
            continue;
        }
        patterns.push_back(
            QRegularExpression(QStringLiteral("^(?:") + QRegularExpression::wildcardToRegularExpression(pattern)
                               + QStringLiteral(")$"),
                               QRegularExpression::CaseInsensitiveOption));
    }
    return patterns;
}

bool matchesExclusions(const std::vector<QRegularExpression>& patterns, QStringView leafName,
                       const QString& nativeFullPath, bool* evaluated)
{
    *evaluated = !patterns.empty();
    if (patterns.empty())
    {
        return false;
    }
    const QString leaf = leafName.toString();
    for (const QRegularExpression& pattern : patterns)
    {
        if (pattern.match(leaf).hasMatch() || pattern.match(nativeFullPath).hasMatch())
        {
            return true;
        }
    }
    return false;
}

} // namespace

// Shared between the dialog and the scan workers. Workers write the
// tree under mergeMutex (deque elements stay address-stable across
// push_backs); the UI thread only reads counters while the scan runs
// and the tree once the future has finished (happens-before via join).
struct DiskAnalyzerDialog::ScanContext
{
    struct DirectoryRecord
    {
        QString path;
        std::vector<std::uint32_t> childDirectories;
        std::vector<AnalyzedFile> topFiles; // largest direct files, bounded
        std::uint64_t totalSize = 0;
        std::uint64_t fileCount = 0;
        std::uint64_t directFileSize = 0;
        std::uint32_t directFileCount = 0;
        std::uint32_t parent = noDirectory;
    };

    struct ExtensionTotal
    {
        std::uint64_t bytes = 0;
        std::uint64_t count = 0;
    };

    struct ExtensionLegendEntry
    {
        QString extension;
        QColor color;
        std::uint64_t bytes = 0;
        std::uint64_t count = 0;
    };

    QString rootPath;
    // deque: element references stay valid across push_back from many
    // workers (children are always appended after their parent).
    std::deque<DirectoryRecord> directories;
    std::vector<AnalyzedFile> largestFiles; // global top-N heap (mergeMutex)
    std::unordered_map<QString, ExtensionTotal> extensionTotals; // mergeMutex
    std::unordered_map<QString, QColor> extensionColors;         // finalized
    std::vector<ExtensionLegendEntry> extensionLegend;           // finalized, bytes desc
    std::vector<QRegularExpression> excludePatterns;             // read-only during scan

    std::mutex mergeMutex;
    std::atomic<std::uint64_t> storedTopFiles{0};

    std::atomic<bool> cancelled{false};
    std::atomic<std::uint64_t> filesSeen{0};
    std::atomic<std::uint64_t> directoriesSeen{0};
    std::atomic<std::uint64_t> bytesSeen{0};
    std::atomic<std::uint64_t> readErrors{0};

    std::mutex currentMutex;
    QString currentDirectory;
};

constexpr std::size_t maxTopFilesPerDirectory = 24;
constexpr std::uint64_t maxStoredTopFilesTotal = 400000;

// Squarified treemap of the largest children of the current directory.
// Left click drills into a directory tile, right click goes up one level.
class TreemapWidget final : public QWidget
{
public:
    struct Entry
    {
        QString name;
        QString sizeText;
        QString tooltip;
        QString fullPath;
        QString extension;
        QColor color;
        std::uint64_t size = 0;
        int directoryIndex = -1;
        bool isFile = false;
    };

    explicit TreemapWidget(QWidget* parent = nullptr);

    void setEntries(std::vector<Entry> entries);
    void setEmptyText(const QString& text);
    // Empty clears: file tiles not matching are dimmed, matching get
    // a white outline (WinDirStat extension highlight).
    void setHighlightExtension(const QString& extension);

    std::function<void(int)> onDirectoryActivated;
    std::function<void()> onGoUpRequested;
    std::function<void(const Entry&, const QPoint&)> onTileContextMenu;
    std::function<void(const QString&)> onFileActivated;

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    struct Tile
    {
        QRectF rect;
        QString name;
        QString sizeText;
        QString tooltip;
        QString fullPath;
        QString extension;
        QColor color;
        std::uint64_t size = 0;
        int directoryIndex = -1;
        bool isFile = false;
    };

    void relayout();
    [[nodiscard]] const Tile* tileAt(const QPointF& position) const;

    std::vector<Entry> m_entries;
    std::vector<Tile> m_tiles;
    QString m_emptyText;
    QString m_highlightExtension;
    int m_hovered = -1;
};

// Plain table model over the bounded largest-files set; no cell widgets.
class LargestFilesModel final : public QAbstractTableModel
{
public:
    enum Column
    {
        NameColumn = 0,
        FolderColumn,
        SizeColumn,
        ColumnCount,
    };

    explicit LargestFilesModel(QObject* parent = nullptr)
        : QAbstractTableModel(parent)
    {
    }

    void setRows(std::vector<AnalyzedFile> rows)
    {
        beginResetModel();
        m_rows = std::move(rows);
        rebuildFilter();
        endResetModel();
    }

    // Legend double-click target. active=false clears the filter;
    // an active empty extension filters extension-less files.
    void setExtensionFilter(const QString& extension, bool active = true)
    {
        if (extension == m_extensionFilter && active == m_filterActive)
        {
            return;
        }
        beginResetModel();
        m_extensionFilter = extension;
        m_filterActive = active;
        rebuildFilter();
        endResetModel();
    }

    [[nodiscard]] const AnalyzedFile* fileAt(int row) const
    {
        if (row < 0 || row >= static_cast<int>(m_filtered.size()))
        {
            return nullptr;
        }
        return &m_rows[static_cast<std::size_t>(m_filtered[static_cast<std::size_t>(row)])];
    }

    [[nodiscard]] QString folderAt(int row) const
    {
        const AnalyzedFile* file = fileAt(row);
        return file != nullptr ? file->folder : QString{};
    }

    [[nodiscard]] QString pathAt(int row) const
    {
        const AnalyzedFile* file = fileAt(row);
        return file != nullptr ? joinPath(file->folder, file->name) : QString{};
    }

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : static_cast<int>(m_filtered.size());
    }

    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : ColumnCount;
    }

    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override
    {
        const AnalyzedFile* file = fileAt(index.row());
        if (!index.isValid() || file == nullptr)
        {
            return {};
        }
        if (role == Qt::DisplayRole)
        {
            switch (index.column())
            {
            case NameColumn:
                return file->name;
            case FolderColumn:
                return QDir::toNativeSeparators(file->folder);
            case SizeColumn:
                return formatSize(file->size);
            default:
                return {};
            }
        }
        if (role == Qt::ToolTipRole)
        {
            return QDir::toNativeSeparators(joinPath(file->folder, file->name));
        }
        if (role == Qt::TextAlignmentRole && index.column() == SizeColumn)
        {
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        }
        return {};
    }

    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        {
            return QAbstractTableModel::headerData(section, orientation, role);
        }
        switch (section)
        {
        case NameColumn:
            return DiskAnalyzerDialog::tr("Name");
        case FolderColumn:
            return DiskAnalyzerDialog::tr("Folder");
        case SizeColumn:
            return DiskAnalyzerDialog::tr("Size");
        default:
            return {};
        }
    }

private:
    void rebuildFilter()
    {
        m_filtered.clear();
        m_filtered.reserve(m_rows.size());
        for (int i = 0; i < static_cast<int>(m_rows.size()); ++i)
        {
            if (!m_filterActive
                || extensionOf(QStringView(m_rows[static_cast<std::size_t>(i)].name)) == m_extensionFilter)
            {
                m_filtered.push_back(i);
            }
        }
    }

    std::vector<AnalyzedFile> m_rows;
    std::vector<int> m_filtered;
    QString m_extensionFilter;
    bool m_filterActive = false;
};

// Child-directory table for the directory currently shown in the treemap.
class DirectoriesModel final : public QAbstractTableModel
{
public:
    enum Column
    {
        NameColumn = 0,
        SizeColumn,
        PercentColumn,
        FilesColumn,
        ColumnCount,
    };

    struct Row
    {
        QString name;
        QString path;
        std::uint64_t size = 0;
        std::uint64_t files = 0;
        std::uint32_t directoryIndex = 0;
    };

    explicit DirectoriesModel(QObject* parent = nullptr)
        : QAbstractTableModel(parent)
    {
    }

    void setRows(std::vector<Row> rows, std::uint64_t parentTotalSize)
    {
        beginResetModel();
        m_rows = std::move(rows);
        m_parentTotalSize = parentTotalSize;
        endResetModel();
    }

    [[nodiscard]] QString pathAt(int row) const
    {
        if (row < 0 || row >= static_cast<int>(m_rows.size()))
        {
            return {};
        }
        return m_rows[static_cast<std::size_t>(row)].path;
    }

    [[nodiscard]] std::uint32_t directoryIndexAt(int row) const
    {
        if (row < 0 || row >= static_cast<int>(m_rows.size()))
        {
            return 0;
        }
        return m_rows[static_cast<std::size_t>(row)].directoryIndex;
    }

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
    }

    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : ColumnCount;
    }

    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= static_cast<int>(m_rows.size()))
        {
            return {};
        }
        const Row& row = m_rows[static_cast<std::size_t>(index.row())];
        if (role == Qt::DisplayRole)
        {
            switch (index.column())
            {
            case NameColumn:
                return row.name;
            case SizeColumn:
                return formatSize(row.size);
            case PercentColumn:
                return m_parentTotalSize > 0
                           ? QString::number(100.0 * static_cast<double>(row.size)
                                                 / static_cast<double>(m_parentTotalSize),
                                             'f', 1)
                                 + QStringLiteral("%")
                           : QStringLiteral("-");
            case FilesColumn:
                return QString::number(static_cast<qulonglong>(row.files));
            default:
                return {};
            }
        }
        if (role == Qt::ToolTipRole)
        {
            return QDir::toNativeSeparators(row.path);
        }
        if (role == Qt::TextAlignmentRole
            && (index.column() == SizeColumn || index.column() == PercentColumn
                || index.column() == FilesColumn))
        {
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        }
        return {};
    }

    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        {
            return QAbstractTableModel::headerData(section, orientation, role);
        }
        switch (section)
        {
        case NameColumn:
            return DiskAnalyzerDialog::tr("Name");
        case SizeColumn:
            return DiskAnalyzerDialog::tr("Size");
        case PercentColumn:
            return DiskAnalyzerDialog::tr("%");
        case FilesColumn:
            return DiskAnalyzerDialog::tr("Files");
        default:
            return {};
        }
    }

private:
    std::vector<Row> m_rows;
    std::uint64_t m_parentTotalSize = 0;
};

// Extension legend: per-extension totals ranked by bytes (WinDirStat
// style), colored by rank palette.
class ExtensionLegendModel final : public QAbstractTableModel
{
public:
    enum Column
    {
        ExtensionColumn = 0,
        SizeColumn,
        PercentColumn,
        FilesColumn,
        ColumnCount,
    };

    struct Row
    {
        QString extension;
        QColor color;
        std::uint64_t bytes = 0;
        std::uint64_t count = 0;
    };

    explicit ExtensionLegendModel(QObject* parent = nullptr)
        : QAbstractTableModel(parent)
    {
    }

    void setRows(std::vector<Row> rows, std::uint64_t totalBytes)
    {
        beginResetModel();
        m_rows = std::move(rows);
        m_totalBytes = totalBytes;
        endResetModel();
    }

    [[nodiscard]] QString extensionAt(int row) const
    {
        if (row < 0 || row >= static_cast<int>(m_rows.size()))
        {
            return {};
        }
        return m_rows[static_cast<std::size_t>(row)].extension;
    }

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
    }

    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : ColumnCount;
    }

    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= static_cast<int>(m_rows.size()))
        {
            return {};
        }
        const Row& row = m_rows[static_cast<std::size_t>(index.row())];
        if (role == Qt::BackgroundRole && index.column() == ExtensionColumn && row.color.isValid())
        {
            return QBrush(row.color);
        }
        if (role == Qt::DisplayRole)
        {
            switch (index.column())
            {
            case ExtensionColumn:
                return row.extension.isEmpty() ? DiskAnalyzerDialog::tr("(no extension)") : row.extension;
            case SizeColumn:
                return formatSize(row.bytes);
            case PercentColumn:
                return m_totalBytes > 0
                           ? QString::number(100.0 * static_cast<double>(row.bytes)
                                                 / static_cast<double>(m_totalBytes),
                                             'f', 1)
                                 + QStringLiteral("%")
                           : QStringLiteral("-");
            case FilesColumn:
                return QString::number(static_cast<qulonglong>(row.count));
            default:
                return {};
            }
        }
        if (role == Qt::TextAlignmentRole
            && (index.column() == SizeColumn || index.column() == PercentColumn
                || index.column() == FilesColumn))
        {
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        }
        return {};
    }

    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        {
            return QAbstractTableModel::headerData(section, orientation, role);
        }
        switch (section)
        {
        case ExtensionColumn:
            return DiskAnalyzerDialog::tr("Extension");
        case SizeColumn:
            return DiskAnalyzerDialog::tr("Size");
        case PercentColumn:
            return DiskAnalyzerDialog::tr("%");
        case FilesColumn:
            return DiskAnalyzerDialog::tr("Files");
        default:
            return {};
        }
    }

private:
    std::vector<Row> m_rows;
    std::uint64_t m_totalBytes = 0;
};

std::shared_ptr<DiskAnalyzerDialog::ScanContext> DiskAnalyzerDialog::runScan(std::shared_ptr<ScanContext> context)
{
    auto& directories = context->directories;
    directories.push_back(ScanContext::DirectoryRecord{});
    directories.front().path = context->rootPath;

    // Parallel directory workers over a shared LIFO queue (WinDirStat
    // model): enumeration happens outside the lock, all merges into
    // the tree/aggregates happen in one short locked section per
    // directory. Deque element references stay valid across push_backs.
    struct WorkQueue
    {
        std::mutex mutex;
        std::condition_variable condition;
        std::vector<std::uint32_t> stack{0};
        int activeWorkers = 0;
        bool finished = false;
    };
    auto queue = std::make_shared<WorkQueue>();

    const auto cancelled = [&context] { return context->cancelled.load(std::memory_order_relaxed); };

    const auto processDirectory = [&, context](std::uint32_t directoryIndex) {
        const QString directoryPath = context->directories[directoryIndex].path;
        {
            const std::lock_guard lock(context->currentMutex);
            context->currentDirectory = directoryPath;
        }
        context->directoriesSeen.fetch_add(1, std::memory_order_relaxed);

        auto snapshot = win::readDirectory(directoryPath);
        if (!snapshot)
        {
            context->readErrors.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const DirectorySnapshotPtr& listing = *snapshot;

        std::vector<ScanContext::DirectoryRecord> newChildren;
        std::vector<AnalyzedFile> localFiles;
        std::vector<AnalyzedFile> localTop;
        std::unordered_map<QString, ScanContext::ExtensionTotal> localExtensions;
        std::uint64_t directSize = 0;
        std::uint32_t directCount = 0;
        const QString nativeDirectoryPath = QDir::toNativeSeparators(directoryPath);

        for (const Entry& entry : listing->entries())
        {
            if (cancelled())
            {
                break;
            }
            const QStringView leafName = listing->name(entry);
            const bool isReparsePoint = (entry.attributes & reparsePointAttribute) != 0;
            if (entry.kind == EntryKind::Directory)
            {
                if (isReparsePoint)
                {
                    continue; // Never follow junctions or directory symlinks.
                }
                bool excluded = false;
                if (!context->excludePatterns.empty())
                {
                    const QString nativeFull = QDir::toNativeSeparators(joinPath(directoryPath, leafName.toString()));
                    matchesExclusions(context->excludePatterns, leafName, nativeFull, &excluded);
                }
                if (excluded)
                {
                    continue;
                }
                ScanContext::DirectoryRecord child;
                child.path = joinPath(directoryPath, leafName.toString());
                child.parent = directoryIndex;
                newChildren.push_back(std::move(child));
            }
            else if (entry.kind == EntryKind::File)
            {
                bool excluded = false;
                if (!context->excludePatterns.empty())
                {
                    const QString nativeFull = QDir::toNativeSeparators(joinPath(directoryPath, leafName.toString()));
                    matchesExclusions(context->excludePatterns, leafName, nativeFull, &excluded);
                }
                if (excluded)
                {
                    continue;
                }
                directSize += entry.size;
                ++directCount;
                context->filesSeen.fetch_add(1, std::memory_order_relaxed);
                context->bytesSeen.fetch_add(entry.size, std::memory_order_relaxed);

                AnalyzedFile file;
                file.name = leafName.toString();
                file.folder = directoryPath;
                file.size = entry.size;
                ScanContext::ExtensionTotal& totals = localExtensions[extensionOf(leafName)];
                totals.bytes += entry.size;
                ++totals.count;

                // Per-directory top-K (bounded heap) for treemap file tiles.
                if (localTop.size() < maxTopFilesPerDirectory)
                {
                    localTop.push_back(file);
                    std::push_heap(localTop.begin(), localTop.end(), sizeGreater);
                }
                else if (!localTop.empty() && file.size > localTop.front().size)
                {
                    std::pop_heap(localTop.begin(), localTop.end(), sizeGreater);
                    localTop.back() = file;
                    std::push_heap(localTop.begin(), localTop.end(), sizeGreater);
                }
                localFiles.push_back(std::move(file));
            }
        }

        {
            const std::lock_guard lock(context->mergeMutex);
            ScanContext::DirectoryRecord& record = directories[directoryIndex];
            record.directFileSize += directSize;
            record.directFileCount += directCount;
            if (context->storedTopFiles.load(std::memory_order_relaxed) <= maxStoredTopFilesTotal)
            {
                record.topFiles = localTop;
                context->storedTopFiles.fetch_add(localTop.size(), std::memory_order_relaxed);
            }
            std::vector<std::uint32_t> newIndexes;
            newIndexes.reserve(newChildren.size());
            for (ScanContext::DirectoryRecord& child : newChildren)
            {
                const std::uint32_t childIndex = static_cast<std::uint32_t>(directories.size());
                child.parent = directoryIndex;
                directories.push_back(std::move(child));
                directories[directoryIndex].childDirectories.push_back(childIndex);
                newIndexes.push_back(childIndex);
            }
            {
                // Queue has its own mutex (waited on by workers); lock
                // order here is mergeMutex -> queue mutex, never reversed.
                const std::lock_guard queueLock(queue->mutex);
                for (const std::uint32_t childIndex : newIndexes)
                {
                    queue->stack.push_back(childIndex);
                }
            }
            for (const AnalyzedFile& file : localFiles)
            {
                auto& largest = context->largestFiles;
                if (largest.size() < maxLargestFiles)
                {
                    largest.push_back(file);
                    std::push_heap(largest.begin(), largest.end(), sizeGreater);
                }
                else if (!largest.empty() && file.size > largest.front().size)
                {
                    std::pop_heap(largest.begin(), largest.end(), sizeGreater);
                    largest.back() = file;
                    std::push_heap(largest.begin(), largest.end(), sizeGreater);
                }
            }
            for (const auto& [extension, totals] : localExtensions)
            {
                ScanContext::ExtensionTotal& merged = context->extensionTotals[extension];
                merged.bytes += totals.bytes;
                merged.count += totals.count;
            }
        }
        queue->condition.notify_all();
    };

    const auto workerLoop = [&queue, &processDirectory, cancelled] {
        while (true)
        {
            std::uint32_t directoryIndex = 0;
            {
                std::unique_lock lock(queue->mutex);
                queue->condition.wait(lock, [&queue, cancelled] {
                    return cancelled() || !queue->stack.empty() || queue->finished;
                });
                if (cancelled())
                {
                    queue->finished = true;
                    queue->condition.notify_all();
                    return;
                }
                if (queue->stack.empty())
                {
                    if (queue->activeWorkers == 0)
                    {
                        queue->finished = true;
                        queue->condition.notify_all();
                        return;
                    }
                    continue;
                }
                directoryIndex = queue->stack.back();
                queue->stack.pop_back();
                ++queue->activeWorkers;
            }
            processDirectory(directoryIndex);
            {
                const std::lock_guard lock(queue->mutex);
                --queue->activeWorkers;
                if (queue->stack.empty() && queue->activeWorkers == 0)
                {
                    queue->finished = true;
                }
            }
            queue->condition.notify_all();
        }
    };

    const unsigned hardware = std::thread::hardware_concurrency();
    const int workerCount = static_cast<int>(std::clamp(hardware == 0 ? 4u : hardware * 2u, 2u, 8u));
    std::vector<std::thread> workers;
    workers.reserve(static_cast<std::size_t>(workerCount));
    for (int i = 0; i < workerCount; ++i)
    {
        workers.emplace_back(workerLoop);
    }
    for (std::thread& worker : workers)
    {
        worker.join();
    }

    // Totals bottom-up: a child is always appended after its parent, so reverse
    // index order visits every child before the directories that contain it.
    for (std::size_t index = directories.size(); index-- > 0;)
    {
        ScanContext::DirectoryRecord& record = directories[index];
        std::uint64_t totalSize = record.directFileSize;
        std::uint64_t fileCount = record.directFileCount;
        for (const std::uint32_t child : record.childDirectories)
        {
            totalSize += directories[child].totalSize;
            fileCount += directories[child].fileCount;
        }
        record.totalSize = totalSize;
        record.fileCount = fileCount;
    }

    std::sort(context->largestFiles.begin(), context->largestFiles.end(),
              [](const AnalyzedFile& left, const AnalyzedFile& right) { return left.size > right.size; });

    // Extension ranking: distinct palette colors for the top-18
    // extensions by bytes, everything beyond shares the last color.
    std::vector<ScanContext::ExtensionLegendEntry> legend;
    legend.reserve(context->extensionTotals.size());
    for (const auto& [extension, totals] : context->extensionTotals)
    {
        legend.push_back(ScanContext::ExtensionLegendEntry{extension, {}, totals.bytes, totals.count});
    }
    std::sort(legend.begin(), legend.end(), [](const ScanContext::ExtensionLegendEntry& left,
                                                const ScanContext::ExtensionLegendEntry& right) {
        return left.bytes > right.bytes;
    });
    for (std::size_t rank = 0; rank < legend.size(); ++rank)
    {
        const QColor color = kExtensionPalette[std::min(rank, extensionPaletteCount - 1)];
        legend[rank].color = color;
        context->extensionColors.insert_or_assign(legend[rank].extension, color);
    }
    context->extensionLegend = std::move(legend);
    return context;
}

TreemapWidget::TreemapWidget(QWidget* parent)
    : QWidget(parent)
{
    setMouseTracking(true);
    setMinimumHeight(160);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void TreemapWidget::setEntries(std::vector<Entry> entries)
{
    m_entries = std::move(entries);
    m_hovered = -1;
    relayout();
    update();
}

void TreemapWidget::setEmptyText(const QString& text)
{
    m_emptyText = text;
    update();
}

void TreemapWidget::setHighlightExtension(const QString& extension)
{
    m_highlightExtension = extension;
    update();
}

void TreemapWidget::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    relayout();
}

void TreemapWidget::relayout()
{
    m_tiles.clear();
    m_tiles.reserve(m_entries.size());
    for (const Entry& entry : m_entries)
    {
        m_tiles.push_back(Tile{QRectF(), entry.name, entry.sizeText, entry.tooltip, entry.fullPath, entry.extension,
                             entry.color, entry.size, entry.directoryIndex, entry.isFile});
    }
    const QRectF bounds = QRectF(rect()).adjusted(2.0, 2.0, -2.0, -2.0);
    if (m_tiles.empty() || bounds.width() <= 0.0 || bounds.height() <= 0.0)
    {
        return;
    }

    std::sort(m_tiles.begin(), m_tiles.end(), [](const Tile& left, const Tile& right) {
        return left.size > right.size;
    });

    double total = 0.0;
    for (const Tile& tile : m_tiles)
    {
        total += static_cast<double>(tile.size);
    }
    if (total <= 0.0)
    {
        return;
    }

    // Areas are normalized once against the full bounds, so the remaining
    // rectangle always has exactly the area of the remaining items.
    std::vector<double> areas(m_tiles.size());
    const double boundsArea = bounds.width() * bounds.height();
    for (std::size_t index = 0; index < m_tiles.size(); ++index)
    {
        areas[index] = static_cast<double>(m_tiles[index].size) / total * boundsArea;
    }

    const auto worstAspect = [&areas](std::size_t start, std::size_t count, double side) {
        double sum = 0.0;
        double smallest = std::numeric_limits<double>::max();
        double largest = 0.0;
        for (std::size_t index = start; index < start + count; ++index)
        {
            const double area = areas[index];
            sum += area;
            smallest = std::min(smallest, area);
            largest = std::max(largest, area);
        }
        if (sum <= 0.0 || smallest <= 0.0)
        {
            return std::numeric_limits<double>::max();
        }
        const double sideSquared = side * side;
        return std::max(sideSquared * largest / (sum * sum), sum * sum / (sideSquared * smallest));
    };

    QRectF remaining = bounds;
    const auto placeRow = [this, &areas, &remaining](std::size_t start, std::size_t count) {
        double sum = 0.0;
        for (std::size_t index = start; index < start + count; ++index)
        {
            sum += areas[index];
        }
        if (sum <= 0.0)
        {
            return;
        }
        if (remaining.width() >= remaining.height())
        {
            const double columnWidth = sum / remaining.height();
            double y = remaining.top();
            for (std::size_t index = start; index < start + count; ++index)
            {
                const double height = areas[index] / columnWidth;
                m_tiles[index].rect = QRectF(remaining.left(), y, columnWidth, height);
                y += height;
            }
            remaining.setLeft(remaining.left() + columnWidth);
        }
        else
        {
            const double rowHeight = sum / remaining.width();
            double x = remaining.left();
            for (std::size_t index = start; index < start + count; ++index)
            {
                const double width = areas[index] / rowHeight;
                m_tiles[index].rect = QRectF(x, remaining.top(), width, rowHeight);
                x += width;
            }
            remaining.setTop(remaining.top() + rowHeight);
        }
    };

    std::size_t rowStart = 0;
    std::size_t rowCount = 0;
    std::size_t next = 0;
    while (next < m_tiles.size())
    {
        if (remaining.width() <= 0.0 || remaining.height() <= 0.0)
        {
            break;
        }
        const double side = std::min(remaining.width(), remaining.height());
        if (rowCount == 0 || worstAspect(rowStart, rowCount + 1, side) <= worstAspect(rowStart, rowCount, side))
        {
            ++rowCount;
            ++next;
        }
        else
        {
            placeRow(rowStart, rowCount);
            rowStart = next;
            rowCount = 0;
        }
    }
    if (rowCount > 0)
    {
        placeRow(rowStart, rowCount);
    }
}

const TreemapWidget::Tile* TreemapWidget::tileAt(const QPointF& position) const
{
    for (const Tile& tile : m_tiles)
    {
        if (tile.rect.contains(position))
        {
            return &tile;
        }
    }
    return nullptr;
}

void TreemapWidget::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.fillRect(rect(), palette().color(QPalette::Base));

    if (m_tiles.empty())
    {
        painter.setPen(palette().color(QPalette::PlaceholderText));
        painter.drawText(rect(), Qt::AlignCenter, m_emptyText);
        return;
    }

    for (std::size_t index = 0; index < m_tiles.size(); ++index)
    {
        const Tile& tile = m_tiles[index];
        if (tile.rect.width() <= 0.5 || tile.rect.height() <= 0.5)
        {
            continue;
        }
        const QRectF inner = tile.rect.adjusted(1.0, 1.0, -1.0, -1.0);
        QColor color = tile.color;
        if (!color.isValid())
        {
            const int hue = (static_cast<int>(index) * 53 + 190) % 360;
            color = QColor::fromHsv(hue, 120, 215);
        }
        const bool highlighted =
            !m_highlightExtension.isEmpty() && tile.isFile && tile.extension == m_highlightExtension;
        if (!m_highlightExtension.isEmpty() && tile.isFile && !highlighted)
        {
            const int gray = (color.red() + color.green() + color.blue()) / 3;
            color = QColor(static_cast<int>(color.red() * 0.35 + gray * 0.65),
                           static_cast<int>(color.green() * 0.35 + gray * 0.65),
                           static_cast<int>(color.blue() * 0.35 + gray * 0.65));
        }
        if (static_cast<int>(index) == m_hovered)
        {
            color = color.lighter(112);
        }
        painter.fillRect(inner, color);
        if (highlighted)
        {
            QPen outline(Qt::white, 2.0);
            painter.setPen(outline);
            painter.drawRect(inner.adjusted(1.0, 1.0, -1.0, -1.0));
        }
        painter.setPen(palette().color(QPalette::Window));
        painter.drawRect(inner);

        if (inner.width() < 46.0 || inner.height() < 18.0)
        {
            continue;
        }

        const QRectF textRect = inner.adjusted(4.0, 2.0, -4.0, -2.0);
        QFont labelFont = font();
        if (inner.height() > 34.0)
        {
            labelFont.setBold(true);
        }
        painter.setFont(labelFont);
        painter.setPen(QColor(25, 25, 25));
        painter.setClipRect(textRect);
        const QFontMetrics metrics(labelFont);
        painter.drawText(textRect,
                         Qt::AlignLeft | Qt::AlignTop,
                         metrics.elidedText(tile.name, Qt::ElideMiddle, static_cast<int>(textRect.width())));
        if (inner.height() > 34.0)
        {
            painter.setFont(font());
            painter.drawText(textRect, Qt::AlignLeft | Qt::AlignBottom, tile.sizeText);
        }
        painter.setClipping(false);
    }
}

void TreemapWidget::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::RightButton)
    {
        const Tile* tile = tileAt(event->position());
        if (tile != nullptr && onTileContextMenu)
        {
            Entry entry;
            entry.name = tile->name;
            entry.sizeText = tile->sizeText;
            entry.tooltip = tile->tooltip;
            entry.fullPath = tile->fullPath;
            entry.extension = tile->extension;
            entry.color = tile->color;
            entry.size = tile->size;
            entry.directoryIndex = tile->directoryIndex;
            entry.isFile = tile->isFile;
            onTileContextMenu(entry, event->globalPosition().toPoint());
            return;
        }
        if (onGoUpRequested)
        {
            onGoUpRequested();
        }
        return;
    }
    const Tile* tile = tileAt(event->position());
    if (event->button() == Qt::LeftButton && tile != nullptr && tile->directoryIndex >= 0 && onDirectoryActivated)
    {
        onDirectoryActivated(tile->directoryIndex);
        return;
    }
    QWidget::mousePressEvent(event);
}

void TreemapWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
    const Tile* tile = tileAt(event->position());
    if (event->button() == Qt::LeftButton && tile != nullptr && tile->isFile && onFileActivated)
    {
        onFileActivated(tile->fullPath);
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void TreemapWidget::mouseMoveEvent(QMouseEvent* event)
{
    const Tile* tile = tileAt(event->position());
    const int index = tile != nullptr ? static_cast<int>(tile - m_tiles.data()) : -1;
    if (index != m_hovered)
    {
        m_hovered = index;
        if (tile != nullptr && !tile->tooltip.isEmpty())
        {
            setCursor(tile->directoryIndex >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
            QToolTip::showText(event->globalPosition().toPoint(), tile->tooltip, this);
        }
        else
        {
            setCursor(Qt::ArrowCursor);
            QToolTip::hideText();
        }
        update();
    }
    QWidget::mouseMoveEvent(event);
}

void TreemapWidget::leaveEvent(QEvent* event)
{
    if (m_hovered != -1)
    {
        m_hovered = -1;
        update();
    }
    QToolTip::hideText();
    QWidget::leaveEvent(event);
}

DiskAnalyzerDialog::DiskAnalyzerDialog(const QString& rootPath, QWidget* parent)
    : QDialog(parent)
    , m_rootPath(QDir::cleanPath(rootPath))
{
    setWindowTitle(tr("Disk Space Analyzer"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(1080, 760);

    m_summaryLabel = new QLabel(this);
    m_currentLabel = new QLabel(this);
    m_currentLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_pathLabel = new QLabel(this);
    m_pathLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_pathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);

    m_progress = new QProgressBar(this);
    m_progress->setTextVisible(false);
    m_progress->setRange(0, 0);

    m_upButton = new QPushButton(tr("&Up"), this);
    m_upButton->setEnabled(false);
    m_cancelButton = new QPushButton(tr("&Cancel"), this);
    m_closeButton = new QPushButton(tr("Close"), this);

    m_treemap = new TreemapWidget(this);
    m_treemap->setObjectName(QStringLiteral("diskTreemap"));
    m_treemap->setEmptyText(tr("No data to display."));
    m_treemap->onDirectoryActivated = [this](int directoryIndex) {
        showDirectory(static_cast<std::uint32_t>(directoryIndex));
    };
    m_treemap->onGoUpRequested = [this] { navigateUp(); };
    m_treemap->onTileContextMenu = [this](const TreemapWidget::Entry& entry, const QPoint& position) {
        if (!entry.fullPath.isEmpty())
        {
            showItemContextMenu(position, entry.fullPath, !entry.isFile);
        }
    };
    m_treemap->onFileActivated = [this](const QString& path) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    };

    m_filesModel = new LargestFilesModel(this);
    m_filesView = new QTableView(this);
    m_filesView->setObjectName(QStringLiteral("largestFilesView"));
    m_filesView->setModel(m_filesModel);
    m_filesView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_filesView->setSelectionMode(QAbstractItemView::SingleSelection);
    m_filesView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_filesView->setAlternatingRowColors(true);
    m_filesView->setWordWrap(false);
    m_filesView->verticalHeader()->setVisible(false);
    m_filesView->horizontalHeader()->setSectionResizeMode(LargestFilesModel::NameColumn, QHeaderView::Stretch);
    m_filesView->horizontalHeader()->setSectionResizeMode(LargestFilesModel::FolderColumn, QHeaderView::Stretch);
    m_filesView->horizontalHeader()->setSectionResizeMode(LargestFilesModel::SizeColumn, QHeaderView::ResizeToContents);
    m_filesView->setToolTip(tr("Double-click a file to open its folder."));
    m_filesView->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_filesView, &QTableView::customContextMenuRequested, this, [this](const QPoint& position) {
        const QModelIndex index = m_filesView->indexAt(position);
        if (index.isValid())
        {
            showItemContextMenu(m_filesView->viewport()->mapToGlobal(position),
                                m_filesModel->pathAt(index.row()), false);
        }
    });

    m_dirsModel = new DirectoriesModel(this);
    m_dirsView = new QTableView(this);
    m_dirsView->setObjectName(QStringLiteral("directoriesView"));
    m_dirsView->setModel(m_dirsModel);
    m_dirsView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_dirsView->setSelectionMode(QAbstractItemView::SingleSelection);
    m_dirsView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_dirsView->setAlternatingRowColors(true);
    m_dirsView->setWordWrap(false);
    m_dirsView->verticalHeader()->setVisible(false);
    m_dirsView->horizontalHeader()->setSectionResizeMode(DirectoriesModel::NameColumn, QHeaderView::Stretch);
    m_dirsView->horizontalHeader()->setSectionResizeMode(DirectoriesModel::SizeColumn,
                                                        QHeaderView::ResizeToContents);
    m_dirsView->horizontalHeader()->setSectionResizeMode(DirectoriesModel::PercentColumn,
                                                        QHeaderView::ResizeToContents);
    m_dirsView->horizontalHeader()->setSectionResizeMode(DirectoriesModel::FilesColumn,
                                                        QHeaderView::ResizeToContents);
    m_dirsView->setToolTip(tr("Double-click a folder to open it in the treemap."));
    m_dirsView->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_dirsView, &QTableView::customContextMenuRequested, this, [this](const QPoint& position) {
        const QModelIndex index = m_dirsView->indexAt(position);
        if (index.isValid())
        {
            showItemContextMenu(m_dirsView->viewport()->mapToGlobal(position),
                                m_dirsModel->pathAt(index.row()), true);
        }
    });
    connect(m_dirsView, &QTableView::doubleClicked, this, [this](const QModelIndex& index) {
        showDirectory(m_dirsModel->directoryIndexAt(index.row()));
    });

    m_legendModel = new ExtensionLegendModel(this);
    m_legendView = new QTableView(this);
    m_legendView->setObjectName(QStringLiteral("extensionLegendView"));
    m_legendView->setModel(m_legendModel);
    m_legendView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_legendView->setSelectionMode(QAbstractItemView::SingleSelection);
    m_legendView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_legendView->setAlternatingRowColors(true);
    m_legendView->setWordWrap(false);
    m_legendView->verticalHeader()->setVisible(false);
    m_legendView->horizontalHeader()->setSectionResizeMode(ExtensionLegendModel::ExtensionColumn,
                                                          QHeaderView::Stretch);
    m_legendView->horizontalHeader()->setSectionResizeMode(ExtensionLegendModel::SizeColumn,
                                                           QHeaderView::ResizeToContents);
    m_legendView->horizontalHeader()->setSectionResizeMode(ExtensionLegendModel::PercentColumn,
                                                           QHeaderView::ResizeToContents);
    m_legendView->horizontalHeader()->setSectionResizeMode(ExtensionLegendModel::FilesColumn,
                                                           QHeaderView::ResizeToContents);
    m_legendView->setToolTip(tr("Select an extension to highlight its files in the treemap. "
                                "Double-click to filter the largest-files table."));
    connect(m_legendView->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex& current, const QModelIndex&) {
                m_treemap->setHighlightExtension(current.isValid() ? m_legendModel->extensionAt(current.row())
                                                                   : QString{});
            });
    connect(m_legendView, &QTableView::doubleClicked, this, [this](const QModelIndex& index) {
        m_filesModel->setExtensionFilter(m_legendModel->extensionAt(index.row()), true);
        if (m_bottomTabs != nullptr)
        {
            m_bottomTabs->setCurrentWidget(m_filesView);
        }
    });

    m_rootEdit = new QLineEdit(this);
    m_rootEdit->setObjectName(QStringLiteral("diskAnalyzerRootEdit"));
    m_rootEdit->setText(QDir::toNativeSeparators(m_rootPath));
    m_browseButton = new QPushButton(tr("Browse..."), this);
    m_rescanButton = new QPushButton(tr("Rescan"), this);
    m_excludeEdit = new QLineEdit(this);
    m_excludeEdit->setObjectName(QStringLiteral("diskAnalyzerExcludeEdit"));
    m_excludeEdit->setPlaceholderText(tr("Patterns separated by ';', e.g. *.tmp;node_modules"));
    m_excludeEdit->setToolTip(tr("Directories and files matching these patterns are skipped during scan."));
    m_excludeEdit->setText(Settings::instance().value(QStringLiteral("diskAnalyzer/excludeDirs")).toString());

    auto* navigationLayout = new QHBoxLayout;
    navigationLayout->addWidget(m_upButton);
    navigationLayout->addWidget(m_pathLabel, 1);

    auto* pathLayout = new QHBoxLayout;
    pathLayout->addWidget(new QLabel(tr("Folder:"), this));
    pathLayout->addWidget(m_rootEdit, 1);
    pathLayout->addWidget(m_browseButton);
    pathLayout->addWidget(m_rescanButton);

    auto* excludeLayout = new QHBoxLayout;
    excludeLayout->addWidget(new QLabel(tr("Exclude:"), this));
    excludeLayout->addWidget(m_excludeEdit, 1);

    auto* progressLayout = new QHBoxLayout;
    progressLayout->addWidget(m_progress, 2);
    progressLayout->addWidget(m_currentLabel, 3);

    auto* buttonLayout = new QHBoxLayout;
    buttonLayout->addStretch();
    buttonLayout->addWidget(m_cancelButton);
    buttonLayout->addWidget(m_closeButton);

    auto* treemapPanel = new QWidget(this);
    auto* treemapLayout = new QVBoxLayout(treemapPanel);
    treemapLayout->setContentsMargins(0, 0, 0, 0);
    treemapLayout->addLayout(navigationLayout);
    auto* treemapRowLayout = new QHBoxLayout;
    treemapRowLayout->setContentsMargins(0, 0, 0, 0);
    treemapRowLayout->addWidget(m_treemap, 3);
    treemapRowLayout->addWidget(m_legendView, 1);
    treemapLayout->addLayout(treemapRowLayout, 1);

    m_bottomTabs = new QTabWidget(this);
    m_bottomTabs->addTab(m_filesView, tr("Largest Files"));
    m_bottomTabs->addTab(m_dirsView, tr("Directories"));

    m_splitter = new QSplitter(Qt::Vertical, this);
    m_splitter->addWidget(treemapPanel);
    m_splitter->addWidget(m_bottomTabs);
    m_splitter->setStretchFactor(0, 3);
    m_splitter->setStretchFactor(1, 1);

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->addWidget(m_summaryLabel);
    mainLayout->addLayout(pathLayout);
    mainLayout->addLayout(excludeLayout);
    mainLayout->addLayout(progressLayout);
    mainLayout->addWidget(m_splitter, 1);
    mainLayout->addLayout(buttonLayout);

    connect(m_upButton, &QPushButton::clicked, this, &DiskAnalyzerDialog::navigateUp);
    connect(m_cancelButton, &QPushButton::clicked, this, &DiskAnalyzerDialog::requestCancel);
    connect(m_closeButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_filesView, &QTableView::doubleClicked, this, [this](const QModelIndex& index) {
        openContainingFolder(index.row());
    });
    connect(m_browseButton, &QPushButton::clicked, this, [this] {
        const QString selected = QFileDialog::getExistingDirectory(
            this, tr("Select Folder"), m_rootEdit->text().trimmed());
        if (!selected.isEmpty())
        {
            m_rootEdit->setText(QDir::toNativeSeparators(selected));
            restartScan();
        }
    });
    connect(m_rescanButton, &QPushButton::clicked, this, &DiskAnalyzerDialog::restartScan);
    connect(m_rootEdit, &QLineEdit::editingFinished, this, [this] { restartScan(); });

    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(200);
    connect(m_pollTimer, &QTimer::timeout, this, &DiskAnalyzerDialog::pollProgress);

    if (const QByteArray geometry = Settings::instance().value(QStringLiteral("diskAnalyzer/geometry")).toByteArray();
        !geometry.isEmpty())
    {
        restoreGeometry(geometry);
    }
    if (const QByteArray splitterState =
            Settings::instance().value(QStringLiteral("diskAnalyzer/splitter")).toByteArray();
        !splitterState.isEmpty())
    {
        m_splitter->restoreState(splitterState);
    }

    startScan();
}

DiskAnalyzerDialog::~DiskAnalyzerDialog()
{
    discardScan();
}

void DiskAnalyzerDialog::done(int result)
{
    Settings::instance().setValue(QStringLiteral("diskAnalyzer/geometry"), saveGeometry());
    if (m_splitter != nullptr)
    {
        Settings::instance().setValue(QStringLiteral("diskAnalyzer/splitter"), m_splitter->saveState());
    }
    discardScan();
    QDialog::done(result);
}

void DiskAnalyzerDialog::restartScan()
{
    const QString path = QDir::cleanPath(m_rootEdit->text().trimmed());
    if (path.isEmpty() || !QFileInfo(path).isDir())
    {
        m_summaryLabel->setText(tr("Select an existing folder to scan."));
        return;
    }
    m_rootPath = path;
    startScan();
}

void DiskAnalyzerDialog::startScan()
{
    if (m_context)
    {
        m_context->cancelled.store(true, std::memory_order_relaxed);
    }
    m_context = std::make_shared<ScanContext>();
    m_context->rootPath = m_rootPath;
    const QString excludeText = m_excludeEdit != nullptr ? m_excludeEdit->text() : QString{};
    m_context->excludePatterns = compileExclusionPatterns(excludeText);
    Settings::instance().setValue(QStringLiteral("diskAnalyzer/excludeDirs"), excludeText);

    ++m_generation;
    const std::uint64_t generation = m_generation;
    m_scanRunning = true;
    m_currentDirectory = 0;
    m_elapsed.start();

    m_progress->setRange(0, 0);
    m_cancelButton->setEnabled(true);
    m_pathLabel->setText(QDir::toNativeSeparators(m_rootPath));
    m_summaryLabel->setText(tr("Scanning %1 ...").arg(QDir::toNativeSeparators(m_rootPath)));
    m_currentLabel->clear();
    m_treemap->setEntries({});
    m_treemap->setHighlightExtension({});
    m_filesModel->setExtensionFilter({}, false);
    m_filesModel->setRows({});
    m_dirsModel->setRows({}, 0);
    m_legendModel->setRows({}, 0);
    m_upButton->setEnabled(false);

    m_pollTimer->start();

    auto* watcher = new QFutureWatcher<std::shared_ptr<ScanContext>>(this); // NOLINT: Qt-parented object
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation] {
        const std::shared_ptr<ScanContext> context = watcher->result();
        watcher->deleteLater();
        if (generation != m_generation || !context)
        {
            return; // Late result of a scan whose dialog was closed.
        }
        onScanFinished(context);
    });
    watcher->setFuture(QtConcurrent::run([context = m_context] { return runScan(context); }));
}

void DiskAnalyzerDialog::requestCancel()
{
    if (!m_scanRunning || !m_context)
    {
        return;
    }
    m_context->cancelled.store(true, std::memory_order_relaxed);
    m_cancelButton->setEnabled(false);
    m_currentLabel->setText(tr("Cancelling..."));
}

void DiskAnalyzerDialog::discardScan()
{
    ++m_generation;
    m_scanRunning = false;
    if (m_context)
    {
        m_context->cancelled.store(true, std::memory_order_relaxed);
    }
    if (m_pollTimer)
    {
        m_pollTimer->stop();
    }
}

void DiskAnalyzerDialog::pollProgress()
{
    if (!m_context)
    {
        return;
    }
    const std::uint64_t files = m_context->filesSeen.load(std::memory_order_relaxed);
    const std::uint64_t directories = m_context->directoriesSeen.load(std::memory_order_relaxed);
    const std::uint64_t bytes = m_context->bytesSeen.load(std::memory_order_relaxed);

    m_summaryLabel->setText(tr("Scanned %1 in %2 files and %3 folders (%4)")
                                .arg(formatSize(bytes))
                                .arg(static_cast<qulonglong>(files))
                                .arg(static_cast<qulonglong>(directories))
                                .arg(formatDuration(m_elapsed.elapsed())));

    QString current;
    {
        const std::lock_guard lock(m_context->currentMutex);
        current = m_context->currentDirectory;
    }
    if (m_context->cancelled.load(std::memory_order_relaxed))
    {
        m_currentLabel->setText(tr("Cancelling..."));
        return;
    }
    const QFontMetrics metrics(m_currentLabel->font());
    const int available = std::max(80, m_currentLabel->width() - 4);
    m_currentLabel->setText(metrics.elidedText(QDir::toNativeSeparators(current), Qt::ElideMiddle, available));
}

void DiskAnalyzerDialog::onScanFinished(const std::shared_ptr<ScanContext>& context)
{
    m_scanRunning = false;
    m_pollTimer->stop();
    m_progress->setRange(0, 1);
    m_progress->setValue(1);
    m_cancelButton->setEnabled(false);

    const bool cancelled = context->cancelled.load(std::memory_order_relaxed);
    m_currentLabel->setText(cancelled ? tr("Scan cancelled.") : tr("Scan complete."));

    const std::uint64_t files = context->filesSeen.load(std::memory_order_relaxed);
    const std::uint64_t directories = static_cast<std::uint64_t>(context->directories.size());
    const std::uint64_t errors = context->readErrors.load(std::memory_order_relaxed);
    const QString prefix = cancelled ? tr("Cancelled") : tr("Total");
    const std::uint64_t totalSize = context->directories.empty() ? 0 : context->directories.front().totalSize;

    QString summary = tr("%1: %2 in %3 files and %4 folders (%5)")
                          .arg(prefix, formatSize(totalSize))
                          .arg(static_cast<qulonglong>(files))
                          .arg(static_cast<qulonglong>(directories))
                          .arg(formatDuration(m_elapsed.elapsed()));
    if (errors > 0)
    {
        summary += tr(" - %1 folder(s) unreadable").arg(static_cast<qulonglong>(errors));
    }
    m_summaryLabel->setText(summary);

    m_filesModel->setRows(context->largestFiles);
    {
        std::vector<ExtensionLegendModel::Row> legendRows;
        legendRows.reserve(context->extensionLegend.size());
        for (const ScanContext::ExtensionLegendEntry& entry : context->extensionLegend)
        {
            legendRows.push_back(
                ExtensionLegendModel::Row{entry.extension, entry.color, entry.bytes, entry.count});
        }
        m_legendModel->setRows(std::move(legendRows), totalSize);
    }
    showDirectory(0);
}

void DiskAnalyzerDialog::showDirectory(std::uint32_t directoryIndex)
{
    if (!m_context || directoryIndex >= m_context->directories.size())
    {
        return;
    }
    const auto& directories = m_context->directories;
    const ScanContext::DirectoryRecord& directory = directories[directoryIndex];
    m_currentDirectory = directoryIndex;
    m_pathLabel->setText(QDir::toNativeSeparators(directory.path));
    m_upButton->setEnabled(directory.parent != noDirectory);

    struct Candidate
    {
        QString name;
        QString fullPath;
        QString extension;
        QColor color;
        std::uint64_t size = 0;
        int directoryIndex = -1;
        bool isFile = false;
    };
    std::vector<Candidate> candidates;
    candidates.reserve(directory.childDirectories.size() + directory.topFiles.size() + 1);

    // Child directories first (for the folder-branch palette ranks),
    // then individual largest direct files, then the remaining-files
    // aggregate ("Files" tile with the leftover direct size).
    std::vector<Candidate> dirCandidates;
    dirCandidates.reserve(directory.childDirectories.size());
    for (const std::uint32_t child : directory.childDirectories)
    {
        const QString& childPath = directories[child].path;
        const qsizetype slash = childPath.lastIndexOf(u'/');
        Candidate candidate;
        candidate.name = slash >= 0 ? childPath.mid(slash + 1) : childPath;
        candidate.fullPath = childPath;
        candidate.size = directories[child].totalSize;
        candidate.directoryIndex = static_cast<int>(child);
        dirCandidates.push_back(std::move(candidate));
    }
    std::sort(dirCandidates.begin(), dirCandidates.end(),
              [](const Candidate& left, const Candidate& right) { return left.size > right.size; });
    for (std::size_t rank = 0; rank < dirCandidates.size(); ++rank)
    {
        Candidate candidate = dirCandidates[rank];
        candidate.color = kFolderPalette[rank % std::size(kFolderPalette)];
        candidates.push_back(std::move(candidate));
    }

    std::vector<DirectoriesModel::Row> dirRows;
    dirRows.reserve(dirCandidates.size());
    for (const Candidate& candidate : dirCandidates)
    {
        dirRows.push_back(DirectoriesModel::Row{candidate.name, candidate.fullPath, candidate.size,
                                                 directories[static_cast<std::uint32_t>(candidate.directoryIndex)]
                                                     .fileCount,
                                                 static_cast<std::uint32_t>(candidate.directoryIndex)});
    }
    m_dirsModel->setRows(std::move(dirRows), directory.totalSize);

    std::uint64_t topFilesSize = 0;
    for (const AnalyzedFile& file : directory.topFiles)
    {
        Candidate candidate;
        candidate.name = file.name;
        candidate.fullPath = joinPath(directory.path, file.name);
        candidate.extension = extensionOf(QStringView(file.name));
        const auto colorIt = m_context->extensionColors.find(candidate.extension);
        candidate.color = colorIt != m_context->extensionColors.end() ? colorIt->second
                                                                      : kExtensionPalette[extensionPaletteCount - 1];
        candidate.size = file.size;
        candidate.isFile = true;
        topFilesSize += file.size;
        candidates.push_back(std::move(candidate));
    }
    if (directory.directFileSize > topFilesSize)
    {
        Candidate otherFiles;
        otherFiles.name = tr("Files");
        otherFiles.fullPath = directory.path;
        otherFiles.color = QColor(QStringLiteral("#7F7F7F"));
        otherFiles.size = directory.directFileSize - topFilesSize;
        candidates.push_back(std::move(otherFiles));
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& left, const Candidate& right) {
        return left.size > right.size;
    });

    const std::uint64_t levelTotal = std::max<std::uint64_t>(directory.totalSize, 1);
    const auto makeEntry = [levelTotal](const Candidate& candidate) {
        TreemapWidget::Entry entry;
        entry.name = candidate.name;
        entry.size = candidate.size;
        entry.sizeText = formatSize(candidate.size);
        entry.directoryIndex = candidate.directoryIndex;
        entry.fullPath = candidate.fullPath;
        entry.extension = candidate.extension;
        entry.color = candidate.color;
        entry.isFile = candidate.isFile;
        const double percent = 100.0 * static_cast<double>(candidate.size) / static_cast<double>(levelTotal);
        entry.tooltip = DiskAnalyzerDialog::tr("%1\n%2 (%3%)")
                            .arg(candidate.name, formatSize(candidate.size), QString::number(percent, 'f', 1));
        if (!candidate.fullPath.isEmpty())
        {
            entry.tooltip += QLatin1Char(u'\n') + QDir::toNativeSeparators(candidate.fullPath);
        }
        return entry;
    };

    const std::size_t shown = candidates.size() <= maxTreemapTiles ? candidates.size() : maxTreemapTiles - 1;
    std::vector<TreemapWidget::Entry> entries;
    entries.reserve(shown + 1);
    for (std::size_t index = 0; index < shown; ++index)
    {
        entries.push_back(makeEntry(candidates[index]));
    }
    std::uint64_t otherSize = 0;
    for (std::size_t index = shown; index < candidates.size(); ++index)
    {
        otherSize += candidates[index].size;
    }
    if (otherSize > 0)
    {
        TreemapWidget::Entry other = makeEntry(Candidate{});
        other.name = tr("Other");
        other.size = otherSize;
        other.sizeText = formatSize(otherSize);
        other.directoryIndex = -1;
        other.fullPath.clear();
        other.extension.clear();
        other.color = QColor(QStringLiteral("#7F7F7F"));
        other.isFile = false;
        const double percent = 100.0 * static_cast<double>(otherSize) / static_cast<double>(levelTotal);
        other.tooltip = DiskAnalyzerDialog::tr("%1\n%2 (%3%)")
                            .arg(other.name, formatSize(otherSize), QString::number(percent, 'f', 1));
        entries.push_back(std::move(other));
    }

    m_treemap->setEntries(std::move(entries));
}

void DiskAnalyzerDialog::showItemContextMenu(const QPoint& globalPosition, const QString& path, bool isDirectory)
{
    if (path.isEmpty())
    {
        return;
    }
    const QString directoryOf = isDirectory ? path : QFileInfo(path).absolutePath();
    QMenu menu(this);
    auto* openAction = menu.addAction(isDirectory ? tr("Open in Explorer") : tr("Open"));
    connect(openAction, &QAction::triggered, this, [path] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    });
    if (!isDirectory)
    {
        auto* containing = menu.addAction(tr("Open Containing Folder"));
        connect(containing, &QAction::triggered, this, [path] {
            const QString native = QDir::toNativeSeparators(path);
            if (!QProcess::startDetached(
                    QDir::toNativeSeparators(qEnvironmentVariable("SystemRoot", QStringLiteral("C:/Windows"))
                                             + QStringLiteral("/explorer.exe")),
                    {QStringLiteral("/select,") + native}))
            {
                QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
            }
        });
    }
    auto* terminalAction = menu.addAction(tr("Open Terminal Here"));
    connect(terminalAction, &QAction::triggered, this, [this, directoryOf] { emit terminalRequested(directoryOf); });
    if (!findGitBashExecutable().isEmpty())
    {
        auto* gitBashAction = menu.addAction(tr("Open Git Bash Here"));
        connect(gitBashAction, &QAction::triggered, this, [this, directoryOf] {
            emit gitBashRequested(directoryOf);
        });
    }
    menu.addSeparator();
    auto* copyPathAction = menu.addAction(tr("Copy Path"));
    connect(copyPathAction, &QAction::triggered, this, [path] {
        QApplication::clipboard()->setText(QDir::toNativeSeparators(path));
    });
    auto* deleteAction = menu.addAction(tr("Delete to Recycle Bin"));
    connect(deleteAction, &QAction::triggered, this, [this, path] {
        const QString nativePath = QDir::toNativeSeparators(path);
        if (QMessageBox::question(this, tr("Delete to Recycle Bin"),
                                  tr("Move to the Recycle Bin:\n%1").arg(nativePath))
            == QMessageBox::Yes)
        {
            emit recycleRequested({path});
            QTimer::singleShot(800, this, [this] { restartScan(); });
        }
    });
    menu.exec(globalPosition);
}

void DiskAnalyzerDialog::navigateUp()
{
    if (!m_context || m_currentDirectory >= m_context->directories.size())
    {
        return;
    }
    const std::uint32_t parent = m_context->directories[m_currentDirectory].parent;
    if (parent != noDirectory)
    {
        showDirectory(parent);
    }
}

void DiskAnalyzerDialog::openContainingFolder(int row)
{
    const QString folder = m_filesModel->folderAt(row);
    if (folder.isEmpty())
    {
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
}

} // namespace fc
