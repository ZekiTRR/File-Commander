#include "fcui/FindDialog.h"

#include "fccore/PathUtils.h"
#include "fccore/TimeUtils.h"
#include "fcsearch/SearchEngine.h"
#include "fcsearch/SearchQuery.h"

#include <QAbstractTableModel>
#include <QCheckBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QTableView>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <limits>
#include <utility>
#include <vector>

namespace fc {
namespace {

QString formatSize(qint64 bytes)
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

} // namespace

// Plain table model over the matches; no widgets are ever placed in cells.
class FindDialog::ResultsModel final : public QAbstractTableModel
{
public:
    enum Column
    {
        NameColumn,
        FolderColumn,
        SizeColumn,
        ModifiedColumn,
        ColumnCount,
    };

    explicit ResultsModel(QObject* parent = nullptr)
        : QAbstractTableModel(parent)
    {
    }

    void clear()
    {
        beginResetModel();
        m_rows.clear();
        endResetModel();
    }

    void addMatch(const QString& path, qint64 size, qint64 modifiedTicks)
    {
        Row row;
        row.path = path;
        const qsizetype slash = path.lastIndexOf(u'/');
        row.name = slash >= 0 ? path.mid(slash + 1) : path;
        row.folder = parentDirectory(path);
        row.size = size;
        row.modifiedTicks = modifiedTicks;

        const int next = static_cast<int>(m_rows.size());
        beginInsertRows(QModelIndex(), next, next);
        m_rows.push_back(std::move(row));
        endInsertRows();
    }

    [[nodiscard]] QString pathAt(int row) const
    {
        if (row < 0 || row >= static_cast<int>(m_rows.size()))
        {
            return {};
        }
        return m_rows[static_cast<std::size_t>(row)].path;
    }

    int rowCount(const QModelIndex& parent) const override
    {
        return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
    }

    int columnCount(const QModelIndex& parent) const override
    {
        return parent.isValid() ? 0 : ColumnCount;
    }

    QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= static_cast<int>(m_rows.size()))
        {
            return {};
        }
        const Row& row = m_rows[static_cast<std::size_t>(index.row())];
        switch (role)
        {
        case Qt::DisplayRole:
            switch (index.column())
            {
            case NameColumn:
                return row.name;
            case FolderColumn:
                return row.folder;
            case SizeColumn:
                return formatSize(row.size);
            case ModifiedColumn:
                return fileTimeToDateTime(row.modifiedTicks).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
            default:
                return {};
            }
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

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        {
            return QAbstractTableModel::headerData(section, orientation, role);
        }
        switch (section)
        {
        case NameColumn:
            return FindDialog::tr("Name");
        case FolderColumn:
            return FindDialog::tr("Folder");
        case SizeColumn:
            return FindDialog::tr("Size");
        case ModifiedColumn:
            return FindDialog::tr("Modified");
        default:
            return {};
        }
    }

private:
    struct Row
    {
        QString path;
        QString name;
        QString folder;
        qint64 size = 0;
        qint64 modifiedTicks = 0;
    };

    std::vector<Row> m_rows;
};

FindDialog::FindDialog(const QString& initialDirectory, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Find files"));

    m_directoryEdit = new QLineEdit(initialDirectory, this);
    auto* browseButton = new QPushButton(tr("Browse..."), this);
    auto* directoryRow = new QHBoxLayout();
    directoryRow->setContentsMargins(0, 0, 0, 0);
    directoryRow->addWidget(m_directoryEdit, 1);
    directoryRow->addWidget(browseButton);

    m_maskEdit = new QLineEdit(this);
    m_maskEdit->setPlaceholderText(tr("*.txt;*.md (empty matches everything)"));
    m_regexEdit = new QLineEdit(this);
    m_regexEdit->setPlaceholderText(tr("Optional regular expression (overrides the mask)"));

    m_minSizeSpin = new QSpinBox(this);
    m_minSizeSpin->setRange(0, std::numeric_limits<int>::max());
    m_minSizeSpin->setSuffix(tr(" KB"));
    m_minSizeSpin->setSpecialValueText(tr("No limit"));
    m_maxSizeSpin = new QSpinBox(this);
    m_maxSizeSpin->setRange(0, std::numeric_limits<int>::max());
    m_maxSizeSpin->setSuffix(tr(" KB"));
    m_maxSizeSpin->setSpecialValueText(tr("No limit"));
    auto* sizeRow = new QHBoxLayout();
    sizeRow->setContentsMargins(0, 0, 0, 0);
    sizeRow->addWidget(m_minSizeSpin);
    sizeRow->addWidget(new QLabel(tr("to"), this));
    sizeRow->addWidget(m_maxSizeSpin);
    sizeRow->addStretch(1);

    m_contentEdit = new QLineEdit(this);
    m_hexCheck = new QCheckBox(tr("Hex"), this);
    m_hexCheck->setEnabled(false);
    connect(m_contentEdit, &QLineEdit::textChanged, this, [this] {
        updateFieldStates();
    });
    auto* contentRow = new QHBoxLayout();
    contentRow->setContentsMargins(0, 0, 0, 0);
    contentRow->addWidget(m_contentEdit, 1);
    contentRow->addWidget(m_hexCheck);

    m_hashEdit = new QLineEdit(this);
    m_hashEdit->setPlaceholderText(tr("abcd0123... or md5:..., sha1:..., sha256:..., sha512:..."));
    m_signatureEdit = new QLineEdit(this);
    m_signatureEdit->setPlaceholderText(tr("Magic bytes, e.g. 50 4B 03 04"));

    m_duplicatesCheck = new QCheckBox(tr("Duplicates"), this);
    m_emptyFilesCheck = new QCheckBox(tr("Empty files"), this);
    m_emptyDirsCheck = new QCheckBox(tr("Empty dirs"), this);
    m_archivesCheck = new QCheckBox(tr("Search inside archives"), this);
    auto* modeRow = new QHBoxLayout();
    modeRow->setContentsMargins(0, 0, 0, 0);
    modeRow->addWidget(m_duplicatesCheck);
    modeRow->addWidget(m_emptyFilesCheck);
    modeRow->addWidget(m_emptyDirsCheck);
    modeRow->addWidget(m_archivesCheck);
    modeRow->addStretch(1);

    m_caseCheck = new QCheckBox(tr("Case sensitive"), this);
    m_subdirectoriesCheck = new QCheckBox(tr("Include subdirectories"), this);
    m_subdirectoriesCheck->setChecked(true);
    auto* optionsRow = new QHBoxLayout();
    optionsRow->setContentsMargins(0, 0, 0, 0);
    optionsRow->addWidget(m_caseCheck);
    optionsRow->addWidget(m_subdirectoriesCheck);
    optionsRow->addStretch(1);

    auto* form = new QFormLayout();
    form->addRow(tr("Directory:"), directoryRow);
    form->addRow(tr("File mask:"), m_maskEdit);
    form->addRow(tr("Regular expression:"), m_regexEdit);
    form->addRow(tr("Size:"), sizeRow);
    form->addRow(tr("Content:"), contentRow);
    form->addRow(tr("Hash:"), m_hashEdit);
    form->addRow(tr("Signature:"), m_signatureEdit);
    form->addRow(tr("Mode:"), modeRow);
    form->addRow(optionsRow);

    m_searchButton = new QPushButton(tr("Search"), this);
    m_searchButton->setDefault(true);
    m_stopButton = new QPushButton(tr("Stop"), this);
    m_stopButton->setEnabled(false);
    auto* closeButton = new QPushButton(tr("Close"), this);
    auto* buttonRow = new QHBoxLayout();
    buttonRow->addWidget(m_searchButton);
    buttonRow->addWidget(m_stopButton);
    buttonRow->addStretch(1);
    buttonRow->addWidget(closeButton);

    m_progressLabel = new QLabel(tr("Ready"), this);
    m_progressLabel->setTextFormat(Qt::PlainText);

    m_model = new ResultsModel(this);
    m_resultsView = new QTableView(this);
    m_resultsView->setModel(m_model);
    m_resultsView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_resultsView->setSelectionMode(QAbstractItemView::SingleSelection);
    m_resultsView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_resultsView->setAlternatingRowColors(true);
    m_resultsView->setWordWrap(false);
    m_resultsView->setTextElideMode(Qt::ElideMiddle);
    m_resultsView->verticalHeader()->hide();
    auto* header = m_resultsView->horizontalHeader();
    header->setStretchLastSection(false);
    header->setSectionResizeMode(ResultsModel::NameColumn, QHeaderView::Stretch);
    header->setSectionResizeMode(ResultsModel::FolderColumn, QHeaderView::Stretch);
    header->setSectionResizeMode(ResultsModel::SizeColumn, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(ResultsModel::ModifiedColumn, QHeaderView::ResizeToContents);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addLayout(buttonRow);
    layout->addWidget(m_progressLabel);
    layout->addWidget(m_resultsView, 1);

    m_engine = new SearchEngine(this);
    connect(m_engine, &SearchEngine::matchFound, this,
            [this](const QString& path, qint64 size, qint64 modifiedTicks) {
                if (m_closing)
                {
                    return;
                }
                m_model->addMatch(path, size, modifiedTicks);
            });
    connect(m_engine, &SearchEngine::progressChanged, this,
            [this](const QString& currentDirectory, int scannedFiles, int matches) {
                if (m_closing)
                {
                    return;
                }
                m_progressLabel->setText(tr("Scanning %1 - %2 files, %3 matches")
                                             .arg(currentDirectory)
                                             .arg(scannedFiles)
                                             .arg(matches));
            });
    connect(m_engine, &SearchEngine::finished, this,
            [this](int scannedFiles, int matches, bool cancelled) {
                if (m_closing)
                {
                    return;
                }
                updateRunningState(false);
                if (cancelled)
                {
                    m_progressLabel->setText(
                        tr("Search stopped: %1 files scanned, %2 matches").arg(scannedFiles).arg(matches));
                }
                else
                {
                    m_progressLabel->setText(
                        tr("Finished: %1 files scanned, %2 matches").arg(scannedFiles).arg(matches));
                }
            });

    connect(this, &QDialog::finished, this, [this] {
        m_closing = true;
        m_engine->cancel();
    });
    connect(browseButton, &QPushButton::clicked, this, &FindDialog::browseDirectory);
    connect(m_searchButton, &QPushButton::clicked, this, &FindDialog::startSearch);
    connect(m_stopButton, &QPushButton::clicked, this, &FindDialog::stopSearch);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::reject);
    for (QCheckBox* check : {m_duplicatesCheck, m_emptyFilesCheck, m_emptyDirsCheck, m_archivesCheck})
    {
        connect(check, &QCheckBox::toggled, this, [this] {
            updateFieldStates();
        });
    }
    connect(m_resultsView, &QTableView::doubleClicked, this, [this](const QModelIndex& index) {
        if (!index.isValid())
        {
            return;
        }
        const QString folder = parentDirectory(m_model->pathAt(index.row()));
        if (!folder.isEmpty())
        {
            emit navigateRequested(folder);
        }
    });

    updateFieldStates();
    resize(760, 540);
}

void FindDialog::browseDirectory()
{
    const QString directory = QFileDialog::getExistingDirectory(this, tr("Select search directory"),
                                                                m_directoryEdit->text());
    if (!directory.isEmpty())
    {
        m_directoryEdit->setText(QDir::toNativeSeparators(directory));
    }
}

void FindDialog::startSearch()
{
    const SearchQuery query = buildQuery();
    if (query.rootPath.isEmpty())
    {
        QMessageBox::warning(this, tr("Find files"), tr("Select a directory to search."));
        return;
    }
    if (!query.nameRegex.isEmpty())
    {
        const QRegularExpression expression(query.nameRegex);
        if (!expression.isValid())
        {
            QMessageBox::warning(this, tr("Find files"),
                                 tr("The regular expression is not valid: %1").arg(expression.errorString()));
            return;
        }
    }

    m_model->clear();
    m_progressLabel->setText(tr("Searching..."));
    updateRunningState(true);
    m_engine->start(query);
}

void FindDialog::stopSearch()
{
    m_stopButton->setEnabled(false);
    m_progressLabel->setText(tr("Stopping..."));
    m_engine->cancel();
}

void FindDialog::updateRunningState(bool running)
{
    m_searchButton->setEnabled(!running);
    m_stopButton->setEnabled(running);
}

void FindDialog::updateFieldStates()
{
    const bool duplicates = m_duplicatesCheck->isChecked();
    const bool emptyFiles = m_emptyFilesCheck->isChecked();
    const bool emptyDirs = m_emptyDirsCheck->isChecked();
    const bool modeActive = duplicates || emptyFiles || emptyDirs;

    // Content, hash and signature checks do not combine with the special
    // modes; duplicates mode computes its own hashes.
    m_contentEdit->setEnabled(!modeActive);
    m_hexCheck->setEnabled(!modeActive && !m_contentEdit->text().isEmpty());
    m_hashEdit->setEnabled(!modeActive);
    m_signatureEdit->setEnabled(!modeActive);
    m_archivesCheck->setEnabled(!duplicates && !emptyDirs);

    // Empty-directory searches ignore names and sizes unless files are wanted
    // as well.
    const bool namesRelevant = !emptyDirs || emptyFiles || duplicates;
    m_maskEdit->setEnabled(namesRelevant);
    m_regexEdit->setEnabled(namesRelevant);
    m_minSizeSpin->setEnabled(namesRelevant);
    m_maxSizeSpin->setEnabled(namesRelevant);
}

SearchQuery FindDialog::buildQuery() const
{
    SearchQuery query;
    const QString directoryText = m_directoryEdit->text().trimmed();
    if (!directoryText.isEmpty())
    {
        query.rootPath = QDir::cleanPath(QDir::fromNativeSeparators(directoryText));
    }
    query.nameMask = m_maskEdit->text().trimmed();
    query.nameRegex = m_regexEdit->text().trimmed();
    query.minSize = static_cast<std::uint64_t>(m_minSizeSpin->value()) * 1024;
    query.maxSize = m_maxSizeSpin->value() == 0 ? 0 : static_cast<std::uint64_t>(m_maxSizeSpin->value()) * 1024;
    query.caseSensitive = m_caseCheck->isChecked();
    query.includeSubdirectories = m_subdirectoriesCheck->isChecked();
    query.findDuplicates = m_duplicatesCheck->isChecked();
    query.emptyFilesOnly = m_emptyFilesCheck->isChecked();
    query.emptyDirectoriesOnly = m_emptyDirsCheck->isChecked();
    query.searchInsideArchives = m_archivesCheck->isChecked();

    // Disabled fields keep their text; ignore it while a mode owns the search.
    const bool modeActive = query.findDuplicates || query.emptyFilesOnly || query.emptyDirectoriesOnly;
    if (!modeActive)
    {
        query.contentText = m_contentEdit->text();
        query.contentIsHex = m_hexCheck->isChecked();
        query.expectedHash = m_hashEdit->text().trimmed();
        query.signatureHex = m_signatureEdit->text().trimmed();
    }
    return query;
}

} // namespace fc
