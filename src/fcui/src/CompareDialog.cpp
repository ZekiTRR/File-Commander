#include "fcui/CompareDialog.h"

#include "fccore/DirectorySnapshot.h"
#include "fccore/Entry.h"
#include "fccore/NaturalCompare.h"
#include "fccore/PathUtils.h"
#include "fccore/TimeUtils.h"
#include "fcwin/DirectoryReader.h"
#include "fcwin/Hash.h"

#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QHash>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMutex>
#include <QMutexLocker>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace fc {
namespace {

constexpr std::uint32_t reparsePointAttribute = 0x00000400;
constexpr qsizetype copyChunkSize = 1024 * 1024;
constexpr unsigned long errorFileNotFound = 2;
constexpr unsigned long errorPathNotFound = 3;
constexpr int progressIntervalMs = 100;

// ---------------------------------------------------------------------------
// Scan
// ---------------------------------------------------------------------------

struct ScanOptions
{
    QString leftRoot;
    QString rightRoot;
    QString exclusionMasks;
    bool includeSubdirectories = true;
    bool compareByHash = false;
};

struct ScanOutcome
{
    std::vector<CompareEntry> entries;
    int hashed = 0;
    int errors = 0;
    bool cancelled = false;
};

using ScanReport = std::function<void(int compared, int hashed, int errors)>;

QList<QRegularExpression> compileExclusions(const QString& masks)
{
    QList<QRegularExpression> result;
    const QStringList parts = masks.split(u';', Qt::SkipEmptyParts);
    for (const QString& rawMask : parts)
    {
        const QString mask = rawMask.trimmed();
        if (mask.isEmpty())
        {
            continue;
        }
        result.append(QRegularExpression(
            QRegularExpression::anchoredPattern(QRegularExpression::wildcardToRegularExpression(mask)),
            QRegularExpression::CaseInsensitiveOption));
    }
    return result;
}

bool isExcluded(const QList<QRegularExpression>& exclusions, QStringView name)
{
    return std::ranges::any_of(exclusions, [name](const QRegularExpression& expression) {
        return expression.matchView(name).hasMatch();
    });
}

DirectorySnapshotPtr readSide(const QString& directory, ScanOutcome& outcome)
{
    auto snapshot = win::readDirectory(directory);
    if (!snapshot)
    {
        const unsigned long code = snapshot.error().code;
        // A missing directory is normal when a subtree exists on one side only.
        if (code != errorFileNotFound && code != errorPathNotFound)
        {
            ++outcome.errors;
        }
        return nullptr;
    }
    return *snapshot;
}

ScanOutcome runScan(const ScanOptions& options, const CancelToken& token, const ScanReport& report)
{
    ScanOutcome outcome;
    const QList<QRegularExpression> exclusions = compileExclusions(options.exclusionMasks);
    QStringList pending;
    pending.append(QString());
    int compared = 0;

    report(0, 0, 0);

    while (!pending.isEmpty())
    {
        if (token.isCancelled())
        {
            outcome.cancelled = true;
            break;
        }

        const QString relativeDirectory = pending.takeLast();
        const QString leftDirectory =
            relativeDirectory.isEmpty() ? options.leftRoot : joinPath(options.leftRoot, relativeDirectory);
        const QString rightDirectory =
            relativeDirectory.isEmpty() ? options.rightRoot : joinPath(options.rightRoot, relativeDirectory);

        const DirectorySnapshotPtr leftSnapshot = readSide(leftDirectory, outcome);
        const DirectorySnapshotPtr rightSnapshot = readSide(rightDirectory, outcome);
        if (leftSnapshot == nullptr && rightSnapshot == nullptr)
        {
            continue;
        }

        QHash<QString, std::size_t> rightIndexByName;
        if (rightSnapshot != nullptr)
        {
            const std::span<const Entry> entries = rightSnapshot->entries();
            for (std::size_t i = 0; i < entries.size(); ++i)
            {
                rightIndexByName.insert(rightSnapshot->name(entries[i]).toString().toCaseFolded(), i);
            }
        }
        std::vector<bool> rightMatched(rightSnapshot != nullptr ? rightSnapshot->size() : 0, false);

        const auto relativePathOf = [&relativeDirectory](const QString& name) {
            return relativeDirectory.isEmpty() ? name : joinPath(relativeDirectory, name);
        };

        const auto addOneSided = [&](const QString& relativePath, const Entry& entry, bool leftSide) {
            CompareEntry row;
            row.relativePath = relativePath;
            row.status = leftSide ? CompareStatus::OnlyLeft : CompareStatus::OnlyRight;
            row.leftExists = leftSide;
            row.rightExists = !leftSide;
            row.leftIsDirectory = leftSide && entry.isDirectory();
            row.rightIsDirectory = !leftSide && entry.isDirectory();
            row.leftSize = leftSide ? entry.size : 0;
            row.rightSize = leftSide ? 0 : entry.size;
            row.leftModified = leftSide ? entry.times.modified : 0;
            row.rightModified = leftSide ? 0 : entry.times.modified;
            outcome.entries.push_back(std::move(row));
            ++compared;
            if (entry.isDirectory() && options.includeSubdirectories
                && (entry.attributes & reparsePointAttribute) == 0)
            {
                // List the whole subtree so a sync copies its contents too.
                pending.append(relativePath);
            }
        };

        const auto addPair = [&](const QString& relativePath, const Entry& leftEntry, const Entry& rightEntry) {
            const bool leftDirectory = leftEntry.isDirectory();
            const bool rightDirectory = rightEntry.isDirectory();
            if (leftDirectory && rightDirectory)
            {
                ++compared;
                if (options.includeSubdirectories && (leftEntry.attributes & reparsePointAttribute) == 0
                    && (rightEntry.attributes & reparsePointAttribute) == 0)
                {
                    pending.append(relativePath);
                }
                return;
            }

            CompareEntry row;
            row.relativePath = relativePath;
            row.leftExists = true;
            row.rightExists = true;
            row.leftIsDirectory = leftDirectory;
            row.rightIsDirectory = rightDirectory;
            row.leftSize = leftEntry.size;
            row.rightSize = rightEntry.size;
            row.leftModified = leftEntry.times.modified;
            row.rightModified = rightEntry.times.modified;

            if (leftDirectory != rightDirectory || leftEntry.size != rightEntry.size)
            {
                row.status = CompareStatus::Different;
            }
            else if (options.compareByHash)
            {
                if (token.isCancelled())
                {
                    outcome.cancelled = true;
                    return;
                }
                const QString leftPath = joinPath(options.leftRoot, relativePath);
                const QString rightPath = joinPath(options.rightRoot, relativePath);
                const auto leftHash = win::hashFile(leftPath, QStringLiteral("SHA256"));
                const auto rightHash = win::hashFile(rightPath, QStringLiteral("SHA256"));
                ++outcome.hashed;
                if (!leftHash || !rightHash)
                {
                    ++outcome.errors;
                    row.status = CompareStatus::Different;
                }
                else
                {
                    row.status = leftHash->compare(*rightHash, Qt::CaseInsensitive) == 0
                                     ? CompareStatus::Identical
                                     : CompareStatus::Different;
                }
            }
            else
            {
                row.status = leftEntry.times.modified == rightEntry.times.modified ? CompareStatus::Identical
                                                                                    : CompareStatus::Different;
            }
            outcome.entries.push_back(std::move(row));
            ++compared;
        };

        if (leftSnapshot != nullptr)
        {
            const std::span<const Entry> entries = leftSnapshot->entries();
            for (std::size_t i = 0; i < entries.size(); ++i)
            {
                if (token.isCancelled())
                {
                    outcome.cancelled = true;
                    break;
                }
                const Entry& leftEntry = entries[i];
                const QString name = leftSnapshot->name(leftEntry).toString();
                if (isExcluded(exclusions, name))
                {
                    continue;
                }
                const QString relativePath = relativePathOf(name);
                const auto it = rightIndexByName.constFind(name.toCaseFolded());
                if (it != rightIndexByName.constEnd() && rightSnapshot != nullptr)
                {
                    const std::size_t rightIndex = it.value();
                    rightMatched[rightIndex] = true;
                    addPair(relativePath, leftEntry, rightSnapshot->entries()[rightIndex]);
                }
                else
                {
                    addOneSided(relativePath, leftEntry, true);
                }
                if (compared % 64 == 0)
                {
                    report(compared, outcome.hashed, outcome.errors);
                }
            }
        }

        if (rightSnapshot != nullptr)
        {
            const std::span<const Entry> entries = rightSnapshot->entries();
            for (std::size_t i = 0; i < entries.size(); ++i)
            {
                if (rightMatched[i])
                {
                    continue;
                }
                if (token.isCancelled())
                {
                    outcome.cancelled = true;
                    break;
                }
                const Entry& rightEntry = entries[i];
                const QString name = rightSnapshot->name(rightEntry).toString();
                if (isExcluded(exclusions, name))
                {
                    continue;
                }
                addOneSided(relativePathOf(name), rightEntry, false);
                if (compared % 64 == 0)
                {
                    report(compared, outcome.hashed, outcome.errors);
                }
            }
        }

        report(compared, outcome.hashed, outcome.errors);
        if (outcome.cancelled)
        {
            break;
        }
    }

    report(compared, outcome.hashed, outcome.errors);
    return outcome;
}

// ---------------------------------------------------------------------------
// Copy
// ---------------------------------------------------------------------------

struct CopyItem
{
    QString relativePath;
    std::uint64_t size = 0;
    std::int64_t sourceModified = 0;
    bool isDirectory = false;
    bool toRight = true;
};

struct CopyOutcome
{
    int copied = 0;
    int failed = 0;
    bool cancelled = false;
    QStringList failures;
};

using CopyReport = std::function<void(const QString& relativePath, int filesDone, qint64 bytesDone)>;

std::vector<CopyItem> buildCopyPlan(const std::vector<CompareEntry>& entries,
                                    bool toRight,
                                    bool skipIdentical,
                                    int& conflicts)
{
    std::vector<CopyItem> plan;
    plan.reserve(entries.size());
    conflicts = 0;
    for (const CompareEntry& entry : entries)
    {
        const bool sourceExists = toRight ? entry.leftExists : entry.rightExists;
        if (!sourceExists)
        {
            continue;
        }
        if (skipIdentical && entry.status == CompareStatus::Identical)
        {
            continue;
        }
        const bool sourceIsDirectory = toRight ? entry.leftIsDirectory : entry.rightIsDirectory;
        const bool targetExists = toRight ? entry.rightExists : entry.leftExists;
        const bool targetIsDirectory = toRight ? entry.rightIsDirectory : entry.leftIsDirectory;
        if (!sourceIsDirectory && targetExists && !targetIsDirectory)
        {
            ++conflicts;
        }
        CopyItem item;
        item.relativePath = entry.relativePath;
        item.size = toRight ? entry.leftSize : entry.rightSize;
        item.sourceModified = toRight ? entry.leftModified : entry.rightModified;
        item.isDirectory = sourceIsDirectory;
        item.toRight = toRight;
        plan.push_back(std::move(item));
    }
    return plan;
}

CopyOutcome runCopy(const std::vector<CopyItem>& plan,
                    const QString& leftRoot,
                    const QString& rightRoot,
                    const CancelToken& token,
                    const CopyReport& report)
{
    CopyOutcome outcome;
    QByteArray buffer;
    buffer.resize(copyChunkSize);
    int filesDone = 0;
    qint64 bytesDone = 0;

    for (const CopyItem& item : plan)
    {
        if (token.isCancelled())
        {
            outcome.cancelled = true;
            break;
        }

        const QString sourcePath = joinPath(item.toRight ? leftRoot : rightRoot, item.relativePath);
        const QString targetPath = joinPath(item.toRight ? rightRoot : leftRoot, item.relativePath);
        report(item.relativePath, filesDone, bytesDone);

        if (item.isDirectory)
        {
            if (QDir().mkpath(toWin32Path(targetPath)))
            {
                ++outcome.copied;
            }
            else
            {
                ++outcome.failed;
                outcome.failures.append(CompareDialog::tr("%1: cannot create the folder").arg(item.relativePath));
            }
            continue;
        }

        const QString parent = parentDirectory(targetPath);
        if (!parent.isEmpty() && !QDir().mkpath(toWin32Path(parent)))
        {
            ++outcome.failed;
            ++filesDone;
            outcome.failures.append(CompareDialog::tr("%1: cannot create the target folder").arg(item.relativePath));
            continue;
        }

        QFile source(toWin32Path(sourcePath));
        if (!source.open(QIODevice::ReadOnly))
        {
            ++outcome.failed;
            ++filesDone;
            outcome.failures.append(CompareDialog::tr("%1: %2").arg(item.relativePath, source.errorString()));
            continue;
        }
        // Write next to the target first, so a failed or cancelled overwrite
        // never destroys the file that is already there.
        const QString temporaryPath = targetPath + QStringLiteral(".fccopy");
        QFile target(toWin32Path(temporaryPath));
        if (!target.open(QIODevice::WriteOnly | QIODevice::Truncate))
        {
            ++outcome.failed;
            ++filesDone;
            outcome.failures.append(CompareDialog::tr("%1: %2").arg(item.relativePath, target.errorString()));
            continue;
        }

        bool ok = true;
        bool cancelledFile = false;
        for (;;)
        {
            if (token.isCancelled())
            {
                cancelledFile = true;
                break;
            }
            const qint64 read = source.read(buffer.data(), static_cast<qint64>(buffer.size()));
            if (read < 0)
            {
                ok = false;
                break;
            }
            if (read == 0)
            {
                break;
            }
            if (target.write(buffer.constData(), read) != read)
            {
                ok = false;
                break;
            }
            bytesDone += read;
            report(item.relativePath, filesDone, bytesDone);
        }

        if (ok && !cancelledFile)
        {
            ok = target.flush();
        }
        target.close();
        source.close();

        if (cancelledFile)
        {
            QFile::remove(toWin32Path(temporaryPath));
            outcome.cancelled = true;
            break;
        }
        if (!ok)
        {
            QFile::remove(toWin32Path(temporaryPath));
            ++outcome.failed;
            ++filesDone;
            outcome.failures.append(CompareDialog::tr("%1: copy failed").arg(item.relativePath));
            continue;
        }
        if (QFile::exists(toWin32Path(targetPath)))
        {
            QFile::remove(toWin32Path(targetPath));
        }
        if (!QFile::rename(toWin32Path(temporaryPath), toWin32Path(targetPath)))
        {
            QFile::remove(toWin32Path(temporaryPath));
            ++outcome.failed;
            ++filesDone;
            outcome.failures.append(CompareDialog::tr("%1: cannot replace the target file").arg(item.relativePath));
            continue;
        }

        // Keep the timestamp so the next comparison sees the file as identical.
        if (item.sourceModified > 0)
        {
            QFile timeFile(toWin32Path(targetPath));
            if (timeFile.open(QIODevice::ReadWrite))
            {
                timeFile.setFileTime(fileTimeToDateTime(item.sourceModified), QFileDevice::FileModificationTime);
            }
        }
        ++outcome.copied;
        ++filesDone;
        report(item.relativePath, filesDone, bytesDone);
    }
    return outcome;
}

// ---------------------------------------------------------------------------
// Display helpers
// ---------------------------------------------------------------------------

QString formatSize(std::uint64_t bytes)
{
    constexpr std::uint64_t kilobyte = 1024;
    constexpr std::uint64_t megabyte = kilobyte * 1024;
    constexpr std::uint64_t gigabyte = megabyte * 1024;
    if (bytes >= gigabyte)
    {
        return CompareDialog::tr("%1 GB").arg(
            QString::number(static_cast<double>(bytes) / static_cast<double>(gigabyte), 'f', 2));
    }
    if (bytes >= megabyte)
    {
        return CompareDialog::tr("%1 MB").arg(
            QString::number(static_cast<double>(bytes) / static_cast<double>(megabyte), 'f', 1));
    }
    if (bytes >= kilobyte)
    {
        return CompareDialog::tr("%1 KB").arg(
            QString::number(static_cast<double>(bytes) / static_cast<double>(kilobyte), 'f', 1));
    }
    return CompareDialog::tr("%1 B").arg(bytes);
}

QString statusText(CompareStatus status)
{
    switch (status)
    {
    case CompareStatus::Identical:
        return CompareTableModel::tr("Identical");
    case CompareStatus::Different:
        return CompareTableModel::tr("Different");
    case CompareStatus::OnlyLeft:
        return CompareTableModel::tr("Only left");
    case CompareStatus::OnlyRight:
        return CompareTableModel::tr("Only right");
    }
    return {};
}

QString sizeText(bool exists, bool directory, std::uint64_t size)
{
    if (!exists)
    {
        return {};
    }
    if (directory)
    {
        return CompareTableModel::tr("<DIR>");
    }
    return formatSize(size);
}

QString modifiedText(bool exists, std::int64_t ticks)
{
    if (!exists)
    {
        return {};
    }
    return fileTimeToDateTime(ticks).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
}

QColor statusBackground(CompareStatus status)
{
    switch (status)
    {
    case CompareStatus::Identical:
        return QColor(64, 160, 64, 36);
    case CompareStatus::Different:
        return QColor(220, 160, 32, 48);
    case CompareStatus::OnlyLeft:
        return QColor(64, 128, 220, 40);
    case CompareStatus::OnlyRight:
        return QColor(180, 96, 200, 40);
    }
    return {};
}

} // namespace

// ---------------------------------------------------------------------------
// Progress state shared with the workers (atomics only, no QObject access)
// ---------------------------------------------------------------------------

struct CompareDialog::ProgressState
{
    std::atomic<int> compared{0};
    std::atomic<int> hashed{0};
    std::atomic<int> errors{0};
    std::atomic<int> filesTotal{0};
    std::atomic<int> filesDone{0};
    std::atomic<qint64> bytesTotal{0};
    std::atomic<qint64> bytesDone{0};
    QMutex mutex;
    QString currentPath;
};

// ---------------------------------------------------------------------------
// CompareTableModel
// ---------------------------------------------------------------------------

CompareTableModel::CompareTableModel(QObject* parent)
    : QAbstractTableModel(parent)
{
}

void CompareTableModel::setEntries(std::vector<CompareEntry> entries)
{
    beginResetModel();
    m_entries = std::move(entries);
    rebuildView();
    endResetModel();
}

void CompareTableModel::setFilter(Filter filter)
{
    if (m_filter == filter)
    {
        return;
    }
    beginResetModel();
    m_filter = filter;
    rebuildView();
    endResetModel();
}

CompareTableModel::Filter CompareTableModel::filter() const noexcept
{
    return m_filter;
}

const CompareEntry& CompareTableModel::entryAt(int row) const
{
    Q_ASSERT(row >= 0 && row < count());
    return m_entries[static_cast<std::size_t>(m_view[static_cast<std::size_t>(row)])];
}

int CompareTableModel::count() const
{
    return static_cast<int>(m_view.size());
}

int CompareTableModel::sourceRowCount() const
{
    return static_cast<int>(m_entries.size());
}

bool CompareTableModel::matches(CompareStatus status) const noexcept
{
    switch (m_filter)
    {
    case Filter::All:
        return true;
    case Filter::Different:
        return status == CompareStatus::Different;
    case Filter::OnlyLeft:
        return status == CompareStatus::OnlyLeft;
    case Filter::OnlyRight:
        return status == CompareStatus::OnlyRight;
    case Filter::Identical:
        return status == CompareStatus::Identical;
    }
    return true;
}

void CompareTableModel::rebuildView()
{
    m_view.clear();
    m_view.reserve(m_entries.size());
    for (int i = 0; i < static_cast<int>(m_entries.size()); ++i)
    {
        if (matches(m_entries[static_cast<std::size_t>(i)].status))
        {
            m_view.push_back(i);
        }
    }
    sortView();
}

int CompareTableModel::compareEntries(int lhs, int rhs, int column) const noexcept
{
    const CompareEntry& left = m_entries[static_cast<std::size_t>(lhs)];
    const CompareEntry& right = m_entries[static_cast<std::size_t>(rhs)];
    const auto compareValues = [](auto first, auto second) {
        return first < second ? -1 : (first > second ? 1 : 0);
    };
    switch (column)
    {
    case PathColumn:
        return naturalCompare(QStringView(left.relativePath), QStringView(right.relativePath));
    case StatusColumn:
        return compareValues(static_cast<int>(left.status), static_cast<int>(right.status));
    case LeftSizeColumn:
        return compareValues(left.leftSize, right.leftSize);
    case RightSizeColumn:
        return compareValues(left.rightSize, right.rightSize);
    case LeftModifiedColumn:
        return compareValues(left.leftModified, right.leftModified);
    case RightModifiedColumn:
        return compareValues(left.rightModified, right.rightModified);
    default:
        return 0;
    }
}

void CompareTableModel::sortView()
{
    if (m_view.size() < 2)
    {
        return;
    }
    const auto compare = [this](int lhs, int rhs) {
        const int primary = compareEntries(lhs, rhs, m_sortColumn);
        if (primary != 0)
        {
            return m_sortOrder == Qt::AscendingOrder ? primary < 0 : primary > 0;
        }
        // Deterministic tie-break, always ascending by path.
        return compareEntries(lhs, rhs, PathColumn) < 0;
    };
    std::ranges::sort(m_view, compare);
}

void CompareTableModel::sort(int column, Qt::SortOrder order)
{
    if (column < 0 || column >= ColumnCount)
    {
        return;
    }
    m_sortColumn = column;
    m_sortOrder = order;
    if (m_view.size() < 2)
    {
        return;
    }

    emit layoutAboutToBeChanged();
    const QModelIndexList persistent = persistentIndexList();
    const std::vector<int> oldView = m_view;

    sortView();

    std::vector<int> newPosition(m_entries.size(), -1);
    for (int row = 0; row < static_cast<int>(m_view.size()); ++row)
    {
        newPosition[static_cast<std::size_t>(m_view[static_cast<std::size_t>(row)])] = row;
    }

    QModelIndexList updated;
    updated.reserve(persistent.size());
    for (const QModelIndex& index : persistent)
    {
        const int entryIndex = oldView[static_cast<std::size_t>(index.row())];
        updated.push_back(this->index(newPosition[static_cast<std::size_t>(entryIndex)], index.column()));
    }
    changePersistentIndexList(persistent, updated);

    emit layoutChanged();
}

int CompareTableModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : count();
}

int CompareTableModel::columnCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : ColumnCount;
}

QVariant CompareTableModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= count())
    {
        return {};
    }
    const CompareEntry& entry = entryAt(index.row());
    switch (role)
    {
    case Qt::DisplayRole:
        switch (index.column())
        {
        case PathColumn:
            return QDir::toNativeSeparators(entry.relativePath);
        case StatusColumn:
            return statusText(entry.status);
        case LeftSizeColumn:
            return sizeText(entry.leftExists, entry.leftIsDirectory, entry.leftSize);
        case RightSizeColumn:
            return sizeText(entry.rightExists, entry.rightIsDirectory, entry.rightSize);
        case LeftModifiedColumn:
            return modifiedText(entry.leftExists, entry.leftModified);
        case RightModifiedColumn:
            return modifiedText(entry.rightExists, entry.rightModified);
        default:
            return {};
        }
    case Qt::TextAlignmentRole:
        if (index.column() == LeftSizeColumn || index.column() == RightSizeColumn
            || index.column() == LeftModifiedColumn || index.column() == RightModifiedColumn)
        {
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        }
        return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
    case Qt::BackgroundRole:
        return statusBackground(entry.status);
    case Qt::ToolTipRole:
        return QDir::toNativeSeparators(entry.relativePath);
    default:
        return {};
    }
}

QVariant CompareTableModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
    {
        return QAbstractTableModel::headerData(section, orientation, role);
    }
    switch (section)
    {
    case PathColumn:
        return tr("Relative Path");
    case StatusColumn:
        return tr("Status");
    case LeftSizeColumn:
        return tr("Left Size");
    case RightSizeColumn:
        return tr("Right Size");
    case LeftModifiedColumn:
        return tr("Left Modified");
    case RightModifiedColumn:
        return tr("Right Modified");
    default:
        return {};
    }
}

// ---------------------------------------------------------------------------
// CompareDialog
// ---------------------------------------------------------------------------

CompareDialog::CompareDialog(const QString& leftPath, const QString& rightPath, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Compare Directories"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(1100, 680);

    m_model = new CompareTableModel(this);

    m_leftEdit = new QLineEdit(leftPath, this);
    m_leftEdit->setClearButtonEnabled(true);
    m_rightEdit = new QLineEdit(rightPath, this);
    m_rightEdit->setClearButtonEnabled(true);
    m_browseLeftButton = new QPushButton(tr("Browse..."), this);
    m_browseRightButton = new QPushButton(tr("Browse..."), this);
    m_swapButton = new QPushButton(tr("Swap"), this);

    auto* leftLabel = new QLabel(tr("&Left:"), this);
    leftLabel->setBuddy(m_leftEdit);
    auto* rightLabel = new QLabel(tr("&Right:"), this);
    rightLabel->setBuddy(m_rightEdit);

    auto* leftRow = new QHBoxLayout;
    leftRow->addWidget(leftLabel);
    leftRow->addWidget(m_leftEdit, 1);
    leftRow->addWidget(m_browseLeftButton);

    auto* rightRow = new QHBoxLayout;
    rightRow->addWidget(rightLabel);
    rightRow->addWidget(m_rightEdit, 1);
    rightRow->addWidget(m_browseRightButton);
    rightRow->addWidget(m_swapButton);

    m_subdirectoriesCheck = new QCheckBox(tr("Include &subdirectories"), this);
    m_subdirectoriesCheck->setChecked(true);
    m_hashCheck = new QCheckBox(tr("Compare by content (&hash)"), this);
    auto* optionsRow = new QHBoxLayout;
    optionsRow->addWidget(m_subdirectoriesCheck);
    optionsRow->addWidget(m_hashCheck);
    optionsRow->addStretch(1);

    m_exclusionEdit = new QLineEdit(this);
    m_exclusionEdit->setPlaceholderText(tr("Masks separated by ';', for example *.tmp;*.log"));
    auto* exclusionLabel = new QLabel(tr("&Exclusions:"), this);
    exclusionLabel->setBuddy(m_exclusionEdit);
    auto* exclusionRow = new QHBoxLayout;
    exclusionRow->addWidget(exclusionLabel);
    exclusionRow->addWidget(m_exclusionEdit, 1);

    m_startButton = new QPushButton(tr("&Start"), this);
    m_startButton->setDefault(true);
    m_stopButton = new QPushButton(tr("St&op"), this);
    m_copyRightButton = new QPushButton(tr("Copy %1 Right").arg(QChar(0x2192)), this);
    m_copyLeftButton = new QPushButton(tr("Copy %1 Left").arg(QChar(0x2190)), this);
    m_syncRightButton = new QPushButton(tr("Synchronize %1 Right").arg(QChar(0x2192)), this);
    m_syncLeftButton = new QPushButton(tr("Synchronize %1 Left").arg(QChar(0x2190)), this);
    for (QPushButton* button : {m_copyRightButton, m_copyLeftButton, m_syncRightButton, m_syncLeftButton})
    {
        button->setEnabled(false);
    }

    m_filterCombo = new QComboBox(this);
    m_filterCombo->addItem(tr("All"), static_cast<int>(CompareTableModel::Filter::All));
    m_filterCombo->addItem(tr("Different"), static_cast<int>(CompareTableModel::Filter::Different));
    m_filterCombo->addItem(tr("Only left"), static_cast<int>(CompareTableModel::Filter::OnlyLeft));
    m_filterCombo->addItem(tr("Only right"), static_cast<int>(CompareTableModel::Filter::OnlyRight));
    m_filterCombo->addItem(tr("Identical"), static_cast<int>(CompareTableModel::Filter::Identical));
    auto* filterLabel = new QLabel(tr("&Filter:"), this);
    filterLabel->setBuddy(m_filterCombo);

    m_table = new QTableView(this);
    m_table->setModel(m_model);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    m_table->setWordWrap(false);
    m_table->setTextElideMode(Qt::ElideMiddle);
    m_table->verticalHeader()->setVisible(false);
    m_table->setSortingEnabled(true);
    auto* header = m_table->horizontalHeader();
    header->setStretchLastSection(false);
    header->setSectionResizeMode(CompareTableModel::PathColumn, QHeaderView::Stretch);
    header->setSectionResizeMode(CompareTableModel::StatusColumn, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(CompareTableModel::LeftSizeColumn, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(CompareTableModel::RightSizeColumn, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(CompareTableModel::LeftModifiedColumn, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(CompareTableModel::RightModifiedColumn, QHeaderView::ResizeToContents);
    m_table->sortByColumn(CompareTableModel::PathColumn, Qt::AscendingOrder);

    m_progress = new QProgressBar(this);
    m_progress->setRange(0, 1);
    m_progress->setValue(0);
    m_cancelButton = new QPushButton(tr("Cancel"), this);
    m_cancelButton->setEnabled(false);

    m_statusLabel = new QLabel(tr("Ready."), this);
    m_statusLabel->setTextFormat(Qt::PlainText);
    m_statusLabel->setWordWrap(true);

    auto* closeButton = new QPushButton(tr("Close"), this);

    m_progressTimer = new QTimer(this);
    m_progressTimer->setInterval(progressIntervalMs);

    auto* actionRow = new QHBoxLayout;
    actionRow->addWidget(m_startButton);
    actionRow->addWidget(m_stopButton);
    actionRow->addSpacing(12);
    actionRow->addWidget(m_copyRightButton);
    actionRow->addWidget(m_copyLeftButton);
    actionRow->addWidget(m_syncRightButton);
    actionRow->addWidget(m_syncLeftButton);
    actionRow->addStretch(1);

    auto* filterRow = new QHBoxLayout;
    filterRow->addWidget(filterLabel);
    filterRow->addWidget(m_filterCombo);
    filterRow->addStretch(1);

    auto* progressRow = new QHBoxLayout;
    progressRow->addWidget(m_progress, 1);
    progressRow->addWidget(m_cancelButton);

    auto* bottomRow = new QHBoxLayout;
    bottomRow->addStretch(1);
    bottomRow->addWidget(closeButton);

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->addLayout(leftRow);
    mainLayout->addLayout(rightRow);
    mainLayout->addLayout(optionsRow);
    mainLayout->addLayout(exclusionRow);
    mainLayout->addLayout(actionRow);
    mainLayout->addLayout(filterRow);
    mainLayout->addWidget(m_table, 1);
    mainLayout->addLayout(progressRow);
    mainLayout->addWidget(m_statusLabel);
    mainLayout->addLayout(bottomRow);

    connect(m_browseLeftButton, &QPushButton::clicked, this, [this] { browseInto(m_leftEdit); });
    connect(m_browseRightButton, &QPushButton::clicked, this, [this] { browseInto(m_rightEdit); });
    connect(m_swapButton, &QPushButton::clicked, this, &CompareDialog::swapPaths);
    connect(m_startButton, &QPushButton::clicked, this, &CompareDialog::startScan);
    connect(m_stopButton, &QPushButton::clicked, this, &CompareDialog::stopScan);
    connect(m_cancelButton, &QPushButton::clicked, this, &CompareDialog::cancelCopy);
    connect(m_copyRightButton, &QPushButton::clicked, this, [this] { startCopyTo(true); });
    connect(m_copyLeftButton, &QPushButton::clicked, this, [this] { startCopyTo(false); });
    connect(m_syncRightButton, &QPushButton::clicked, this, [this] { synchronizeTo(true); });
    connect(m_syncLeftButton, &QPushButton::clicked, this, [this] { synchronizeTo(false); });
    connect(m_filterCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        m_model->setFilter(static_cast<CompareTableModel::Filter>(m_filterCombo->itemData(index).toInt()));
        updateSummary();
        updateControls();
    });
    connect(m_table->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this] { updateControls(); });
    connect(m_progressTimer, &QTimer::timeout, this, &CompareDialog::updateProgressDisplay);
    connect(closeButton, &QPushButton::clicked, this, [this] { reject(); });

    updateControls();
    updateSummary();

    if (!leftPath.trimmed().isEmpty() && !rightPath.trimmed().isEmpty())
    {
        QTimer::singleShot(0, this, &CompareDialog::startScan);
    }
}

CompareDialog::~CompareDialog()
{
    // The workers capture no pointer to this dialog; bumping the generations
    // makes late results harmless and the tokens stop the work itself.
    ++m_scanGeneration;
    ++m_copyGeneration;
    if (m_scanCancel != nullptr)
    {
        m_scanCancel->cancel();
    }
    if (m_copyCancel != nullptr)
    {
        m_copyCancel->cancel();
    }
}

void CompareDialog::reject()
{
    if (m_scanCancel != nullptr)
    {
        m_scanCancel->cancel();
    }
    if (m_copyCancel != nullptr)
    {
        m_copyCancel->cancel();
    }
    QDialog::reject();
}

void CompareDialog::browseInto(QLineEdit* edit)
{
    const QString directory = QFileDialog::getExistingDirectory(this, tr("Select directory"), edit->text());
    if (!directory.isEmpty())
    {
        edit->setText(QDir::toNativeSeparators(directory));
    }
}

void CompareDialog::swapPaths()
{
    if (m_scanning || m_copying)
    {
        return;
    }
    const QString left = m_leftEdit->text();
    m_leftEdit->setText(m_rightEdit->text());
    m_rightEdit->setText(left);
    m_model->setEntries({});
    m_progress->setRange(0, 1);
    m_progress->setValue(0);
    m_progress->setFormat(QString());
    m_statusLabel->setText(tr("Directories swapped. Start a comparison."));
    updateControls();
}

void CompareDialog::startScan()
{
    if (m_scanning || m_copying)
    {
        return;
    }
    const QString leftRoot = QDir::cleanPath(QDir::fromNativeSeparators(m_leftEdit->text().trimmed()));
    const QString rightRoot = QDir::cleanPath(QDir::fromNativeSeparators(m_rightEdit->text().trimmed()));
    if (leftRoot.isEmpty() || rightRoot.isEmpty())
    {
        QMessageBox::warning(this, tr("Compare Directories"), tr("Select both directories first."));
        return;
    }
    if (leftRoot.compare(rightRoot, Qt::CaseInsensitive) == 0)
    {
        QMessageBox::information(this, tr("Compare Directories"), tr("The two directories are the same."));
        return;
    }

    ++m_scanGeneration;
    const quint64 generation = m_scanGeneration;
    m_scanning = true;
    m_model->setEntries({});
    m_scanCancel = std::make_shared<CancelSource>();
    m_progressState = std::make_shared<ProgressState>();
    const std::shared_ptr<ProgressState> progress = m_progressState;

    ScanOptions options;
    options.leftRoot = leftRoot;
    options.rightRoot = rightRoot;
    options.exclusionMasks = m_exclusionEdit->text();
    options.includeSubdirectories = m_subdirectoriesCheck->isChecked();
    options.compareByHash = m_hashCheck->isChecked();
    const CancelToken token = m_scanCancel->token();

    m_progress->setRange(0, 0);
    m_progress->setFormat(tr("Scanning..."));
    m_progress->setValue(0);
    m_statusLabel->setText(tr("Scanning..."));
    m_progressTimer->start();
    updateControls();

    auto* watcher = new QFutureWatcher<ScanOutcome>(this); // NOLINT: Qt-parented object
    connect(watcher, &QFutureWatcher<ScanOutcome>::finished, this, [this, watcher, generation] {
        ScanOutcome outcome = watcher->result();
        watcher->deleteLater();
        handleScanFinished(std::move(outcome.entries), outcome.hashed, outcome.errors, outcome.cancelled, generation);
    });

    const auto report = [progress](int compared, int hashed, int errors) {
        progress->compared.store(compared, std::memory_order_relaxed);
        progress->hashed.store(hashed, std::memory_order_relaxed);
        progress->errors.store(errors, std::memory_order_relaxed);
    };
    watcher->setFuture(QtConcurrent::run([options, token, report] { return runScan(options, token, report); }));
}

void CompareDialog::stopScan()
{
    if (!m_scanning || m_scanCancel == nullptr)
    {
        return;
    }
    m_scanCancel->cancel();
}

void CompareDialog::startCopyTo(bool toRight)
{
    if (m_scanning || m_copying || m_table->selectionModel() == nullptr)
    {
        return;
    }
    std::vector<CompareEntry> entries;
    const QModelIndexList selected = m_table->selectionModel()->selectedRows();
    entries.reserve(static_cast<std::size_t>(selected.size()));
    for (const QModelIndex& index : selected)
    {
        entries.push_back(m_model->entryAt(index.row()));
    }
    copyEntries(std::move(entries), toRight, false);
}

void CompareDialog::synchronizeTo(bool toRight)
{
    if (m_scanning || m_copying)
    {
        return;
    }
    std::vector<CompareEntry> entries;
    entries.reserve(static_cast<std::size_t>(m_model->count()));
    for (int row = 0; row < m_model->count(); ++row)
    {
        entries.push_back(m_model->entryAt(row));
    }
    copyEntries(std::move(entries), toRight, true);
}

void CompareDialog::copyEntries(std::vector<CompareEntry> entries, bool toRight, bool skipIdentical)
{
    if (m_scanning || m_copying)
    {
        return;
    }
    const QString leftRoot = QDir::cleanPath(QDir::fromNativeSeparators(m_leftEdit->text().trimmed()));
    const QString rightRoot = QDir::cleanPath(QDir::fromNativeSeparators(m_rightEdit->text().trimmed()));
    if (leftRoot.isEmpty() || rightRoot.isEmpty())
    {
        QMessageBox::warning(this, tr("Copy"), tr("Select both directories first."));
        return;
    }

    int conflicts = 0;
    std::vector<CopyItem> plan = buildCopyPlan(entries, toRight, skipIdentical, conflicts);
    if (plan.empty())
    {
        QMessageBox::information(this, tr("Copy"),
                                 skipIdentical ? tr("Nothing to synchronize: the filtered view has no items to copy.")
                                               : tr("Nothing to copy: the selection has no source-side items."));
        return;
    }

    int fileCount = 0;
    int folderCount = 0;
    qint64 bytesTotal = 0;
    for (const CopyItem& item : plan)
    {
        if (item.isDirectory)
        {
            ++folderCount;
        }
        else
        {
            ++fileCount;
            bytesTotal += static_cast<qint64>(item.size);
        }
    }

    const QString source = QDir::toNativeSeparators(toRight ? leftRoot : rightRoot);
    const QString target = QDir::toNativeSeparators(toRight ? rightRoot : leftRoot);
    QString text = skipIdentical ? tr("Synchronize %1 item(s) from\n%2\nto\n%3?")
                                      .arg(static_cast<int>(plan.size()))
                                      .arg(source, target)
                                : tr("Copy %1 item(s) from\n%2\nto\n%3?")
                                      .arg(static_cast<int>(plan.size()))
                                      .arg(source, target);
    text += QStringLiteral("\n\n");
    text += tr("%1 file(s) and %2 folder(s), %3.")
                .arg(fileCount)
                .arg(folderCount)
                .arg(formatSize(static_cast<std::uint64_t>(bytesTotal)));
    if (skipIdentical)
    {
        text += QStringLiteral("\n");
        text += tr("Identical items are skipped.");
    }
    if (conflicts > 0)
    {
        text += QStringLiteral("\n");
        text += tr("%1 existing file(s) will be overwritten.").arg(conflicts);
    }
    if (QMessageBox::question(this, skipIdentical ? tr("Synchronize") : tr("Copy"), text,
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
        != QMessageBox::Yes)
    {
        return;
    }

    ++m_copyGeneration;
    const quint64 generation = m_copyGeneration;
    m_copying = true;
    m_copyCancel = std::make_shared<CancelSource>();
    m_progressState = std::make_shared<ProgressState>();
    const std::shared_ptr<ProgressState> progress = m_progressState;
    progress->filesTotal.store(fileCount, std::memory_order_relaxed);
    progress->bytesTotal.store(bytesTotal, std::memory_order_relaxed);

    m_progress->setRange(0, fileCount > 0 ? fileCount : 1);
    m_progress->setValue(0);
    m_progress->setTextVisible(true);
    m_progress->setFormat(tr("%v of %m file(s)"));
    m_statusLabel->setText(tr("Copying..."));
    m_progressTimer->start();
    updateControls();

    const CancelToken token = m_copyCancel->token();
    const auto report = [progress](const QString& relativePath, int filesDone, qint64 bytesDone) {
        progress->filesDone.store(filesDone, std::memory_order_relaxed);
        progress->bytesDone.store(bytesDone, std::memory_order_relaxed);
        QMutexLocker<QMutex> locker(&progress->mutex);
        progress->currentPath = relativePath;
    };

    auto* watcher = new QFutureWatcher<CopyOutcome>(this); // NOLINT: Qt-parented object
    connect(watcher, &QFutureWatcher<CopyOutcome>::finished, this, [this, watcher, generation] {
        CopyOutcome outcome = watcher->result();
        watcher->deleteLater();
        handleCopyFinished(outcome.copied, outcome.failed, outcome.cancelled, outcome.failures, generation);
    });
    watcher->setFuture(QtConcurrent::run([plan = std::move(plan), leftRoot, rightRoot, token, report] {
        return runCopy(plan, leftRoot, rightRoot, token, report);
    }));
}

void CompareDialog::cancelCopy()
{
    if (!m_copying || m_copyCancel == nullptr)
    {
        return;
    }
    m_copyCancel->cancel();
}

void CompareDialog::updateControls()
{
    const bool busy = m_scanning || m_copying;
    m_startButton->setEnabled(!busy);
    m_stopButton->setEnabled(m_scanning);
    m_cancelButton->setEnabled(m_copying);
    m_swapButton->setEnabled(!busy);
    m_browseLeftButton->setEnabled(!busy);
    m_browseRightButton->setEnabled(!busy);
    m_leftEdit->setEnabled(!busy);
    m_rightEdit->setEnabled(!busy);
    m_subdirectoriesCheck->setEnabled(!busy);
    m_hashCheck->setEnabled(!busy);
    m_exclusionEdit->setEnabled(!busy);

    bool anyLeft = false;
    bool anyRight = false;
    if (!busy && m_table->selectionModel() != nullptr)
    {
        const QModelIndexList selected = m_table->selectionModel()->selectedRows();
        for (const QModelIndex& index : selected)
        {
            const CompareEntry& entry = m_model->entryAt(index.row());
            anyLeft = anyLeft || entry.leftExists;
            anyRight = anyRight || entry.rightExists;
        }
    }
    m_copyRightButton->setEnabled(anyLeft);
    m_copyLeftButton->setEnabled(anyRight);
    m_syncRightButton->setEnabled(!busy && m_model->count() > 0);
    m_syncLeftButton->setEnabled(!busy && m_model->count() > 0);
}

void CompareDialog::updateProgressDisplay()
{
    if (m_progressState == nullptr)
    {
        return;
    }
    if (m_scanning)
    {
        m_statusLabel->setText(tr("Scanning... %1 entries compared, %2 hashed, %3 error(s)")
                                   .arg(m_progressState->compared.load(std::memory_order_relaxed))
                                   .arg(m_progressState->hashed.load(std::memory_order_relaxed))
                                   .arg(m_progressState->errors.load(std::memory_order_relaxed)));
        return;
    }
    if (m_copying)
    {
        const int done = m_progressState->filesDone.load(std::memory_order_relaxed);
        const int total = m_progressState->filesTotal.load(std::memory_order_relaxed);
        const qint64 bytes = m_progressState->bytesDone.load(std::memory_order_relaxed);
        const qint64 bytesTotal = m_progressState->bytesTotal.load(std::memory_order_relaxed);
        m_progress->setValue(done);

        QString path;
        {
            QMutexLocker<QMutex> locker(&m_progressState->mutex);
            path = m_progressState->currentPath;
        }
        const int current = total > 0 ? std::min(done + 1, total) : 0;
        m_statusLabel->setText(tr("Copying %1 of %2 file(s), %3 of %4: %5")
                                   .arg(current)
                                   .arg(total)
                                   .arg(formatSize(static_cast<std::uint64_t>(std::max<qint64>(bytes, 0))))
                                   .arg(formatSize(static_cast<std::uint64_t>(std::max<qint64>(bytesTotal, 0))))
                                   .arg(QDir::toNativeSeparators(path)));
    }
}

void CompareDialog::updateSummary()
{
    if (m_scanning || m_copying)
    {
        return;
    }
    if (m_model->sourceRowCount() == 0)
    {
        m_statusLabel->setText(tr("Ready."));
        return;
    }
    m_statusLabel->setText(
        tr("Showing %1 of %2 item(s).").arg(m_model->count()).arg(m_model->sourceRowCount()));
}

void CompareDialog::handleScanFinished(std::vector<CompareEntry> entries,
                                       int hashed,
                                       int errors,
                                       bool cancelled,
                                       quint64 generation)
{
    if (generation != m_scanGeneration)
    {
        return;
    }
    m_scanning = false;
    m_progressTimer->stop();
    m_scanCancel.reset();
    m_progressState.reset();
    m_progress->setRange(0, 1);
    m_progress->setValue(0);
    m_progress->setFormat(QString());

    int identical = 0;
    int different = 0;
    int onlyLeft = 0;
    int onlyRight = 0;
    for (const CompareEntry& entry : entries)
    {
        switch (entry.status)
        {
        case CompareStatus::Identical:
            ++identical;
            break;
        case CompareStatus::Different:
            ++different;
            break;
        case CompareStatus::OnlyLeft:
            ++onlyLeft;
            break;
        case CompareStatus::OnlyRight:
            ++onlyRight;
            break;
        }
    }
    m_model->setEntries(std::move(entries));

    QString text = cancelled ? tr("Comparison stopped (partial results).") : tr("Comparison finished.");
    text += u' ';
    text += tr("%1 identical, %2 different, %3 only left, %4 only right.")
                .arg(identical)
                .arg(different)
                .arg(onlyLeft)
                .arg(onlyRight);
    if (hashed > 0)
    {
        text += u' ';
        text += tr("%1 file(s) hashed.").arg(hashed);
    }
    if (errors > 0)
    {
        text += u' ';
        text += tr("%1 error(s).").arg(errors);
    }
    m_statusLabel->setText(text);
    updateControls();
}

void CompareDialog::handleCopyFinished(int copied,
                                       int failed,
                                       bool cancelled,
                                       const QStringList& failures,
                                       quint64 generation)
{
    if (generation != m_copyGeneration)
    {
        return;
    }
    m_copying = false;
    m_progressTimer->stop();
    m_copyCancel.reset();
    m_progressState.reset();
    m_progress->setRange(0, 1);
    m_progress->setValue(0);
    m_progress->setFormat(QString());

    m_statusLabel->setText(cancelled ? tr("Copy cancelled: %1 item(s) copied, %2 failed.").arg(copied).arg(failed)
                                     : tr("Copy finished: %1 item(s) copied, %2 failed.").arg(copied).arg(failed));

    if (!failures.isEmpty())
    {
        constexpr int maxShownFailures = 10;
        QStringList lines = failures.sliced(0, std::min<int>(maxShownFailures, static_cast<int>(failures.size())));
        if (static_cast<int>(failures.size()) > maxShownFailures)
        {
            lines.append(tr("... and %1 more.").arg(static_cast<int>(failures.size()) - maxShownFailures));
        }
        QMessageBox::warning(this, tr("Copy"), lines.join(u'\n'));
    }

    if (copied > 0)
    {
        emit changed();
    }
    updateControls();
}

} // namespace fc
