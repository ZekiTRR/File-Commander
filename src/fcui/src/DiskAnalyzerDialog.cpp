#include "fcui/DiskAnalyzerDialog.h"

#include "fccore/PathUtils.h"
#include "fcwin/DirectoryReader.h"

#include <QAbstractTableModel>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFontMetrics>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QRectF>
#include <QResizeEvent>
#include <QSizePolicy>
#include <QSplitter>
#include <QTableView>
#include <QTimer>
#include <QToolTip>
#include <QUrl>
#include <QVBoxLayout>
#include <QVariant>
#include <QtConcurrentRun>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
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

} // namespace

// Shared between the dialog and the scan task. The worker writes the tree and
// the counters; the UI thread only reads counters while the scan runs and the
// tree once the future has finished (the future provides the happens-before).
struct DiskAnalyzerDialog::ScanContext
{
    struct DirectoryRecord
    {
        QString path;
        std::vector<std::uint32_t> childDirectories;
        std::uint64_t totalSize = 0;
        std::uint64_t fileCount = 0;
        std::uint64_t directFileSize = 0;
        std::uint32_t directFileCount = 0;
        std::uint32_t parent = noDirectory;
    };

    QString rootPath;
    std::vector<DirectoryRecord> directories;
    std::vector<AnalyzedFile> largestFiles;

    std::atomic<bool> cancelled{false};
    std::atomic<std::uint64_t> filesSeen{0};
    std::atomic<std::uint64_t> directoriesSeen{0};
    std::atomic<std::uint64_t> bytesSeen{0};
    std::atomic<std::uint64_t> readErrors{0};

    std::mutex currentMutex;
    QString currentDirectory;
};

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
        std::uint64_t size = 0;
        int directoryIndex = -1;
    };

    explicit TreemapWidget(QWidget* parent = nullptr);

    void setEntries(std::vector<Entry> entries);
    void setEmptyText(const QString& text);

    std::function<void(int)> onDirectoryActivated;
    std::function<void()> onGoUpRequested;

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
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
        std::uint64_t size = 0;
        int directoryIndex = -1;
    };

    void relayout();
    [[nodiscard]] const Tile* tileAt(const QPointF& position) const;

    std::vector<Entry> m_entries;
    std::vector<Tile> m_tiles;
    QString m_emptyText;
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
        endResetModel();
    }

    [[nodiscard]] QString folderAt(int row) const
    {
        if (row < 0 || row >= static_cast<int>(m_rows.size()))
        {
            return {};
        }
        return m_rows[static_cast<std::size_t>(row)].folder;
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
        const AnalyzedFile& file = m_rows[static_cast<std::size_t>(index.row())];
        if (role == Qt::DisplayRole)
        {
            switch (index.column())
            {
            case NameColumn:
                return file.name;
            case FolderColumn:
                return QDir::toNativeSeparators(file.folder);
            case SizeColumn:
                return formatSize(file.size);
            default:
                return {};
            }
        }
        if (role == Qt::ToolTipRole)
        {
            return QDir::toNativeSeparators(joinPath(file.folder, file.name));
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
    std::vector<AnalyzedFile> m_rows;
};

std::shared_ptr<DiskAnalyzerDialog::ScanContext> DiskAnalyzerDialog::runScan(std::shared_ptr<ScanContext> context)
{
    auto& directories = context->directories;
    directories.push_back(ScanContext::DirectoryRecord{});
    directories.front().path = context->rootPath;

    std::vector<std::uint32_t> pending;
    pending.push_back(0);

    std::vector<AnalyzedFile> largest;
    largest.reserve(maxLargestFiles + 1);

    while (!pending.empty())
    {
        if (context->cancelled.load(std::memory_order_relaxed))
        {
            break;
        }
        const std::uint32_t directoryIndex = pending.back();
        pending.pop_back();
        const QString directoryPath = directories[directoryIndex].path;

        {
            const std::lock_guard lock(context->currentMutex);
            context->currentDirectory = directoryPath;
        }
        context->directoriesSeen.fetch_add(1, std::memory_order_relaxed);

        auto snapshot = win::readDirectory(directoryPath);
        if (!snapshot)
        {
            context->readErrors.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        const DirectorySnapshotPtr& listing = *snapshot;

        for (const Entry& entry : listing->entries())
        {
            if (context->cancelled.load(std::memory_order_relaxed))
            {
                break;
            }
            const bool isReparsePoint = (entry.attributes & reparsePointAttribute) != 0;
            if (entry.kind == EntryKind::Directory)
            {
                if (isReparsePoint)
                {
                    continue; // Never follow junctions or directory symlinks.
                }
                ScanContext::DirectoryRecord child;
                child.path = joinPath(directoryPath, listing->name(entry).toString());
                child.parent = directoryIndex;
                const std::uint32_t childIndex = static_cast<std::uint32_t>(directories.size());
                directories.push_back(std::move(child));
                directories[directoryIndex].childDirectories.push_back(childIndex);
                pending.push_back(childIndex);
            }
            else if (entry.kind == EntryKind::File)
            {
                AnalyzedFile file;
                file.name = listing->name(entry).toString();
                file.folder = directoryPath;
                file.size = entry.size;

                directories[directoryIndex].directFileSize += entry.size;
                ++directories[directoryIndex].directFileCount;
                context->filesSeen.fetch_add(1, std::memory_order_relaxed);
                context->bytesSeen.fetch_add(entry.size, std::memory_order_relaxed);

                if (largest.size() < maxLargestFiles)
                {
                    largest.push_back(std::move(file));
                    std::push_heap(largest.begin(), largest.end(), sizeGreater);
                }
                else if (!largest.empty() && file.size > largest.front().size)
                {
                    std::pop_heap(largest.begin(), largest.end(), sizeGreater);
                    largest.back() = std::move(file);
                    std::push_heap(largest.begin(), largest.end(), sizeGreater);
                }
            }
        }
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

    std::sort(largest.begin(), largest.end(), [](const AnalyzedFile& left, const AnalyzedFile& right) {
        return left.size > right.size;
    });
    context->largestFiles = std::move(largest);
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
        m_tiles.push_back(Tile{QRectF(), entry.name, entry.sizeText, entry.tooltip, entry.size, entry.directoryIndex});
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
        const int hue = (static_cast<int>(index) * 53 + 190) % 360;
        QColor color = QColor::fromHsv(hue, 120, 215);
        if (static_cast<int>(index) == m_hovered)
        {
            color = color.lighter(112);
        }
        painter.fillRect(inner, color);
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
    m_treemap->setEmptyText(tr("No data to display."));
    m_treemap->onDirectoryActivated = [this](int directoryIndex) {
        showDirectory(static_cast<std::uint32_t>(directoryIndex));
    };
    m_treemap->onGoUpRequested = [this] { navigateUp(); };

    m_filesModel = new LargestFilesModel(this);
    m_filesView = new QTableView(this);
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

    auto* navigationLayout = new QHBoxLayout;
    navigationLayout->addWidget(m_upButton);
    navigationLayout->addWidget(m_pathLabel, 1);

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
    treemapLayout->addWidget(m_treemap, 1);

    auto* splitter = new QSplitter(Qt::Vertical, this);
    splitter->addWidget(treemapPanel);
    splitter->addWidget(m_filesView);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 1);

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->addWidget(m_summaryLabel);
    mainLayout->addLayout(progressLayout);
    mainLayout->addWidget(splitter, 1);
    mainLayout->addLayout(buttonLayout);

    connect(m_upButton, &QPushButton::clicked, this, &DiskAnalyzerDialog::navigateUp);
    connect(m_cancelButton, &QPushButton::clicked, this, &DiskAnalyzerDialog::requestCancel);
    connect(m_closeButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_filesView, &QTableView::doubleClicked, this, [this](const QModelIndex& index) {
        openContainingFolder(index.row());
    });

    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(200);
    connect(m_pollTimer, &QTimer::timeout, this, &DiskAnalyzerDialog::pollProgress);

    startScan();
}

DiskAnalyzerDialog::~DiskAnalyzerDialog()
{
    discardScan();
}

void DiskAnalyzerDialog::done(int result)
{
    discardScan();
    QDialog::done(result);
}

void DiskAnalyzerDialog::startScan()
{
    m_context = std::make_shared<ScanContext>();
    m_context->rootPath = m_rootPath;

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
    m_filesModel->setRows({});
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
        std::uint64_t size = 0;
        int directoryIndex = -1;
    };
    std::vector<Candidate> candidates;
    candidates.reserve(directory.childDirectories.size() + 1);
    for (const std::uint32_t child : directory.childDirectories)
    {
        const QString& childPath = directories[child].path;
        const qsizetype slash = childPath.lastIndexOf(u'/');
        candidates.push_back(Candidate{slash >= 0 ? childPath.mid(slash + 1) : childPath,
                                       directories[child].totalSize,
                                       static_cast<int>(child)});
    }
    if (directory.directFileSize > 0)
    {
        candidates.push_back(Candidate{tr("Files"), directory.directFileSize, -1});
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& left, const Candidate& right) {
        return left.size > right.size;
    });

    const std::uint64_t levelTotal = std::max<std::uint64_t>(directory.totalSize, 1);
    const auto makeEntry = [levelTotal](const QString& name, std::uint64_t size, int tileDirectory) {
        TreemapWidget::Entry entry;
        entry.name = name;
        entry.size = size;
        entry.sizeText = formatSize(size);
        entry.directoryIndex = tileDirectory;
        const double percent = 100.0 * static_cast<double>(size) / static_cast<double>(levelTotal);
        entry.tooltip = DiskAnalyzerDialog::tr("%1\n%2 (%3%)")
                            .arg(name, formatSize(size), QString::number(percent, 'f', 1));
        return entry;
    };

    const std::size_t shown = candidates.size() <= maxTreemapTiles ? candidates.size() : maxTreemapTiles - 1;
    std::vector<TreemapWidget::Entry> entries;
    entries.reserve(shown + 1);
    for (std::size_t index = 0; index < shown; ++index)
    {
        const Candidate& candidate = candidates[index];
        entries.push_back(makeEntry(candidate.name, candidate.size, candidate.directoryIndex));
    }
    std::uint64_t otherSize = 0;
    for (std::size_t index = shown; index < candidates.size(); ++index)
    {
        otherSize += candidates[index].size;
    }
    if (otherSize > 0)
    {
        entries.push_back(makeEntry(tr("Other"), otherSize, -1));
    }

    m_treemap->setEntries(std::move(entries));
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
