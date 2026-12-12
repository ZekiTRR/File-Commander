#include "fcui/FolderIntelligenceDialog.h"

#include "fccore/PathUtils.h"
#include "fccore/TimeUtils.h"
#include "fcwin/DirectoryReader.h"
#include "fcwin/Hash.h"
#include "fcwin/ShellProperties.h"

#include <QAbstractTableModel>
#include <QCheckBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QMap>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QSet>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

namespace fc {

// One regular file collected by the scan; all aggregates and the duplicate
// grouping are derived from this list on the worker thread.
struct IntelligenceFile
{
    QString path;
    std::uint64_t size = 0;
    std::int64_t modifiedTicks = 0;
};

// Extension totals. `suffix` is lowercase without a dot (empty when the file
// has none); the model owns the translated display text.
struct ExtensionRow
{
    QString suffix;
    std::uint64_t count = 0;
    std::uint64_t totalSize = 0;
};

struct AgeBucketRow
{
    std::uint64_t count = 0;
    std::uint64_t totalSize = 0;
};

// One SHA-256-verified duplicate group: files of `size` bytes sharing a hash.
struct DuplicateGroupRow
{
    std::uint64_t size = 0;
    std::vector<QString> paths;
    QString hash;
};

namespace {

constexpr std::size_t maxExtensionRows = 15;
constexpr std::size_t maxDuplicateRows = 50;
constexpr std::uint64_t maxHashes = 200;
constexpr std::size_t maxImageSamples = 200;
constexpr int gitStartTimeoutMs = 5000;
constexpr int gitStatusTimeoutMs = 20000;
constexpr int gitRevListTimeoutMs = 10000;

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
        return FolderIntelligenceDialog::tr("%1 B").arg(static_cast<qulonglong>(bytes));
    }
    return FolderIntelligenceDialog::tr("%1 %2").arg(QString::number(value, 'f', 1), QLatin1String(units[unit]));
}

QString formatDuration(qint64 milliseconds)
{
    if (milliseconds < 1000)
    {
        return FolderIntelligenceDialog::tr("%1 ms").arg(milliseconds);
    }
    const double seconds = static_cast<double>(milliseconds) / 1000.0;
    if (seconds < 60.0)
    {
        return FolderIntelligenceDialog::tr("%1 s").arg(QString::number(seconds, 'f', 1));
    }
    const qint64 wholeSeconds = milliseconds / 1000;
    return FolderIntelligenceDialog::tr("%1 min %2 s").arg(wholeSeconds / 60).arg(wholeSeconds % 60);
}

bool isImageExtension(const QString& suffix)
{
    static const QSet<QString> extensions{QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("png"),
                                          QStringLiteral("gif"), QStringLiteral("bmp"),  QStringLiteral("webp"),
                                          QStringLiteral("tif"), QStringLiteral("tiff"), QStringLiteral("ico"),
                                          QStringLiteral("svg"), QStringLiteral("avif"), QStringLiteral("heic"),
                                          QStringLiteral("heif")};
    return extensions.contains(suffix);
}

bool isVideoExtension(const QString& suffix)
{
    static const QSet<QString> extensions{QStringLiteral("mp4"),  QStringLiteral("mkv"), QStringLiteral("avi"),
                                          QStringLiteral("mov"),  QStringLiteral("wmv"), QStringLiteral("flv"),
                                          QStringLiteral("webm"), QStringLiteral("m4v"), QStringLiteral("mpg"),
                                          QStringLiteral("mpeg"), QStringLiteral("3gp"), QStringLiteral("ts")};
    return extensions.contains(suffix);
}

bool isAudioExtension(const QString& suffix)
{
    static const QSet<QString> extensions{QStringLiteral("mp3"), QStringLiteral("wav"),  QStringLiteral("flac"),
                                          QStringLiteral("ogg"), QStringLiteral("m4a"),  QStringLiteral("aac"),
                                          QStringLiteral("wma"), QStringLiteral("opus"), QStringLiteral("aif"),
                                          QStringLiteral("aiff")};
    return extensions.contains(suffix);
}

// First positive integer among `keys` in a shell property map. The shell
// store reports strings, so anything unparsable counts as missing.
int shellDimension(const QMap<QString, QString>& properties, std::span<const char* const> keys)
{
    for (const char* key : keys)
    {
        const auto it = properties.find(QString::fromLatin1(key));
        if (it != properties.end())
        {
            bool ok = false;
            const int value = it.value().toInt(&ok);
            if (ok && value > 0)
            {
                return value;
            }
        }
    }
    return 0;
}

std::uint64_t duplicateWaste(const DuplicateGroupRow& group)
{
    return group.paths.size() > 1 ? group.size * static_cast<std::uint64_t>(group.paths.size() - 1) : 0;
}

}  // namespace

// Plain table model over the top extensions by total size; no cell widgets.
class FolderIntelligenceDialog::ExtensionModel final : public QAbstractTableModel
{
public:
    enum Column
    {
        ExtensionColumn = 0,
        CountColumn,
        TotalSizeColumn,
        ColumnCount,
    };

    explicit ExtensionModel(QObject* parent = nullptr) : QAbstractTableModel(parent)
    {
    }

    void setRows(std::vector<ExtensionRow> rows)
    {
        beginResetModel();
        m_rows = std::move(rows);
        endResetModel();
    }

    void clear()
    {
        setRows({});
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
        const ExtensionRow& row = m_rows[static_cast<std::size_t>(index.row())];
        if (role == Qt::DisplayRole)
        {
            switch (index.column())
            {
            case ExtensionColumn:
                return row.suffix.isEmpty() ? FolderIntelligenceDialog::tr("(no extension)")
                                            : QStringLiteral(".") + row.suffix;
            case CountColumn:
                return QString::number(static_cast<qulonglong>(row.count));
            case TotalSizeColumn:
                return formatSize(row.totalSize);
            default:
                return {};
            }
        }
        if (role == Qt::TextAlignmentRole && index.column() != ExtensionColumn)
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
            return FolderIntelligenceDialog::tr("Extension");
        case CountColumn:
            return FolderIntelligenceDialog::tr("Files");
        case TotalSizeColumn:
            return FolderIntelligenceDialog::tr("Total size");
        default:
            return {};
        }
    }

private:
    std::vector<ExtensionRow> m_rows;
};

// Fixed four-row age model: <7 days, 7-30 days, 30 days-1 year, older.
class FolderIntelligenceDialog::AgeModel final : public QAbstractTableModel
{
public:
    enum Column
    {
        AgeColumn = 0,
        CountColumn,
        TotalSizeColumn,
        ColumnCount,
    };

    explicit AgeModel(QObject* parent = nullptr) : QAbstractTableModel(parent)
    {
    }

    void setRows(std::vector<AgeBucketRow> rows)
    {
        beginResetModel();
        m_rows = std::move(rows);
        endResetModel();
    }

    void clear()
    {
        setRows({});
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
        const AgeBucketRow& row = m_rows[static_cast<std::size_t>(index.row())];
        if (role == Qt::DisplayRole)
        {
            switch (index.column())
            {
            case AgeColumn:
                switch (index.row())
                {
                case 0:
                    return FolderIntelligenceDialog::tr("Less than 7 days");
                case 1:
                    return FolderIntelligenceDialog::tr("7 to 30 days");
                case 2:
                    return FolderIntelligenceDialog::tr("30 days to 1 year");
                default:
                    return FolderIntelligenceDialog::tr("Older than 1 year");
                }
            case CountColumn:
                return QString::number(static_cast<qulonglong>(row.count));
            case TotalSizeColumn:
                return formatSize(row.totalSize);
            default:
                return {};
            }
        }
        if (role == Qt::TextAlignmentRole && index.column() != AgeColumn)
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
        case AgeColumn:
            return FolderIntelligenceDialog::tr("Age");
        case CountColumn:
            return FolderIntelligenceDialog::tr("Files");
        case TotalSizeColumn:
            return FolderIntelligenceDialog::tr("Total size");
        default:
            return {};
        }
    }

private:
    std::vector<AgeBucketRow> m_rows;
};

// Plain table model over SHA-256-verified duplicate groups; no cell widgets.
class FolderIntelligenceDialog::DuplicateModel final : public QAbstractTableModel
{
public:
    enum Column
    {
        SizeColumn = 0,
        CountColumn,
        WasteColumn,
        ExampleColumn,
        ColumnCount,
    };

    explicit DuplicateModel(QObject* parent = nullptr) : QAbstractTableModel(parent)
    {
    }

    void setRows(std::vector<DuplicateGroupRow> rows)
    {
        beginResetModel();
        m_rows = std::move(rows);
        endResetModel();
    }

    void clear()
    {
        setRows({});
    }

    [[nodiscard]] QString pathAt(int row) const
    {
        if (row < 0 || row >= static_cast<int>(m_rows.size()) || m_rows[static_cast<std::size_t>(row)].paths.empty())
        {
            return {};
        }
        return m_rows[static_cast<std::size_t>(row)].paths.front();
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
        const DuplicateGroupRow& row = m_rows[static_cast<std::size_t>(index.row())];
        if (role == Qt::DisplayRole)
        {
            switch (index.column())
            {
            case SizeColumn:
                return formatSize(row.size);
            case CountColumn:
                return QString::number(static_cast<qulonglong>(row.paths.size()));
            case WasteColumn:
                return formatSize(duplicateWaste(row));
            case ExampleColumn:
                return row.paths.empty() ? QString{} : QDir::toNativeSeparators(row.paths.front());
            default:
                return {};
            }
        }
        if (role == Qt::ToolTipRole)
        {
            QStringList lines;
            if (!row.hash.isEmpty())
            {
                lines.append(FolderIntelligenceDialog::tr("SHA256: %1").arg(row.hash));
            }
            constexpr std::size_t maxTooltipPaths = 20;
            const std::size_t shown = std::min(row.paths.size(), maxTooltipPaths);
            for (std::size_t pathIndex = 0; pathIndex < shown; ++pathIndex)
            {
                lines.append(QDir::toNativeSeparators(row.paths[pathIndex]));
            }
            if (row.paths.size() > shown)
            {
                lines.append(FolderIntelligenceDialog::tr("... and %1 more")
                                 .arg(static_cast<qulonglong>(row.paths.size() - shown)));
            }
            return lines.join(u'\n');
        }
        if (role == Qt::TextAlignmentRole && index.column() != ExampleColumn)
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
        case SizeColumn:
            return FolderIntelligenceDialog::tr("Size");
        case CountColumn:
            return FolderIntelligenceDialog::tr("Files");
        case WasteColumn:
            return FolderIntelligenceDialog::tr("Wasted space");
        case ExampleColumn:
            return FolderIntelligenceDialog::tr("Example file");
        default:
            return {};
        }
    }

private:
    std::vector<DuplicateGroupRow> m_rows;
};

// Shared between the dialog and the worker task: the worker fills every
// aggregate field, the UI thread polls the atomics while running and reads
// the plain fields only once the future has finished (happens-before).
struct FolderIntelligenceDialog::ScanContext
{
    enum class Phase : int
    {
        Scanning = 0,
        Hashing,
        Media,
        Git,
        Done,
    };

    QString rootPath;
    bool includeSubdirectories = true;

    std::atomic<bool> cancelled{false};
    std::atomic<std::uint64_t> filesSeen{0};
    std::atomic<std::uint64_t> foldersSeen{0};
    std::atomic<std::uint64_t> hashesDone{0};
    std::atomic<int> phase{static_cast<int>(Phase::Scanning)};

    std::mutex currentMutex;
    QString currentDirectory;

    bool rootReadFailed = false;
    std::uint64_t readErrors = 0;

    std::uint64_t fileCount = 0;
    std::uint64_t folderCount = 0;
    std::uint64_t totalSize = 0;
    bool emptyFoldersKnown = false;
    std::uint64_t emptyFolderCount = 0;

    bool hasLargestFile = false;
    QString largestFilePath;
    std::uint64_t largestFileSize = 0;

    bool hasDatedFile = false;
    std::int64_t oldestTicks = 0;
    std::int64_t newestTicks = 0;
    QString oldestFilePath;
    QString newestFilePath;

    std::vector<ExtensionRow> extensions;  // top maxExtensionRows by total size
    std::array<AgeBucketRow, 4> ageBuckets{};

    std::uint64_t sameSizeGroupCount = 0;
    std::uint64_t hashesAttempted = 0;
    bool hashCapReached = false;
    std::uint64_t verifiedDuplicateGroups = 0;
    std::uint64_t verifiedDuplicateWaste = 0;
    std::vector<DuplicateGroupRow> duplicates;  // top maxDuplicateRows by waste

    std::uint64_t imageCount = 0;
    std::uint64_t imageBytes = 0;
    std::uint64_t videoCount = 0;
    std::uint64_t videoBytes = 0;
    std::uint64_t audioCount = 0;
    std::uint64_t audioBytes = 0;
    std::uint64_t imagesSampled = 0;
    std::uint64_t imagesWithDimensions = 0;
    std::int64_t imageWidthSum = 0;
    std::int64_t imageHeightSum = 0;
    std::uint64_t imagePixelsSum = 0;
    int largestImageWidth = 0;
    int largestImageHeight = 0;
    std::uint64_t largestImagePixels = 0;
    QString largestImagePath;

    bool gitFound = false;
    bool gitIsWorktree = false;
    QString gitRepositoryPath;
    QString gitBranch;
    bool gitDetachedHead = false;
    bool gitExecutableMissing = false;
    bool gitStatusKnown = false;
    bool gitStatusFailed = false;
    std::uint64_t gitDirtyCount = 0;
    bool gitAheadBehindKnown = false;
    int gitAhead = 0;
    int gitBehind = 0;
};

std::shared_ptr<FolderIntelligenceDialog::ScanContext>
FolderIntelligenceDialog::runScan(std::shared_ptr<ScanContext> context)
{
    const auto setPhase = [context](ScanContext::Phase phase) {
        context->phase.store(static_cast<int>(phase), std::memory_order_relaxed);
    };
    const auto setCurrent = [context](const QString& path) {
        const std::lock_guard lock(context->currentMutex);
        context->currentDirectory = path;
    };
    const auto isCancelled = [context] { return context->cancelled.load(std::memory_order_relaxed); };

    setCurrent(context->rootPath);

    // readDirectoryRecursive reports entry names relative to the root with '/'
    // separators (subdirectories included); readDirectory reports leaf names.
    // joinPath() handles both uniformly.
    auto snapshot = context->includeSubdirectories ? win::readDirectoryRecursive(context->rootPath)
                                                   : win::readDirectory(context->rootPath);
    if (!snapshot)
    {
        context->rootReadFailed = true;
        context->readErrors = 1;
        setPhase(ScanContext::Phase::Done);
        return context;
    }
    const DirectorySnapshotPtr& listing = *snapshot;

    const QDateTime analysisNow = QDateTime::currentDateTime();
    const QDateTime cutoff7Days = analysisNow.addDays(-7);
    const QDateTime cutoff30Days = analysisNow.addDays(-30);
    const QDateTime cutoff1Year = analysisNow.addDays(-365);

    std::vector<IntelligenceFile> files;
    files.reserve(listing->size());
    std::vector<QString> imagePaths;
    QHash<QString, ExtensionRow> byExtension;
    std::vector<QString> directoryPaths;  // relative paths, recursive scans only
    QSet<QString> nonEmptyParents;        // relative parent of every entry seen
    const auto parentRelative = [](const QString& relativePath) {
        const qsizetype slash = relativePath.lastIndexOf(u'/');
        return slash >= 0 ? relativePath.left(slash) : QString{};
    };

    std::uint64_t scannedCount = 0;
    bool scanCompleted = true;
    for (const Entry& entry : listing->entries())
    {
        if (isCancelled())
        {
            scanCompleted = false;
            break;
        }
        const QString name = listing->name(entry).toString();
        nonEmptyParents.insert(parentRelative(name));

        if (entry.kind == EntryKind::Directory)
        {
            ++context->folderCount;
            context->foldersSeen.fetch_add(1, std::memory_order_relaxed);
            if (context->includeSubdirectories)
            {
                directoryPaths.push_back(name);
            }
        }
        else if (entry.kind == EntryKind::File)
        {
            const QString path = joinPath(context->rootPath, name);
            const QString suffix = QFileInfo(path).suffix().toLower();

            IntelligenceFile file;
            file.path = path;
            file.size = entry.size;
            file.modifiedTicks = entry.times.modified;
            files.push_back(std::move(file));

            ++context->fileCount;
            context->totalSize += entry.size;
            context->filesSeen.fetch_add(1, std::memory_order_relaxed);
            if (++scannedCount % 512 == 0)
            {
                setCurrent(path);
            }

            ExtensionRow& extension = byExtension[suffix];
            extension.suffix = suffix;
            ++extension.count;
            extension.totalSize += entry.size;

            // Files without a usable modification time land in "older".
            const QDateTime modified = fileTimeToDateTime(entry.times.modified);
            std::size_t bucket = 3;
            if (modified.isValid())
            {
                if (modified > cutoff7Days)
                {
                    bucket = 0;
                }
                else if (modified > cutoff30Days)
                {
                    bucket = 1;
                }
                else if (modified > cutoff1Year)
                {
                    bucket = 2;
                }
            }
            ++context->ageBuckets[bucket].count;
            context->ageBuckets[bucket].totalSize += entry.size;

            if (!context->hasLargestFile || entry.size > context->largestFileSize)
            {
                context->hasLargestFile = true;
                context->largestFilePath = path;
                context->largestFileSize = entry.size;
            }
            if (modified.isValid())
            {
                if (!context->hasDatedFile || entry.times.modified < context->oldestTicks)
                {
                    context->oldestTicks = entry.times.modified;
                    context->oldestFilePath = path;
                }
                if (!context->hasDatedFile || entry.times.modified > context->newestTicks)
                {
                    context->newestTicks = entry.times.modified;
                    context->newestFilePath = path;
                }
                context->hasDatedFile = true;
            }

            if (isImageExtension(suffix))
            {
                ++context->imageCount;
                context->imageBytes += entry.size;
                imagePaths.push_back(path);
            }
            else if (isVideoExtension(suffix))
            {
                ++context->videoCount;
                context->videoBytes += entry.size;
            }
            else if (isAudioExtension(suffix))
            {
                ++context->audioCount;
                context->audioBytes += entry.size;
            }
        }
        // Symlink/other entries are neither files nor folders for the totals.
    }

    // A folder is empty when no entry in the snapshot has it as its parent.
    // Without subdirectories the immediate folders are never listed, so the
    // count is only known for recursive scans.
    context->emptyFoldersKnown = context->includeSubdirectories && scanCompleted;
    if (context->emptyFoldersKnown)
    {
        for (const QString& directory : directoryPaths)
        {
            if (!nonEmptyParents.contains(directory))
            {
                ++context->emptyFolderCount;
            }
        }
    }

    context->extensions.reserve(byExtension.size());
    for (auto it = byExtension.begin(); it != byExtension.end(); ++it)
    {
        context->extensions.push_back(it.value());
    }
    std::sort(context->extensions.begin(), context->extensions.end(),
              [](const ExtensionRow& left, const ExtensionRow& right) {
                  if (left.totalSize != right.totalSize)
                  {
                      return left.totalSize > right.totalSize;
                  }
                  if (left.count != right.count)
                  {
                      return left.count > right.count;
                  }
                  return left.suffix.compare(right.suffix, Qt::CaseInsensitive) < 0;
              });
    if (context->extensions.size() > maxExtensionRows)
    {
        context->extensions.resize(maxExtensionRows);
    }

    // Duplicates: same-size groups first (size > 0, more than one file), then
    // SHA-256 verification so equal-sized but different files are not reported.
    // The most wasteful groups are hashed first and hashing stops once
    // maxHashes files have been hashed; a partly hashed group is dropped.
    if (!isCancelled())
    {
        setPhase(ScanContext::Phase::Hashing);

        struct SizeGroup
        {
            std::uint64_t size = 0;
            std::vector<QString> paths;
        };
        QHash<std::uint64_t, std::vector<QString>> bySize;
        for (const IntelligenceFile& file : files)
        {
            if (file.size > 0)
            {
                bySize[file.size].push_back(file.path);
            }
        }
        std::vector<SizeGroup> candidates;
        for (auto it = bySize.begin(); it != bySize.end(); ++it)
        {
            if (it.value().size() > 1)
            {
                candidates.push_back(SizeGroup{it.key(), it.value()});
            }
        }
        context->sameSizeGroupCount = static_cast<std::uint64_t>(candidates.size());
        std::sort(candidates.begin(), candidates.end(), [](const SizeGroup& left, const SizeGroup& right) {
            const std::uint64_t leftWaste = left.size * static_cast<std::uint64_t>(left.paths.size() - 1);
            const std::uint64_t rightWaste = right.size * static_cast<std::uint64_t>(right.paths.size() - 1);
            if (leftWaste != rightWaste)
            {
                return leftWaste > rightWaste;
            }
            if (left.size != right.size)
            {
                return left.size > right.size;
            }
            return left.paths.front().compare(right.paths.front(), Qt::CaseInsensitive) < 0;
        });

        std::vector<DuplicateGroupRow> verified;
        for (const SizeGroup& group : candidates)
        {
            if (isCancelled())
            {
                break;
            }
            if (context->hashesAttempted >= maxHashes)
            {
                context->hashCapReached = true;
                break;
            }
            QHash<QString, std::vector<QString>> byHash;
            bool groupComplete = true;
            for (const QString& path : group.paths)
            {
                if (isCancelled())
                {
                    groupComplete = false;
                    break;
                }
                if (context->hashesAttempted >= maxHashes)
                {
                    context->hashCapReached = true;
                    groupComplete = false;
                    break;
                }
                ++context->hashesAttempted;
                context->hashesDone.store(context->hashesAttempted, std::memory_order_relaxed);
                setCurrent(path);
                const auto digest = win::hashFile(path, QStringLiteral("SHA256"));
                if (digest)
                {
                    byHash[*digest].push_back(path);
                }
            }
            if (!groupComplete)
            {
                break;
            }
            for (auto it = byHash.begin(); it != byHash.end(); ++it)
            {
                if (it.value().size() > 1)
                {
                    verified.push_back(DuplicateGroupRow{group.size, it.value(), it.key()});
                }
            }
        }

        std::sort(verified.begin(), verified.end(), [](const DuplicateGroupRow& left, const DuplicateGroupRow& right) {
            const std::uint64_t leftWaste = duplicateWaste(left);
            const std::uint64_t rightWaste = duplicateWaste(right);
            if (leftWaste != rightWaste)
            {
                return leftWaste > rightWaste;
            }
            if (left.size != right.size)
            {
                return left.size > right.size;
            }
            return left.paths.front().compare(right.paths.front(), Qt::CaseInsensitive) < 0;
        });
        context->verifiedDuplicateGroups = static_cast<std::uint64_t>(verified.size());
        for (const DuplicateGroupRow& group : verified)
        {
            context->verifiedDuplicateWaste += duplicateWaste(group);
        }
        if (verified.size() > maxDuplicateRows)
        {
            verified.resize(maxDuplicateRows);
        }
        context->duplicates = std::move(verified);
    }

    // Media dimensions: shellFileProperties is a per-file COM call, so sample
    // at most the first maxImageSamples images (alphabetically) instead of
    // probing every image in the tree.
    if (!isCancelled() && !imagePaths.empty())
    {
        setPhase(ScanContext::Phase::Media);
        std::sort(imagePaths.begin(), imagePaths.end(), [](const QString& left, const QString& right) {
            return left.compare(right, Qt::CaseInsensitive) < 0;
        });
        const std::size_t sampled = std::min(imagePaths.size(), maxImageSamples);
        constexpr std::array<const char*, 3> widthKeys{"exif.width", "shell.width", "media.width"};
        constexpr std::array<const char*, 3> heightKeys{"exif.height", "shell.height", "media.height"};
        for (std::size_t index = 0; index < sampled; ++index)
        {
            if (isCancelled())
            {
                break;
            }
            const QString& path = imagePaths[index];
            setCurrent(path);
            const QMap<QString, QString> properties = win::shellFileProperties(path);
            ++context->imagesSampled;
            const int width = shellDimension(properties, widthKeys);
            const int height = shellDimension(properties, heightKeys);
            if (width > 0 && height > 0)
            {
                ++context->imagesWithDimensions;
                context->imageWidthSum += width;
                context->imageHeightSum += height;
                const auto pixels = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
                context->imagePixelsSum += pixels;
                if (pixels > context->largestImagePixels)
                {
                    context->largestImagePixels = pixels;
                    context->largestImageWidth = width;
                    context->largestImageHeight = height;
                    context->largestImagePath = path;
                }
            }
        }
    }

    // Git: locate .git in this folder or a parent, read the branch from
    // HEAD directly, then ONE `git status --porcelain` call for the dirty
    // count plus a guarded `git rev-list` for ahead/behind.
    if (!isCancelled())
    {
        setPhase(ScanContext::Phase::Git);

        QString current = QDir::cleanPath(context->rootPath);
        QString gitDirectory;
        while (true)
        {
            const QString dotGit = joinPath(current, QStringLiteral(".git"));
            const QFileInfo dotGitInfo(dotGit);
            if (dotGitInfo.exists())
            {
                context->gitFound = true;
                context->gitRepositoryPath = current;
                if (dotGitInfo.isDir())
                {
                    gitDirectory = dotGit;
                }
                else if (dotGitInfo.isFile())
                {
                    // Linked worktree: ".git" is a file "gitdir: <path>".
                    context->gitIsWorktree = true;
                    QFile gitFile(dotGit);
                    if (gitFile.open(QIODevice::ReadOnly))
                    {
                        const QString firstLine = QString::fromUtf8(gitFile.readLine()).trimmed();
                        if (firstLine.startsWith(QStringLiteral("gitdir:")))
                        {
                            const QString target = firstLine.mid(QStringLiteral("gitdir:").size()).trimmed();
                            if (!target.isEmpty())
                            {
                                gitDirectory = QFileInfo(target).isAbsolute()
                                                   ? QDir::cleanPath(target)
                                                   : QDir::cleanPath(joinPath(current, target));
                            }
                        }
                    }
                }
                break;
            }
            const QString parent = parentDirectory(current);
            if (parent.isEmpty() || parent == current)
            {
                break;
            }
            current = parent;
        }

        if (!gitDirectory.isEmpty())
        {
            QFile headFile(joinPath(gitDirectory, QStringLiteral("HEAD")));
            if (headFile.open(QIODevice::ReadOnly))
            {
                const QString head = QString::fromUtf8(headFile.readLine()).trimmed();
                if (head.startsWith(QStringLiteral("ref:")))
                {
                    QString ref = head.mid(QStringLiteral("ref:").size()).trimmed();
                    if (ref.startsWith(QStringLiteral("refs/heads/")))
                    {
                        ref = ref.mid(QStringLiteral("refs/heads/").size());
                    }
                    context->gitBranch = ref;
                }
                else if (!head.isEmpty())
                {
                    context->gitDetachedHead = true;
                    context->gitBranch = head;
                }
            }
        }

        const QString gitExecutable = QStandardPaths::findExecutable(QStringLiteral("git"));
        context->gitExecutableMissing = context->gitFound && gitExecutable.isEmpty();

        // Blocking QProcess on this worker thread. Stdout is drained in
        // slices while waiting so a long `git status` cannot deadlock on a
        // full pipe; stderr goes to the null device.
        const auto runGit = [&gitExecutable](const QString& repository, const QStringList& arguments, int timeoutMs,
                                             QString& stdOut) {
            stdOut.clear();
            QProcess process;
            process.setProgram(gitExecutable);
            QStringList fullArguments;
            fullArguments << QStringLiteral("-C") << QDir::toNativeSeparators(repository);
            fullArguments.append(arguments);
            process.setArguments(fullArguments);
            process.setStandardErrorFile(QProcess::nullDevice());
            process.start();
            if (!process.waitForStarted(gitStartTimeoutMs))
            {
                return false;
            }
            QElapsedTimer timer;
            timer.start();
            QByteArray gathered;
            while (process.state() == QProcess::Running)
            {
                gathered.append(process.readAllStandardOutput());
                if (process.waitForFinished(100))
                {
                    break;
                }
                if (timer.elapsed() > timeoutMs)
                {
                    process.kill();
                    process.waitForFinished(1000);
                    return false;
                }
            }
            gathered.append(process.readAllStandardOutput());
            if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
            {
                return false;
            }
            stdOut = QString::fromUtf8(gathered);
            return true;
        };

        if (context->gitFound && !gitExecutable.isEmpty() && !isCancelled())
        {
            setCurrent(context->gitRepositoryPath);
            QString output;
            if (runGit(context->gitRepositoryPath, {QStringLiteral("status"), QStringLiteral("--porcelain")},
                       gitStatusTimeoutMs, output))
            {
                std::uint64_t dirty = 0;
                const QStringList lines = output.split(u'\n');
                for (const QString& line : lines)
                {
                    if (!line.trimmed().isEmpty())
                    {
                        ++dirty;
                    }
                }
                context->gitDirtyCount = dirty;
                context->gitStatusKnown = true;
            }
            else
            {
                context->gitStatusFailed = true;
            }
        }

        if (context->gitFound && !gitExecutable.isEmpty() && !isCancelled())
        {
            QString output;
            if (runGit(context->gitRepositoryPath,
                       {QStringLiteral("rev-list"), QStringLiteral("--left-right"), QStringLiteral("--count"),
                        QStringLiteral("@{upstream}...HEAD")},
                       gitRevListTimeoutMs, output))
            {
                // Output is "<behind>\t<ahead>": commits only in @{upstream} first.
                const QStringList parts = output.simplified().split(u' ');
                if (parts.size() == 2)
                {
                    bool behindOk = false;
                    bool aheadOk = false;
                    const int behind = parts[0].toInt(&behindOk);
                    const int ahead = parts[1].toInt(&aheadOk);
                    if (behindOk && aheadOk)
                    {
                        context->gitBehind = behind;
                        context->gitAhead = ahead;
                        context->gitAheadBehindKnown = true;
                    }
                }
            }
            // Any failure (typically: no upstream configured) stays unknown.
        }
    }

    setPhase(ScanContext::Phase::Done);
    return context;
}

FolderIntelligenceDialog::FolderIntelligenceDialog(const QString& directory, QWidget* parent)
    : QDialog(parent), m_directory(QDir::cleanPath(directory))
{
    setWindowTitle(tr("Folder Intelligence"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(900, 640);

    m_directoryLabel = new QLabel(QDir::toNativeSeparators(m_directory), this);
    m_directoryLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_directoryLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    m_includeSubdirectoriesCheck = new QCheckBox(tr("Include subdirectories"), this);
    m_includeSubdirectoriesCheck->setChecked(true);
    m_includeSubdirectoriesCheck->setToolTip(
        tr("Scan every subfolder, otherwise only the files directly in this folder."));
    m_analyzeButton = new QPushButton(tr("Analyze"), this);
    m_analyzeButton->setDefault(true);
    m_cancelButton = new QPushButton(tr("Cancel"), this);
    m_cancelButton->setEnabled(false);
    connect(m_analyzeButton, &QPushButton::clicked, this, &FolderIntelligenceDialog::startAnalysis);
    connect(m_cancelButton, &QPushButton::clicked, this, &FolderIntelligenceDialog::requestCancel);
    connect(m_includeSubdirectoriesCheck, &QCheckBox::toggled, this, [this](bool) {
        if (!m_scanRunning)
        {
            startAnalysis();
        }
    });
    auto* controlRow = new QHBoxLayout;
    controlRow->addWidget(m_includeSubdirectoriesCheck);
    controlRow->addWidget(m_analyzeButton);
    controlRow->addWidget(m_cancelButton);
    controlRow->addStretch(1);

    m_progressBar = new QProgressBar(this);
    m_progressBar->setTextVisible(false);
    m_progressBar->setRange(0, 0);
    m_progressLabel = new QLabel(this);
    m_progressLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* progressRow = new QHBoxLayout;
    progressRow->addWidget(m_progressBar, 1);
    progressRow->addWidget(m_progressLabel, 3);

    const auto makeValueLabel = [this] {
        auto* label = new QLabel(tr("-"), this);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        label->setWordWrap(true);
        return label;
    };
    m_filesValue = makeValueLabel();
    m_foldersValue = makeValueLabel();
    m_totalSizeValue = makeValueLabel();
    m_largestFileValue = makeValueLabel();
    m_oldestFileValue = makeValueLabel();
    m_newestFileValue = makeValueLabel();
    m_emptyFoldersValue = makeValueLabel();
    m_readErrorsValue = makeValueLabel();
    auto* overviewForm = new QFormLayout;
    overviewForm->addRow(tr("Files:"), m_filesValue);
    overviewForm->addRow(tr("Folders:"), m_foldersValue);
    overviewForm->addRow(tr("Total size:"), m_totalSizeValue);
    overviewForm->addRow(tr("Largest file:"), m_largestFileValue);
    overviewForm->addRow(tr("Oldest file:"), m_oldestFileValue);
    overviewForm->addRow(tr("Newest file:"), m_newestFileValue);
    overviewForm->addRow(tr("Empty folders:"), m_emptyFoldersValue);
    overviewForm->addRow(tr("Unreadable folders:"), m_readErrorsValue);
    auto* overviewTab = new QWidget(this);
    auto* overviewLayout = new QVBoxLayout(overviewTab);
    overviewLayout->addLayout(overviewForm);
    overviewLayout->addStretch(1);

    m_extensionSummaryLabel = new QLabel(this);
    m_extensionModel = new ExtensionModel(this);
    m_extensionView = new QTableView(this);
    m_extensionView->setModel(m_extensionModel);
    m_extensionView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_extensionView->setSelectionMode(QAbstractItemView::SingleSelection);
    m_extensionView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_extensionView->setAlternatingRowColors(true);
    m_extensionView->setWordWrap(false);
    m_extensionView->verticalHeader()->hide();
    auto* extensionHeader = m_extensionView->horizontalHeader();
    extensionHeader->setStretchLastSection(false);
    extensionHeader->setSectionResizeMode(ExtensionModel::ExtensionColumn, QHeaderView::Stretch);
    extensionHeader->setSectionResizeMode(ExtensionModel::CountColumn, QHeaderView::ResizeToContents);
    extensionHeader->setSectionResizeMode(ExtensionModel::TotalSizeColumn, QHeaderView::ResizeToContents);
    auto* extensionTab = new QWidget(this);
    auto* extensionLayout = new QVBoxLayout(extensionTab);
    extensionLayout->addWidget(m_extensionSummaryLabel);
    extensionLayout->addWidget(m_extensionView, 1);

    m_ageModel = new AgeModel(this);
    m_ageView = new QTableView(this);
    m_ageView->setModel(m_ageModel);
    m_ageView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_ageView->setSelectionMode(QAbstractItemView::SingleSelection);
    m_ageView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_ageView->setAlternatingRowColors(true);
    m_ageView->setWordWrap(false);
    m_ageView->verticalHeader()->hide();
    auto* ageHeader = m_ageView->horizontalHeader();
    ageHeader->setStretchLastSection(false);
    ageHeader->setSectionResizeMode(AgeModel::AgeColumn, QHeaderView::Stretch);
    ageHeader->setSectionResizeMode(AgeModel::CountColumn, QHeaderView::ResizeToContents);
    ageHeader->setSectionResizeMode(AgeModel::TotalSizeColumn, QHeaderView::ResizeToContents);
    auto* ageTab = new QWidget(this);
    auto* ageLayout = new QVBoxLayout(ageTab);
    ageLayout->addWidget(m_ageView, 1);

    m_duplicateSummaryLabel = new QLabel(this);
    m_duplicateSummaryLabel->setWordWrap(true);
    m_duplicateModel = new DuplicateModel(this);
    m_duplicateView = new QTableView(this);
    m_duplicateView->setModel(m_duplicateModel);
    m_duplicateView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_duplicateView->setSelectionMode(QAbstractItemView::SingleSelection);
    m_duplicateView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_duplicateView->setAlternatingRowColors(true);
    m_duplicateView->setWordWrap(false);
    m_duplicateView->setTextElideMode(Qt::ElideMiddle);
    m_duplicateView->verticalHeader()->hide();
    auto* duplicateHeader = m_duplicateView->horizontalHeader();
    duplicateHeader->setStretchLastSection(false);
    duplicateHeader->setSectionResizeMode(DuplicateModel::SizeColumn, QHeaderView::ResizeToContents);
    duplicateHeader->setSectionResizeMode(DuplicateModel::CountColumn, QHeaderView::ResizeToContents);
    duplicateHeader->setSectionResizeMode(DuplicateModel::WasteColumn, QHeaderView::ResizeToContents);
    duplicateHeader->setSectionResizeMode(DuplicateModel::ExampleColumn, QHeaderView::Stretch);
    connect(m_duplicateView, &QTableView::clicked, this,
            [this](const QModelIndex& index) { openDuplicateFolder(index.row()); });
    auto* duplicateTab = new QWidget(this);
    auto* duplicateLayout = new QVBoxLayout(duplicateTab);
    duplicateLayout->addWidget(m_duplicateSummaryLabel);
    duplicateLayout->addWidget(m_duplicateView, 1);
    duplicateLayout->addWidget(
        new QLabel(tr("Click a row to open the folder containing the first file of the group."), this));

    m_mediaGitEdit = new QPlainTextEdit(this);
    m_mediaGitEdit->setReadOnly(true);
    m_mediaGitEdit->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    auto* mediaGitTab = new QWidget(this);
    auto* mediaGitLayout = new QVBoxLayout(mediaGitTab);
    mediaGitLayout->addWidget(m_mediaGitEdit, 1);

    m_tabs = new QTabWidget(this);
    m_tabs->addTab(overviewTab, tr("Overview"));
    m_tabs->addTab(extensionTab, tr("By extension"));
    m_tabs->addTab(ageTab, tr("Age"));
    m_tabs->addTab(duplicateTab, tr("Duplicates"));
    m_tabs->addTab(mediaGitTab, tr("Media & Git"));

    m_closeButton = new QPushButton(tr("Close"), this);
    connect(m_closeButton, &QPushButton::clicked, this, &QDialog::reject);
    auto* buttonRow = new QHBoxLayout;
    buttonRow->addStretch(1);
    buttonRow->addWidget(m_closeButton);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_directoryLabel);
    layout->addLayout(controlRow);
    layout->addLayout(progressRow);
    layout->addWidget(m_tabs, 1);
    layout->addLayout(buttonRow);

    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(200);
    connect(m_pollTimer, &QTimer::timeout, this, &FolderIntelligenceDialog::pollProgress);

    startAnalysis();
}

FolderIntelligenceDialog::~FolderIntelligenceDialog()
{
    discardScan();
}

void FolderIntelligenceDialog::done(int result)
{
    discardScan();
    QDialog::done(result);
}

void FolderIntelligenceDialog::startAnalysis()
{
    if (m_scanRunning)
    {
        return;
    }
    m_context = std::make_shared<ScanContext>();
    m_context->rootPath = m_directory;
    m_context->includeSubdirectories = m_includeSubdirectoriesCheck->isChecked();

    ++m_generation;
    const std::uint64_t generation = m_generation;
    m_scanRunning = true;
    m_elapsed.start();

    m_filesValue->setText(tr("-"));
    m_foldersValue->setText(tr("-"));
    m_totalSizeValue->setText(tr("-"));
    m_largestFileValue->setText(tr("-"));
    m_oldestFileValue->setText(tr("-"));
    m_newestFileValue->setText(tr("-"));
    m_emptyFoldersValue->setText(tr("-"));
    m_readErrorsValue->setText(tr("-"));
    m_extensionSummaryLabel->clear();
    m_duplicateSummaryLabel->clear();
    m_extensionModel->clear();
    m_ageModel->clear();
    m_duplicateModel->clear();
    m_mediaGitEdit->clear();
    m_progressBar->setRange(0, 0);
    m_progressLabel->setText(tr("Scanning %1 ...").arg(QDir::toNativeSeparators(m_directory)));
    updateRunningState(true);
    m_pollTimer->start();

    auto* watcher = new QFutureWatcher<std::shared_ptr<ScanContext>>(this);  // NOLINT: Qt-parented object
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation] {
        const std::shared_ptr<ScanContext> context = watcher->result();
        watcher->deleteLater();
        if (generation != m_generation || !context)
        {
            return;  // Late result of an analysis whose dialog was closed.
        }
        onScanFinished(context);
    });
    watcher->setFuture(QtConcurrent::run([context = m_context] { return runScan(context); }));
}

void FolderIntelligenceDialog::requestCancel()
{
    if (!m_scanRunning || !m_context)
    {
        return;
    }
    m_context->cancelled.store(true, std::memory_order_relaxed);
    m_cancelButton->setEnabled(false);
    m_progressLabel->setText(tr("Cancelling..."));
}

void FolderIntelligenceDialog::discardScan()
{
    ++m_generation;
    m_scanRunning = false;
    if (m_context)
    {
        m_context->cancelled.store(true, std::memory_order_relaxed);
    }
    if (m_pollTimer != nullptr)
    {
        m_pollTimer->stop();
    }
}

void FolderIntelligenceDialog::updateRunningState(bool running)
{
    m_analyzeButton->setEnabled(!running);
    m_includeSubdirectoriesCheck->setEnabled(!running);
    m_cancelButton->setEnabled(running);
}

void FolderIntelligenceDialog::pollProgress()
{
    if (!m_context)
    {
        return;
    }
    if (m_context->cancelled.load(std::memory_order_relaxed))
    {
        m_progressLabel->setText(tr("Cancelling..."));
        return;
    }

    QString text;
    switch (static_cast<ScanContext::Phase>(m_context->phase.load(std::memory_order_relaxed)))
    {
    case ScanContext::Phase::Hashing:
        text = tr("Checking duplicates - hashed %1 file(s) (%2)")
                   .arg(static_cast<qulonglong>(m_context->hashesDone.load(std::memory_order_relaxed)))
                   .arg(formatDuration(m_elapsed.elapsed()));
        break;
    case ScanContext::Phase::Media:
        text = tr("Reading image information (%1)").arg(formatDuration(m_elapsed.elapsed()));
        break;
    case ScanContext::Phase::Git:
        text = tr("Checking Git status (%1)").arg(formatDuration(m_elapsed.elapsed()));
        break;
    case ScanContext::Phase::Done:
        return;
    case ScanContext::Phase::Scanning:
    default: {
        QString current;
        {
            const std::lock_guard lock(m_context->currentMutex);
            current = m_context->currentDirectory;
        }
        const QFontMetrics metrics(m_progressLabel->font());
        const int available = std::max(80, m_progressLabel->width() - 4);
        const QString shown = metrics.elidedText(QDir::toNativeSeparators(current), Qt::ElideMiddle, available);
        text = tr("Scanning %1 - %2 files, %3 folders (%4)")
                   .arg(shown)
                   .arg(static_cast<qulonglong>(m_context->filesSeen.load(std::memory_order_relaxed)))
                   .arg(static_cast<qulonglong>(m_context->foldersSeen.load(std::memory_order_relaxed)))
                   .arg(formatDuration(m_elapsed.elapsed()));
        break;
    }
    }
    m_progressLabel->setText(text);
}

void FolderIntelligenceDialog::onScanFinished(const std::shared_ptr<ScanContext>& context)
{
    m_scanRunning = false;
    m_pollTimer->stop();
    m_progressBar->setRange(0, 1);
    m_progressBar->setValue(1);
    updateRunningState(false);

    const bool cancelled = context->cancelled.load(std::memory_order_relaxed);

    if (context->rootReadFailed)
    {
        m_progressLabel->setText(tr("Could not read folder: %1").arg(QDir::toNativeSeparators(m_directory)));
        m_readErrorsValue->setText(tr("Folder could not be read"));
        m_mediaGitEdit->setPlainText(tr("Could not read %1.\nCheck that the folder exists and is accessible.")
                                         .arg(QDir::toNativeSeparators(m_directory)));
        return;
    }

    m_filesValue->setText(QString::number(static_cast<qulonglong>(context->fileCount)));
    m_foldersValue->setText(QString::number(static_cast<qulonglong>(context->folderCount)));
    m_totalSizeValue->setText(formatSize(context->totalSize));
    m_largestFileValue->setText(context->hasLargestFile
                                    ? tr("%1 (%2)").arg(QDir::toNativeSeparators(context->largestFilePath),
                                                        formatSize(context->largestFileSize))
                                    : tr("-"));
    const auto datedValue = [](bool hasDatedFile, std::int64_t ticks, const QString& path) {
        if (!hasDatedFile)
        {
            return FolderIntelligenceDialog::tr("-");
        }
        return FolderIntelligenceDialog::tr("%1 (%2)").arg(
            QDir::toNativeSeparators(path), fileTimeToDateTime(ticks).toString(QStringLiteral("yyyy-MM-dd HH:mm")));
    };
    m_oldestFileValue->setText(datedValue(context->hasDatedFile, context->oldestTicks, context->oldestFilePath));
    m_newestFileValue->setText(datedValue(context->hasDatedFile, context->newestTicks, context->newestFilePath));
    if (context->emptyFoldersKnown)
    {
        m_emptyFoldersValue->setText(QString::number(static_cast<qulonglong>(context->emptyFolderCount)));
    }
    else if (cancelled)
    {
        m_emptyFoldersValue->setText(tr("Unknown"));
    }
    else
    {
        m_emptyFoldersValue->setText(tr("Unknown (only when scanning subdirectories)"));
    }
    m_readErrorsValue->setText(QString::number(static_cast<qulonglong>(context->readErrors)));

    m_extensionModel->setRows(context->extensions);
    m_extensionSummaryLabel->setText(context->fileCount == 0
                                         ? tr("No files found.")
                                         : tr("%1 extension(s) shown (top %2 by total size).")
                                               .arg(static_cast<qlonglong>(context->extensions.size()))
                                               .arg(static_cast<qlonglong>(maxExtensionRows)));

    m_ageModel->setRows(std::vector<AgeBucketRow>(context->ageBuckets.begin(), context->ageBuckets.end()));

    m_duplicateModel->setRows(context->duplicates);
    QString duplicateSummary;
    if (cancelled)
    {
        duplicateSummary = tr("Duplicate check cancelled.");
    }
    else if (context->verifiedDuplicateGroups == 0)
    {
        if (context->sameSizeGroupCount == 0)
        {
            duplicateSummary = tr("No same-size duplicate candidates found.");
        }
        else
        {
            duplicateSummary = tr("No verified duplicates found (%1 same-size group(s), %2 file(s) hashed).")
                                   .arg(static_cast<qulonglong>(context->sameSizeGroupCount))
                                   .arg(static_cast<qulonglong>(context->hashesAttempted));
        }
    }
    else
    {
        duplicateSummary = tr("%1 verified duplicate group(s) - %2 wasted space (%3 file(s) hashed).")
                               .arg(static_cast<qulonglong>(context->verifiedDuplicateGroups))
                               .arg(formatSize(context->verifiedDuplicateWaste))
                               .arg(static_cast<qulonglong>(context->hashesAttempted));
    }
    if (context->hashCapReached)
    {
        duplicateSummary += tr(" Hashing stopped after %1 files; remaining groups were not checked.")
                                .arg(static_cast<qulonglong>(maxHashes));
    }
    if (context->verifiedDuplicateGroups > context->duplicates.size())
    {
        duplicateSummary += tr(" Showing the %1 most wasteful group(s).")
                                .arg(static_cast<qulonglong>(context->duplicates.size()));
    }
    m_duplicateSummaryLabel->setText(duplicateSummary);

    QStringList lines;
    lines.append(tr("Media"));
    lines.append(tr("Images: %1 file(s), %2")
                     .arg(static_cast<qulonglong>(context->imageCount))
                     .arg(formatSize(context->imageBytes)));
    if (context->imageCount > 0)
    {
        if (context->imageCount > static_cast<std::uint64_t>(maxImageSamples))
        {
            lines.append(tr("Image dimensions (sampled first %1 of %2 images, alphabetically):")
                             .arg(static_cast<qulonglong>(maxImageSamples))
                             .arg(static_cast<qulonglong>(context->imageCount)));
        }
        else
        {
            lines.append(
                tr("Image dimensions (%1 image(s) sampled):").arg(static_cast<qulonglong>(context->imagesSampled)));
        }
        lines.append(tr("  With dimensions: %1 file(s)").arg(static_cast<qulonglong>(context->imagesWithDimensions)));
        lines.append(tr("  Combined width: %1 px, combined height: %2 px")
                         .arg(static_cast<qulonglong>(context->imageWidthSum))
                         .arg(static_cast<qulonglong>(context->imageHeightSum)));
        lines.append(tr("  Combined size: %1 megapixels")
                         .arg(QString::number(static_cast<double>(context->imagePixelsSum) / 1000000.0, 'f', 1)));
        if (!context->largestImagePath.isEmpty())
        {
            lines.append(tr("  Largest sampled image: %1 x %2 - %3")
                             .arg(context->largestImageWidth)
                             .arg(context->largestImageHeight)
                             .arg(QDir::toNativeSeparators(context->largestImagePath)));
        }
    }
    lines.append(tr("Videos: %1 file(s), %2")
                     .arg(static_cast<qulonglong>(context->videoCount))
                     .arg(formatSize(context->videoBytes)));
    lines.append(tr("Audio: %1 file(s), %2")
                     .arg(static_cast<qulonglong>(context->audioCount))
                     .arg(formatSize(context->audioBytes)));
    lines.append(QString{});
    lines.append(tr("Git"));
    if (cancelled)
    {
        lines.append(tr("Git information was not collected (analysis cancelled)."));
    }
    else if (!context->gitFound)
    {
        lines.append(tr("No Git repository found for this folder or its parents."));
    }
    else
    {
        QString repositoryLine = tr("Repository: %1").arg(QDir::toNativeSeparators(context->gitRepositoryPath));
        if (context->gitIsWorktree)
        {
            repositoryLine += tr(" (git worktree)");
        }
        lines.append(repositoryLine);
        if (context->gitDetachedHead)
        {
            lines.append(tr("Branch: detached at %1").arg(context->gitBranch.left(12)));
        }
        else if (!context->gitBranch.isEmpty())
        {
            lines.append(tr("Branch: %1").arg(context->gitBranch));
        }
        else
        {
            lines.append(tr("Branch: unknown"));
        }
        if (context->gitExecutableMissing)
        {
            lines.append(tr("Git was not found on PATH; status unavailable."));
        }
        else if (context->gitStatusKnown)
        {
            lines.append(tr("Dirty entries: %1").arg(static_cast<qulonglong>(context->gitDirtyCount)));
        }
        else if (context->gitStatusFailed)
        {
            lines.append(tr("Dirty entries: unknown (git status failed)."));
        }
        if (context->gitAheadBehindKnown)
        {
            lines.append(tr("Ahead: %1, behind: %2").arg(context->gitAhead).arg(context->gitBehind));
        }
        else if (!context->gitExecutableMissing)
        {
            lines.append(tr("Ahead/behind: unknown (no upstream configured or git rev-list failed)."));
        }
    }
    m_mediaGitEdit->setPlainText(lines.join(u'\n'));

    if (cancelled)
    {
        m_progressLabel->setText(tr("Analysis cancelled after %1 (%2).")
                                     .arg(formatSize(context->totalSize), formatDuration(m_elapsed.elapsed())));
    }
    else if (context->readErrors > 0)
    {
        m_progressLabel->setText(tr("Finished: %1 files, %2 folders (%3) - %4 folder(s) unreadable.")
                                     .arg(static_cast<qulonglong>(context->fileCount))
                                     .arg(static_cast<qulonglong>(context->folderCount))
                                     .arg(formatDuration(m_elapsed.elapsed()))
                                     .arg(static_cast<qulonglong>(context->readErrors)));
    }
    else
    {
        m_progressLabel->setText(tr("Finished: %1 files, %2 folders (%3).")
                                     .arg(static_cast<qulonglong>(context->fileCount))
                                     .arg(static_cast<qulonglong>(context->folderCount))
                                     .arg(formatDuration(m_elapsed.elapsed())));
    }
}

void FolderIntelligenceDialog::openDuplicateFolder(int row)
{
    const QString path = m_duplicateModel->pathAt(row);
    if (path.isEmpty())
    {
        return;
    }
    const QString folder = parentDirectory(path);
    if (!folder.isEmpty())
    {
        emit openPathRequested(folder);
    }
}

} // namespace fc
