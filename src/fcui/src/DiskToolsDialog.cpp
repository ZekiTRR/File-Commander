#include "fcui/DiskToolsDialog.h"

#include "fccore/PathUtils.h"
#include "fccore/TimeUtils.h"
#include "fcwin/DirectoryReader.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <QAbstractTableModel>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHash>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSet>
#include <QSpinBox>
#include <QStorageInfo>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <mutex>
#include <utility>
#include <vector>

#include <windows.h>

namespace fc {

// One regular file found by the shared scan; both scan tabs derive from this
// list, so filter changes re-apply locally instead of rescanning the disk.
struct ScannedFile
{
    QString path;
    std::uint64_t size = 0;
    std::int64_t modifiedTicks = 0;
};

struct FileTypeRow
{
    QString extension; // ".txt", or the translated "(no extension)" placeholder
    std::uint64_t count = 0;
    std::uint64_t totalSize = 0;
};

namespace {

// FILE_ATTRIBUTE_REPARSE_POINT from windows.h. Junctions and directory
// symlinks carry it and are never descended into.
constexpr std::uint32_t reparsePointAttribute = 0x400;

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
        return DiskToolsDialog::tr("%1 B").arg(static_cast<qulonglong>(bytes));
    }
    return DiskToolsDialog::tr("%1 %2").arg(QString::number(value, 'f', 1), QLatin1String(units[unit]));
}

// QStorageInfo reports -1 for unknown quantities.
QString formatBytes(qint64 bytes)
{
    if (bytes < 0)
    {
        return DiskToolsDialog::tr("Unknown");
    }
    return formatSize(static_cast<std::uint64_t>(bytes));
}

bool isTemporaryPath(const QString& path, const QString& name)
{
    const QString suffix = QFileInfo(name).suffix();
    if (suffix.compare(QStringLiteral("tmp"), Qt::CaseInsensitive) == 0
        || suffix.compare(QStringLiteral("temp"), Qt::CaseInsensitive) == 0
        || name.startsWith(QStringLiteral("~$"))
        || name.compare(QStringLiteral("Thumbs.db"), Qt::CaseInsensitive) == 0
        || name.compare(QStringLiteral("desktop.ini"), Qt::CaseInsensitive) == 0)
    {
        return true;
    }
    for (const QString& segment : path.split(u'/', Qt::SkipEmptyParts))
    {
        if (segment.compare(QStringLiteral("Temp"), Qt::CaseInsensitive) == 0
            || segment.compare(QStringLiteral("Temporary"), Qt::CaseInsensitive) == 0)
        {
            return true;
        }
    }
    return false;
}

struct NativeVolumeInfo
{
    bool ok = false;
    QString label;
    QString fileSystem;
    std::uint32_t serialNumber = 0;
};

// File system type, volume label and serial number are not exposed by
// QStorageInfo; GetVolumeInformationW (kernel32, linked by default) fills in.
NativeVolumeInfo queryNativeVolumeInfo(const QString& rootPath)
{
    NativeVolumeInfo info;
    const QString nativeRoot = QDir::toNativeSeparators(rootPath);
    std::array<wchar_t, MAX_PATH> volumeName{};
    std::array<wchar_t, MAX_PATH> fileSystemName{};
    DWORD serialNumber = 0;
    if (GetVolumeInformationW(reinterpret_cast<LPCWSTR>(nativeRoot.utf16()), volumeName.data(),
                              static_cast<DWORD>(volumeName.size()), &serialNumber, nullptr, nullptr,
                              fileSystemName.data(), static_cast<DWORD>(fileSystemName.size()))
        == FALSE)
    {
        return info;
    }
    info.ok = true;
    info.label = QString::fromWCharArray(volumeName.data());
    info.fileSystem = QString::fromWCharArray(fileSystemName.data());
    info.serialNumber = serialNumber;
    return info;
}

} // namespace

// Plain table model over the filtered old/temporary files; no cell widgets.
class DiskToolsDialog::OldFilesModel final : public QAbstractTableModel
{
public:
    enum Column
    {
        PathColumn = 0,
        SizeColumn,
        ModifiedColumn,
        ColumnCount,
    };

    explicit OldFilesModel(QObject* parent = nullptr)
        : QAbstractTableModel(parent)
    {
    }

    void setRows(std::vector<ScannedFile> rows)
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
        if (row < 0 || row >= static_cast<int>(m_rows.size()))
        {
            return {};
        }
        return m_rows[static_cast<std::size_t>(row)].path;
    }

    [[nodiscard]] std::uint64_t sizeAt(int row) const
    {
        if (row < 0 || row >= static_cast<int>(m_rows.size()))
        {
            return 0;
        }
        return m_rows[static_cast<std::size_t>(row)].size;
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
        const ScannedFile& file = m_rows[static_cast<std::size_t>(index.row())];
        if (role == Qt::DisplayRole)
        {
            switch (index.column())
            {
            case PathColumn:
                return QDir::toNativeSeparators(file.path);
            case SizeColumn:
                return formatSize(file.size);
            case ModifiedColumn:
                return fileTimeToDateTime(file.modifiedTicks).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
            default:
                return {};
            }
        }
        if (role == Qt::ToolTipRole)
        {
            return QDir::toNativeSeparators(file.path);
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
        case PathColumn:
            return DiskToolsDialog::tr("Path");
        case SizeColumn:
            return DiskToolsDialog::tr("Size");
        case ModifiedColumn:
            return DiskToolsDialog::tr("Modified");
        default:
            return {};
        }
    }

private:
    std::vector<ScannedFile> m_rows;
};

// Plain table model over per-extension aggregates; no cell widgets.
class DiskToolsDialog::FileTypeModel final : public QAbstractTableModel
{
public:
    enum Column
    {
        ExtensionColumn = 0,
        CountColumn,
        TotalSizeColumn,
        AverageSizeColumn,
        ColumnCount,
    };

    explicit FileTypeModel(QObject* parent = nullptr)
        : QAbstractTableModel(parent)
    {
    }

    void setRows(std::vector<FileTypeRow> rows)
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
        const FileTypeRow& row = m_rows[static_cast<std::size_t>(index.row())];
        if (role == Qt::DisplayRole)
        {
            switch (index.column())
            {
            case ExtensionColumn:
                return row.extension;
            case CountColumn:
                return QString::number(static_cast<qulonglong>(row.count));
            case TotalSizeColumn:
                return formatSize(row.totalSize);
            case AverageSizeColumn:
                return formatSize(row.count == 0 ? 0 : row.totalSize / row.count);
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
            return DiskToolsDialog::tr("Extension");
        case CountColumn:
            return DiskToolsDialog::tr("Files");
        case TotalSizeColumn:
            return DiskToolsDialog::tr("Total size");
        case AverageSizeColumn:
            return DiskToolsDialog::tr("Average size");
        default:
            return {};
        }
    }

private:
    std::vector<FileTypeRow> m_rows;
};

// Shared between the dialog and the scan task: the worker fills the entry
// list, the UI thread polls the atomic counters and reads the entries only
// once the future has finished (the future provides the happens-before).
struct DiskToolsDialog::ScanContext
{
    QString rootPath;
    std::vector<ScannedFile> entries;

    std::atomic_bool cancelled{false};
    std::atomic<std::uint64_t> filesSeen{0};
    std::atomic<std::uint64_t> readErrors{0};

    std::mutex currentMutex;
    QString currentDirectory;
};

std::shared_ptr<DiskToolsDialog::ScanContext> DiskToolsDialog::runScan(std::shared_ptr<ScanContext> context)
{
    std::vector<QString> pending;
    pending.push_back(context->rootPath);

    while (!pending.empty())
    {
        if (context->cancelled.load(std::memory_order_relaxed))
        {
            break;
        }
        const QString directoryPath = pending.back();
        pending.pop_back();

        {
            const std::lock_guard lock(context->currentMutex);
            context->currentDirectory = directoryPath;
        }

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
                pending.push_back(joinPath(directoryPath, listing->name(entry).toString()));
            }
            else if (entry.kind == EntryKind::File)
            {
                ScannedFile file;
                file.path = joinPath(directoryPath, listing->name(entry).toString());
                file.size = entry.size;
                file.modifiedTicks = entry.times.modified;
                context->entries.push_back(std::move(file));
                context->filesSeen.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    return context;
}

DiskToolsDialog::DiskToolsDialog(const QString& initialDirectory, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Disk Tools"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(900, 620);

    // Shared root + scan controls for the first two tabs.
    m_rootEdit = new QLineEdit(initialDirectory, this);
    m_browseButton = new QPushButton(tr("Browse..."), this);
    auto* rootRow = new QHBoxLayout();
    rootRow->setContentsMargins(0, 0, 0, 0);
    rootRow->addWidget(new QLabel(tr("Directory:"), this));
    rootRow->addWidget(m_rootEdit, 1);
    rootRow->addWidget(m_browseButton);
    connect(m_browseButton, &QPushButton::clicked, this, &DiskToolsDialog::browseDirectory);

    m_scanButton = new QPushButton(tr("Scan"), this);
    m_scanButton->setDefault(true);
    m_stopButton = new QPushButton(tr("Stop"), this);
    m_stopButton->setEnabled(false);
    connect(m_scanButton, &QPushButton::clicked, this, &DiskToolsDialog::startScan);
    connect(m_stopButton, &QPushButton::clicked, this, &DiskToolsDialog::stopScan);
    auto* scanRow = new QHBoxLayout();
    scanRow->setContentsMargins(0, 0, 0, 0);
    scanRow->addWidget(m_scanButton);
    scanRow->addWidget(m_stopButton);
    scanRow->addStretch(1);

    m_progressLabel = new QLabel(tr("Ready - choose a folder and scan"), this);
    m_progressLabel->setTextFormat(Qt::PlainText);

    // Tab 1: old & temporary files.
    m_maxAgeSpin = new QSpinBox(this);
    m_maxAgeSpin->setRange(0, std::numeric_limits<int>::max());
    m_maxAgeSpin->setValue(30);
    m_maxAgeSpin->setSuffix(tr(" day(s)"));
    m_maxAgeSpin->setSpecialValueText(tr("Any age"));
    m_minSizeSpin = new QSpinBox(this);
    m_minSizeSpin->setRange(0, std::numeric_limits<int>::max());
    m_minSizeSpin->setValue(0);
    m_minSizeSpin->setSuffix(tr(" KB"));
    m_minSizeSpin->setSpecialValueText(tr("Any size"));
    m_temporaryCheck = new QCheckBox(tr("Temporary patterns"), this);
    m_temporaryCheck->setChecked(true);
    m_temporaryCheck->setToolTip(tr("Also include *.tmp, *.temp, ~$* (Office lock files), Thumbs.db, "
                                    "desktop.ini and any file under a Temp or Temporary folder, "
                                    "regardless of age."));
    auto* oldForm = new QFormLayout();
    oldForm->addRow(tr("Maximum age:"), m_maxAgeSpin);
    oldForm->addRow(tr("Minimum size:"), m_minSizeSpin);
    oldForm->addRow(m_temporaryCheck);

    m_oldSummaryLabel = new QLabel(this);
    m_oldModel = new OldFilesModel(this);
    m_oldView = new QTableView(this);
    m_oldView->setModel(m_oldModel);
    m_oldView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_oldView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_oldView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_oldView->setAlternatingRowColors(true);
    m_oldView->setWordWrap(false);
    m_oldView->setTextElideMode(Qt::ElideMiddle);
    m_oldView->verticalHeader()->hide();
    auto* oldHeader = m_oldView->horizontalHeader();
    oldHeader->setStretchLastSection(false);
    oldHeader->setSectionResizeMode(OldFilesModel::PathColumn, QHeaderView::Stretch);
    oldHeader->setSectionResizeMode(OldFilesModel::SizeColumn, QHeaderView::ResizeToContents);
    oldHeader->setSectionResizeMode(OldFilesModel::ModifiedColumn, QHeaderView::ResizeToContents);

    m_openFolderButton = new QPushButton(tr("Open Containing Folder"), this);
    m_openFolderButton->setEnabled(false);
    m_deleteButton = new QPushButton(tr("Delete Selected"), this);
    m_deleteButton->setEnabled(false);
    connect(m_openFolderButton, &QPushButton::clicked, this, [this] {
        const QModelIndexList selected = m_oldView->selectionModel()->selectedRows();
        if (!selected.isEmpty())
        {
            openContainingFolder(selected.first().row());
        }
    });
    connect(m_deleteButton, &QPushButton::clicked, this, &DiskToolsDialog::deleteSelected);
    connect(m_oldView->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this](const QItemSelection&, const QItemSelection&) {
                const bool hasSelection = !m_oldView->selectionModel()->selectedRows().isEmpty();
                m_openFolderButton->setEnabled(hasSelection);
                m_deleteButton->setEnabled(hasSelection);
            });
    connect(m_oldView, &QTableView::doubleClicked, this,
            [this](const QModelIndex& index) { openContainingFolder(index.row()); });

    auto* oldTab = new QWidget(this);
    auto* oldLayout = new QVBoxLayout(oldTab);
    oldLayout->addLayout(oldForm);
    oldLayout->addWidget(m_oldSummaryLabel);
    oldLayout->addWidget(m_oldView, 1);
    auto* oldButtonRow = new QHBoxLayout();
    oldButtonRow->setContentsMargins(0, 0, 0, 0);
    oldButtonRow->addWidget(m_openFolderButton);
    oldButtonRow->addWidget(m_deleteButton);
    oldButtonRow->addStretch(1);
    oldLayout->addLayout(oldButtonRow);

    // Filter changes re-apply to the collected entries without rescanning.
    const auto refreshIfScanned = [this] {
        if (m_hasResults && !m_scanRunning)
        {
            refreshOldResults();
        }
    };
    connect(m_maxAgeSpin, &QSpinBox::valueChanged, this, refreshIfScanned);
    connect(m_minSizeSpin, &QSpinBox::valueChanged, this, refreshIfScanned);
    connect(m_temporaryCheck, &QCheckBox::toggled, this, refreshIfScanned);

    // Tab 2: file type analysis (same scan, aggregated by extension).
    m_typeSummaryLabel = new QLabel(this);
    m_typeModel = new FileTypeModel(this);
    m_typeView = new QTableView(this);
    m_typeView->setModel(m_typeModel);
    m_typeView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_typeView->setSelectionMode(QAbstractItemView::SingleSelection);
    m_typeView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_typeView->setAlternatingRowColors(true);
    m_typeView->setWordWrap(false);
    m_typeView->verticalHeader()->hide();
    auto* typeHeader = m_typeView->horizontalHeader();
    typeHeader->setStretchLastSection(false);
    typeHeader->setSectionResizeMode(FileTypeModel::ExtensionColumn, QHeaderView::Stretch);
    typeHeader->setSectionResizeMode(FileTypeModel::CountColumn, QHeaderView::ResizeToContents);
    typeHeader->setSectionResizeMode(FileTypeModel::TotalSizeColumn, QHeaderView::ResizeToContents);
    typeHeader->setSectionResizeMode(FileTypeModel::AverageSizeColumn, QHeaderView::ResizeToContents);
    connect(m_typeView, &QTableView::doubleClicked, this, [this](const QModelIndex&) {
        const QString root = currentRootPath();
        if (!root.isEmpty())
        {
            emit openPathRequested(root);
        }
    });

    auto* typeTab = new QWidget(this);
    auto* typeLayout = new QVBoxLayout(typeTab);
    typeLayout->addWidget(m_typeSummaryLabel);
    typeLayout->addWidget(m_typeView, 1);
    typeLayout->addWidget(new QLabel(tr("Double-click a row to open the scanned folder."), this));

    // Tab 3: volume information.
    m_volumeCombo = new QComboBox(this);
    m_refreshVolumesButton = new QPushButton(tr("Refresh"), this);
    connect(m_volumeCombo, &QComboBox::currentIndexChanged, this,
            [this](int) { updateVolumeInfo(); });
    connect(m_refreshVolumesButton, &QPushButton::clicked, this, &DiskToolsDialog::refreshVolumes);
    auto* volumeRow = new QHBoxLayout();
    volumeRow->setContentsMargins(0, 0, 0, 0);
    volumeRow->addWidget(m_volumeCombo, 1);
    volumeRow->addWidget(m_refreshVolumesButton);

    const auto makeValueLabel = [this] {
        auto* label = new QLabel(this);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        label->setText(tr("Unknown"));
        return label;
    };
    m_volumeRootValue = makeValueLabel();
    m_volumeNameValue = makeValueLabel();
    m_volumeFileSystemValue = makeValueLabel();
    m_volumeSerialValue = makeValueLabel();
    m_volumeTotalValue = makeValueLabel();
    m_volumeFreeValue = makeValueLabel();
    m_volumeAvailableValue = makeValueLabel();
    m_volumeReadyValue = makeValueLabel();
    auto* volumeForm = new QFormLayout();
    volumeForm->addRow(tr("Root:"), m_volumeRootValue);
    volumeForm->addRow(tr("Display name:"), m_volumeNameValue);
    volumeForm->addRow(tr("File system:"), m_volumeFileSystemValue);
    volumeForm->addRow(tr("Serial number:"), m_volumeSerialValue);
    volumeForm->addRow(tr("Total space:"), m_volumeTotalValue);
    volumeForm->addRow(tr("Free space:"), m_volumeFreeValue);
    volumeForm->addRow(tr("Available space:"), m_volumeAvailableValue);
    volumeForm->addRow(tr("Ready:"), m_volumeReadyValue);

    auto* volumeTab = new QWidget(this);
    auto* volumeLayout = new QVBoxLayout(volumeTab);
    volumeLayout->addLayout(volumeRow);
    volumeLayout->addLayout(volumeForm);
    volumeLayout->addStretch(1);

    m_tabs = new QTabWidget(this);
    m_tabs->addTab(oldTab, tr("Old & temporary files"));
    m_tabs->addTab(typeTab, tr("File types"));
    m_tabs->addTab(volumeTab, tr("Volume info"));

    auto* closeButton = new QPushButton(tr("Close"), this);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::reject);
    auto* bottomRow = new QHBoxLayout();
    bottomRow->addStretch(1);
    bottomRow->addWidget(closeButton);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(rootRow);
    layout->addLayout(scanRow);
    layout->addWidget(m_progressLabel);
    layout->addWidget(m_tabs, 1);
    layout->addLayout(bottomRow);

    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(200);
    connect(m_pollTimer, &QTimer::timeout, this, &DiskToolsDialog::pollProgress);

    refreshVolumes();
}

DiskToolsDialog::~DiskToolsDialog()
{
    discardScan();
}

void DiskToolsDialog::done(int result)
{
    discardScan();
    QDialog::done(result);
}

QString DiskToolsDialog::currentRootPath() const
{
    const QString text = m_rootEdit->text().trimmed();
    return text.isEmpty() ? QString{} : QDir::cleanPath(QDir::fromNativeSeparators(text));
}

void DiskToolsDialog::browseDirectory()
{
    const QString directory = QFileDialog::getExistingDirectory(this, tr("Select folder to scan"),
                                                                 m_rootEdit->text());
    if (!directory.isEmpty())
    {
        m_rootEdit->setText(QDir::toNativeSeparators(directory));
    }
}

void DiskToolsDialog::startScan()
{
    if (m_scanRunning)
    {
        return;
    }
    const QString root = currentRootPath();
    if (root.isEmpty() || !QFileInfo(root).isDir())
    {
        QMessageBox::warning(this, tr("Disk Tools"), tr("Select an existing folder to scan."));
        return;
    }

    m_context = std::make_shared<ScanContext>();
    m_context->rootPath = root;

    ++m_generation;
    const std::uint64_t generation = m_generation;
    m_scanRunning = true;
    m_hasResults = false;

    m_oldModel->clear();
    m_typeModel->clear();
    m_oldSummaryLabel->clear();
    m_typeSummaryLabel->clear();
    m_progressLabel->setText(tr("Scanning %1 ...").arg(QDir::toNativeSeparators(root)));
    updateRunningState(true);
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

void DiskToolsDialog::stopScan()
{
    if (!m_scanRunning || !m_context)
    {
        return;
    }
    m_context->cancelled.store(true, std::memory_order_relaxed);
    m_stopButton->setEnabled(false);
    m_progressLabel->setText(tr("Stopping..."));
}

void DiskToolsDialog::discardScan()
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

void DiskToolsDialog::updateRunningState(bool running)
{
    m_scanButton->setEnabled(!running);
    m_stopButton->setEnabled(running);
    m_rootEdit->setEnabled(!running);
    m_browseButton->setEnabled(!running);
}

void DiskToolsDialog::pollProgress()
{
    if (!m_context)
    {
        return;
    }
    if (m_context->cancelled.load(std::memory_order_relaxed))
    {
        m_progressLabel->setText(tr("Stopping..."));
        return;
    }
    QString current;
    {
        const std::lock_guard lock(m_context->currentMutex);
        current = m_context->currentDirectory;
    }
    const QFontMetrics metrics(m_progressLabel->font());
    const int available = std::max(80, m_progressLabel->width() - 4);
    const QString shown = metrics.elidedText(QDir::toNativeSeparators(current), Qt::ElideMiddle, available);
    m_progressLabel->setText(tr("Scanning %1 - %2 files scanned")
                                 .arg(shown)
                                 .arg(static_cast<qulonglong>(
                                     m_context->filesSeen.load(std::memory_order_relaxed))));
}

void DiskToolsDialog::onScanFinished(const std::shared_ptr<ScanContext>& context)
{
    m_scanRunning = false;
    m_hasResults = true;
    m_pollTimer->stop();
    updateRunningState(false);
    m_context = context;

    const bool cancelled = context->cancelled.load(std::memory_order_relaxed);
    const std::uint64_t scanned = context->filesSeen.load(std::memory_order_relaxed);
    const std::uint64_t errors = context->readErrors.load(std::memory_order_relaxed);

    refreshOldResults();
    refreshFileTypeResults();

    if (cancelled)
    {
        m_progressLabel->setText(tr("Scan stopped: %1 files scanned").arg(static_cast<qulonglong>(scanned)));
    }
    else if (errors > 0)
    {
        m_progressLabel->setText(tr("Finished: %1 files scanned, %2 folder(s) unreadable")
                                     .arg(static_cast<qulonglong>(scanned))
                                     .arg(static_cast<qulonglong>(errors)));
    }
    else
    {
        m_progressLabel->setText(tr("Finished: %1 files scanned").arg(static_cast<qulonglong>(scanned)));
    }
}

void DiskToolsDialog::refreshOldResults()
{
    if (!m_context)
    {
        return;
    }
    const bool includeTemporary = m_temporaryCheck->isChecked();
    const int maxAgeDays = m_maxAgeSpin->value(); // 0 = any age
    const QDateTime cutoff = QDateTime::currentDateTime().addDays(-maxAgeDays);
    const std::uint64_t minSize = static_cast<std::uint64_t>(m_minSizeSpin->value()) * 1024ULL;

    std::vector<ScannedFile> rows;
    std::uint64_t totalSize = 0;
    for (const ScannedFile& entry : m_context->entries)
    {
        if (entry.size < minSize)
        {
            continue;
        }
        const QDateTime modified = fileTimeToDateTime(entry.modifiedTicks);
        const bool isOld = maxAgeDays == 0 || !modified.isValid() || modified <= cutoff;
        const qsizetype slash = entry.path.lastIndexOf(u'/');
        const QString name = slash >= 0 ? entry.path.mid(slash + 1) : entry.path;
        const bool isTemporary = includeTemporary && isTemporaryPath(entry.path, name);
        if (isOld || isTemporary)
        {
            rows.push_back(entry);
            totalSize += entry.size;
        }
    }
    // Largest first: the most reclaimable space is what matters here.
    std::sort(rows.begin(), rows.end(), [](const ScannedFile& left, const ScannedFile& right) {
        if (left.size != right.size)
        {
            return left.size > right.size;
        }
        return left.path.compare(right.path, Qt::CaseInsensitive) < 0;
    });

    m_oldModel->setRows(std::move(rows));
    m_oldSummaryLabel->setText(tr("%1 item(s), %2 total")
                                   .arg(static_cast<qulonglong>(m_oldModel->rowCount()))
                                   .arg(formatSize(totalSize)));
}

void DiskToolsDialog::refreshFileTypeResults()
{
    if (!m_context)
    {
        return;
    }
    QHash<QString, FileTypeRow> byExtension;
    for (const ScannedFile& entry : m_context->entries)
    {
        const QString suffix = QFileInfo(entry.path).suffix().toLower();
        FileTypeRow& row = byExtension[suffix];
        row.extension = suffix.isEmpty() ? tr("(no extension)") : QStringLiteral(".") + suffix;
        ++row.count;
        row.totalSize += entry.size;
    }

    std::vector<FileTypeRow> rows;
    rows.reserve(static_cast<std::size_t>(byExtension.size()));
    for (auto it = byExtension.begin(); it != byExtension.end(); ++it)
    {
        rows.push_back(it.value());
    }
    std::sort(rows.begin(), rows.end(), [](const FileTypeRow& left, const FileTypeRow& right) {
        if (left.totalSize != right.totalSize)
        {
            return left.totalSize > right.totalSize;
        }
        return left.extension.compare(right.extension, Qt::CaseInsensitive) < 0;
    });

    const std::size_t typeCount = rows.size();
    m_typeModel->setRows(std::move(rows));
    m_typeSummaryLabel->setText(tr("%1 file type(s)").arg(static_cast<qulonglong>(typeCount)));
}

void DiskToolsDialog::openContainingFolder(int row)
{
    const QString path = m_oldModel->pathAt(row);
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

void DiskToolsDialog::deleteSelected()
{
    if (!m_context)
    {
        return;
    }
    const QModelIndexList selected = m_oldView->selectionModel()->selectedRows();
    if (selected.isEmpty())
    {
        return;
    }

    QStringList paths;
    std::uint64_t totalSize = 0;
    for (const QModelIndex& index : selected)
    {
        const QString path = m_oldModel->pathAt(index.row());
        if (!path.isEmpty())
        {
            paths.append(path);
            totalSize += m_oldModel->sizeAt(index.row());
        }
    }

    if (QMessageBox::question(this, tr("Delete files"),
                              tr("Delete %1 item(s) (%2) permanently? This cannot be undone.")
                                  .arg(paths.size())
                                  .arg(formatSize(totalSize)),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
        != QMessageBox::Yes)
    {
        return;
    }

    int deleted = 0;
    int failed = 0;
    QSet<QString> deletedPaths;
    for (const QString& path : paths)
    {
        bool ok = false;
        if (!isRootPath(path)) // Never offer to wipe a volume root by mistake.
        {
            ok = QFileInfo(path).isDir() ? QDir(path).removeRecursively() : QFile::remove(path);
        }
        if (ok)
        {
            ++deleted;
            deletedPaths.insert(path);
        }
        else
        {
            ++failed;
        }
    }

    if (!deletedPaths.isEmpty())
    {
        auto& entries = m_context->entries;
        entries.erase(std::remove_if(entries.begin(), entries.end(),
                                       [&deletedPaths](const ScannedFile& entry) {
                                           return deletedPaths.contains(entry.path);
                                       }),
                      entries.end());
        refreshOldResults();
        refreshFileTypeResults();
    }

    m_progressLabel->setText(tr("Deleted %1 item(s)").arg(deleted));
    if (failed > 0)
    {
        QMessageBox::warning(this, tr("Delete files"),
                             tr("%1 item(s) could not be deleted.").arg(failed));
    }
}

void DiskToolsDialog::refreshVolumes()
{
    const QString previousRoot = m_volumeCombo->currentData().toString();
    const QSignalBlocker blocker(m_volumeCombo);
    m_volumeCombo->clear();

    QList<QStorageInfo> volumes = QStorageInfo::mountedVolumes();
    std::sort(volumes.begin(), volumes.end(), [](const QStorageInfo& left, const QStorageInfo& right) {
        return left.rootPath().compare(right.rootPath(), Qt::CaseInsensitive) < 0;
    });

    int selected = -1;
    for (const QStorageInfo& storage : volumes)
    {
        const QString root = QDir::fromNativeSeparators(storage.rootPath());
        if (root.isEmpty())
        {
            continue;
        }
        const QString name = storage.displayName().isEmpty()
                                 ? QDir::toNativeSeparators(root)
                                 : tr("%1 (%2)").arg(storage.displayName(), QDir::toNativeSeparators(root));
        if (root == previousRoot)
        {
            selected = m_volumeCombo->count();
        }
        m_volumeCombo->addItem(name, root);
    }
    if (m_volumeCombo->count() == 0)
    {
        m_volumeCombo->addItem(tr("(no volumes found)"), QString{});
    }
    else if (selected >= 0)
    {
        m_volumeCombo->setCurrentIndex(selected);
    }
    else
    {
        m_volumeCombo->setCurrentIndex(0);
    }
    updateVolumeInfo();
}

void DiskToolsDialog::updateVolumeInfo()
{
    const QString unknown = tr("Unknown");
    const QString root = m_volumeCombo->currentData().toString();
    if (root.isEmpty())
    {
        m_volumeRootValue->setText(unknown);
        m_volumeNameValue->setText(unknown);
        m_volumeFileSystemValue->setText(unknown);
        m_volumeSerialValue->setText(unknown);
        m_volumeTotalValue->setText(unknown);
        m_volumeFreeValue->setText(unknown);
        m_volumeAvailableValue->setText(unknown);
        m_volumeReadyValue->setText(unknown);
        return;
    }

    // Rebuilt from the root so the figures are fresh, not a stale snapshot.
    const QStorageInfo storage(root);
    const NativeVolumeInfo nativeInfo = queryNativeVolumeInfo(root);
    const QString nativeRoot = QDir::toNativeSeparators(root);

    QString displayName = storage.displayName();
    if (displayName.isEmpty())
    {
        displayName = nativeInfo.label;
    }
    if (displayName.isEmpty())
    {
        displayName = nativeRoot;
    }

    m_volumeRootValue->setText(nativeRoot);
    m_volumeNameValue->setText(displayName);
    m_volumeFileSystemValue->setText(
        nativeInfo.ok && !nativeInfo.fileSystem.isEmpty() ? nativeInfo.fileSystem : unknown);
    m_volumeSerialValue->setText(nativeInfo.ok
                                     ? QStringLiteral("0x%1")
                                           .arg(QString::number(nativeInfo.serialNumber, 16).toUpper(), 8, u'0')
                                     : unknown);
    m_volumeTotalValue->setText(formatBytes(storage.bytesTotal()));
    m_volumeFreeValue->setText(formatBytes(storage.bytesFree()));
    m_volumeAvailableValue->setText(formatBytes(storage.bytesAvailable()));
    m_volumeReadyValue->setText(!storage.isValid() ? unknown
                                                   : (storage.isReady() ? tr("Ready") : tr("Not ready")));
}

} // namespace fc
