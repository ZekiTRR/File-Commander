#include "fcui/HashDialog.h"

#include "fcwin/Hash.h"

#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QStringConverter>
#include <QTableView>
#include <QTextStream>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <expected>
#include <utility>

namespace fc {
namespace {

using HashOutcome = std::expected<QString, win::HashError>;

constexpr int maxConcurrentJobs = 3;

QString formatFileSize(std::uint64_t bytes)
{
    constexpr std::uint64_t kilobyte = 1024;
    constexpr std::uint64_t megabyte = kilobyte * 1024;
    constexpr std::uint64_t gigabyte = megabyte * 1024;

    if (bytes >= gigabyte)
    {
        const double value = static_cast<double>(bytes) / static_cast<double>(gigabyte);
        return HashTableModel::tr("%1 GB").arg(QString::number(value, 'f', 2));
    }
    if (bytes >= megabyte)
    {
        const double value = static_cast<double>(bytes) / static_cast<double>(megabyte);
        return HashTableModel::tr("%1 MB").arg(QString::number(value, 'f', 1));
    }
    if (bytes >= kilobyte)
    {
        const double value = static_cast<double>(bytes) / static_cast<double>(kilobyte);
        return HashTableModel::tr("%1 KB").arg(QString::number(value, 'f', 1));
    }
    return HashTableModel::tr("%1 B").arg(QString::number(bytes));
}

QString statusText(HashTableModel::Status status)
{
    switch (status)
    {
    case HashTableModel::Status::Queued:
        return HashTableModel::tr("Queued");
    case HashTableModel::Status::Hashing:
        return HashTableModel::tr("Hashing");
    case HashTableModel::Status::Done:
        return HashTableModel::tr("Done");
    case HashTableModel::Status::Failed:
        return HashTableModel::tr("Failed");
    }
    return {};
}

} // namespace

HashTableModel::HashTableModel(QObject* parent)
    : QAbstractTableModel(parent)
{
}

int HashTableModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
}

int HashTableModel::columnCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : ColumnCount;
}

QVariant HashTableModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= static_cast<int>(m_rows.size()))
    {
        return {};
    }
    const Row& entry = m_rows[static_cast<std::size_t>(index.row())];

    if (role == Qt::DisplayRole)
    {
        switch (index.column())
        {
        case NameColumn:
            return entry.name;
        case SizeColumn:
            return formatFileSize(entry.size);
        case StatusColumn:
            return statusText(entry.status);
        case HashColumn:
            if (entry.status == Status::Done)
            {
                return entry.hash;
            }
            if (entry.status == Status::Failed)
            {
                return entry.error;
            }
            return {};
        default:
            return {};
        }
    }
    if (role == Qt::ToolTipRole)
    {
        if (index.column() == NameColumn)
        {
            return entry.path;
        }
        if (index.column() == StatusColumn && entry.status == Status::Failed)
        {
            return entry.error;
        }
        if (index.column() == HashColumn && entry.status == Status::Done)
        {
            return entry.hash;
        }
    }
    if (role == Qt::TextAlignmentRole && index.column() == SizeColumn)
    {
        return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
    }
    return {};
}

QVariant HashTableModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
    {
        return QAbstractTableModel::headerData(section, orientation, role);
    }
    switch (section)
    {
    case NameColumn:
        return tr("Name");
    case SizeColumn:
        return tr("Size");
    case StatusColumn:
        return tr("Status");
    case HashColumn:
        return tr("Hash");
    default:
        return {};
    }
}

void HashTableModel::setPaths(const QStringList& paths)
{
    beginResetModel();
    m_rows.clear();
    m_rows.reserve(static_cast<std::size_t>(paths.size()));
    for (const QString& path : paths)
    {
        const QFileInfo info(path);
        Row entry;
        entry.path = QDir::cleanPath(path);
        entry.name = info.fileName().isEmpty() ? entry.path : info.fileName();
        entry.size = info.exists() && info.size() > 0 ? static_cast<std::uint64_t>(info.size()) : 0;
        m_rows.push_back(std::move(entry));
    }
    endResetModel();
}

void HashTableModel::resetStatuses()
{
    if (m_rows.empty())
    {
        return;
    }
    for (Row& entry : m_rows)
    {
        entry.status = Status::Queued;
        entry.hash.clear();
        entry.error.clear();
    }
    emit dataChanged(index(0, 0), index(static_cast<int>(m_rows.size()) - 1, ColumnCount - 1));
}

void HashTableModel::cancelPending()
{
    for (qsizetype i = 0; i < static_cast<qsizetype>(m_rows.size()); ++i)
    {
        Row& entry = m_rows[static_cast<std::size_t>(i)];
        if (entry.status != Status::Queued && entry.status != Status::Hashing)
        {
            continue;
        }
        entry.status = Status::Failed;
        entry.hash.clear();
        entry.error = tr("Cancelled");
        const QModelIndex changed = index(static_cast<int>(i), 0);
        emit dataChanged(changed, index(static_cast<int>(i), ColumnCount - 1));
    }
}

qsizetype HashTableModel::count() const
{
    return static_cast<qsizetype>(m_rows.size());
}

const HashTableModel::Row& HashTableModel::row(qsizetype index) const
{
    Q_ASSERT(index >= 0 && index < static_cast<qsizetype>(m_rows.size()));
    return m_rows[static_cast<std::size_t>(index)];
}

void HashTableModel::setStatus(qsizetype index, Status status, const QString& hash, const QString& error)
{
    if (index < 0 || index >= static_cast<qsizetype>(m_rows.size()))
    {
        return;
    }
    Row& entry = m_rows[static_cast<std::size_t>(index)];
    entry.status = status;
    entry.hash = hash;
    entry.error = error;
    const QModelIndex changed = this->index(static_cast<int>(index), 0);
    emit dataChanged(changed, this->index(static_cast<int>(index), ColumnCount - 1));
}

qsizetype HashTableModel::finishedCount() const
{
    qsizetype count = 0;
    for (const Row& entry : m_rows)
    {
        if (entry.status == Status::Done || entry.status == Status::Failed)
        {
            ++count;
        }
    }
    return count;
}

qsizetype HashTableModel::doneCount() const
{
    qsizetype count = 0;
    for (const Row& entry : m_rows)
    {
        if (entry.status == Status::Done)
        {
            ++count;
        }
    }
    return count;
}

qsizetype HashTableModel::failedCount() const
{
    qsizetype count = 0;
    for (const Row& entry : m_rows)
    {
        if (entry.status == Status::Failed)
        {
            ++count;
        }
    }
    return count;
}

HashDialog::HashDialog(const QStringList& paths, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Checksums"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(900, 520);

    m_model = new HashTableModel(this);
    m_model->setPaths(paths);

    auto* algorithmLabel = new QLabel(tr("&Algorithm:"), this);
    m_algorithmCombo = new QComboBox(this);
    m_algorithmCombo->addItems({QStringLiteral("MD5"),
                                QStringLiteral("SHA1"),
                                QStringLiteral("SHA256"),
                                QStringLiteral("SHA512")});
    m_algorithmCombo->setCurrentIndex(m_algorithmCombo->findText(QStringLiteral("SHA256")));
    algorithmLabel->setBuddy(m_algorithmCombo);

    m_table = new QTableView(this);
    m_table->setModel(m_model);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    m_table->setWordWrap(false);
    m_table->verticalHeader()->setVisible(false);
    m_table->horizontalHeader()->setSectionResizeMode(HashTableModel::NameColumn, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(HashTableModel::SizeColumn,
                                                      QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(HashTableModel::StatusColumn,
                                                      QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(HashTableModel::HashColumn,
                                                      QHeaderView::ResizeToContents);

    m_progress = new QProgressBar(this);
    m_progress->setFormat(tr("%v of %m file(s)"));

    m_statusLabel = new QLabel(this);

    m_copyButton = new QPushButton(tr("&Copy Hashes"), this);
    m_saveButton = new QPushButton(tr("&Save Checksum..."), this);
    m_closeButton = new QPushButton(tr("Close"), this);
    m_closeButton->setDefault(true);

    auto* algorithmLayout = new QHBoxLayout;
    algorithmLayout->addWidget(algorithmLabel);
    algorithmLayout->addWidget(m_algorithmCombo);
    algorithmLayout->addStretch();

    auto* buttonLayout = new QHBoxLayout;
    buttonLayout->addWidget(m_copyButton);
    buttonLayout->addWidget(m_saveButton);
    buttonLayout->addStretch();
    buttonLayout->addWidget(m_closeButton);

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->addLayout(algorithmLayout);
    mainLayout->addWidget(m_table, 1);
    mainLayout->addWidget(m_progress);
    mainLayout->addWidget(m_statusLabel);
    mainLayout->addLayout(buttonLayout);

    connect(m_algorithmCombo, &QComboBox::currentTextChanged, this, [this] { startRound(); });
    connect(m_copyButton, &QPushButton::clicked, this, &HashDialog::copyHashes);
    connect(m_saveButton, &QPushButton::clicked, this, &HashDialog::saveChecksums);
    connect(m_closeButton, &QPushButton::clicked, this, [this] {
        const bool running = !m_cancelled && (m_activeJobs > 0 || m_nextRow < m_model->count());
        if (running)
        {
            cancelHashing();
        }
        else
        {
            reject();
        }
    });

    startRound();
}

HashDialog::~HashDialog()
{
    // Running jobs hold no pointer to this dialog; their finished handlers are
    // children of it and die with it.
    m_cancelled = true;
    ++m_generation;
}

void HashDialog::done(int result)
{
    cancelHashing();
    QDialog::done(result);
}

void HashDialog::startRound()
{
    ++m_generation;
    m_algorithm = m_algorithmCombo->currentText();
    m_nextRow = 0;
    m_activeJobs = 0;
    m_cancelled = false;

    m_model->resetStatuses();
    const qsizetype total = m_model->count();
    m_progress->setRange(0, static_cast<int>(total));
    m_progress->setValue(0);
    m_progress->setVisible(total > 0);

    updateStatus();
    scheduleJobs();
    updateControls();
}

void HashDialog::scheduleJobs()
{
    if (m_cancelled)
    {
        return;
    }
    while (m_activeJobs < maxConcurrentJobs && m_nextRow < m_model->count())
    {
        const qsizetype row = m_nextRow;
        ++m_nextRow;
        m_model->setStatus(row, HashTableModel::Status::Hashing);
        launchJob(row, m_generation, m_algorithm);
        ++m_activeJobs;
    }
}

void HashDialog::launchJob(qsizetype row, quint64 generation, const QString& algorithm)
{
    const QString path = m_model->row(row).path;
    auto* watcher = new QFutureWatcher<HashOutcome>(this); // NOLINT: Qt-parented object
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, row, generation] {
        const HashOutcome outcome = watcher->result();
        watcher->deleteLater();
        if (generation != m_generation)
        {
            return; // Result of a cancelled or superseded round.
        }
        --m_activeJobs;
        if (outcome)
        {
            m_model->setStatus(row, HashTableModel::Status::Done, *outcome);
        }
        else
        {
            m_model->setStatus(row, HashTableModel::Status::Failed, {}, outcome.error().message);
        }
        m_progress->setValue(static_cast<int>(m_model->finishedCount()));
        updateStatus();
        scheduleJobs();
        updateControls();
    });
    watcher->setFuture(QtConcurrent::run([path, algorithm] { return win::hashFile(path, algorithm); }));
}

void HashDialog::cancelHashing()
{
    if (m_cancelled)
    {
        return;
    }
    m_cancelled = true;
    ++m_generation;
    m_activeJobs = 0;
    m_model->cancelPending();
    m_progress->setValue(static_cast<int>(m_model->finishedCount()));
    updateStatus();
    updateControls();
}

void HashDialog::updateControls()
{
    m_copyButton->setEnabled(m_model->doneCount() > 0);
    m_saveButton->setEnabled(m_model->doneCount() > 0);

    const bool running = !m_cancelled && (m_activeJobs > 0 || m_nextRow < m_model->count());
    m_closeButton->setText(running ? tr("Cancel") : tr("Close"));
}

void HashDialog::updateStatus()
{
    const qsizetype total = m_model->count();
    const qsizetype finished = m_model->finishedCount();
    const qsizetype failed = m_model->failedCount();

    if (total == 0)
    {
        m_statusLabel->setText(tr("No files to hash."));
    }
    else if (m_cancelled && finished < total)
    {
        m_statusLabel->setText(tr("Cancelled after %1 of %2 file(s).").arg(finished).arg(total));
    }
    else if (finished < total)
    {
        m_statusLabel->setText(tr("Hashing %1 of %2 file(s)...").arg(finished).arg(total));
    }
    else if (failed > 0)
    {
        m_statusLabel->setText(tr("Finished: %1 succeeded, %2 failed.").arg(total - failed).arg(failed));
    }
    else
    {
        m_statusLabel->setText(tr("All %1 file(s) hashed.").arg(total));
    }
}

QString HashDialog::checksumText() const
{
    QString text;
    for (qsizetype i = 0; i < m_model->count(); ++i)
    {
        const HashTableModel::Row& entry = m_model->row(i);
        if (entry.status != HashTableModel::Status::Done)
        {
            continue;
        }
        text += entry.hash + QStringLiteral(" *") + entry.name + u'\n';
    }
    return text;
}

void HashDialog::copyHashes()
{
    const QString text = checksumText();
    if (text.isEmpty())
    {
        return;
    }
    QGuiApplication::clipboard()->setText(text);
    m_statusLabel->setText(tr("Checksums copied to the clipboard."));
}

void HashDialog::saveChecksums()
{
    const QString extension = m_algorithm.toLower();
    QString directory;
    if (m_model->count() > 0)
    {
        directory = QFileInfo(m_model->row(0).path).absolutePath();
    }
    const QString suggested = QDir(directory).filePath(QStringLiteral("checksums.") + extension);
    const QString filter = tr("%1 checksums (*.%2);;All files (*)").arg(m_algorithm, extension);
    const QString fileName = QFileDialog::getSaveFileName(this, tr("Save Checksum"), suggested, filter);
    if (fileName.isEmpty())
    {
        return;
    }

    QSaveFile file(fileName);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
    {
        QMessageBox::warning(this,
                             tr("Save Checksum"),
                             tr("Could not open %1 for writing:\n%2").arg(fileName, file.errorString()));
        return;
    }
    QTextStream stream(&file);
    stream.setEncoding(QStringConverter::Utf8);
    stream << checksumText();
    if (!file.commit())
    {
        QMessageBox::warning(this,
                             tr("Save Checksum"),
                             tr("Could not save %1:\n%2").arg(fileName, file.errorString()));
        return;
    }
    m_statusLabel->setText(tr("Checksums saved to %1.").arg(QDir::toNativeSeparators(fileName)));
}

} // namespace fc
