#include "fcui/MultiRenameDialog.h"

#include "fccore/NameUtils.h"

#include <QBrush>
#include <QCheckBox>
#include <QComboBox>
#include <QDate>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHash>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace fc {
namespace {

// Renames are executed in small chunks from a zero-interval QTimer: between
// chunks the event loop runs, so the window keeps repainting, the progress bar
// updates and the Stop button stays usable. A worker thread would be overkill
// for metadata-only renames, which are fast even for hundreds of files.
constexpr int chunkSize = 16;
constexpr int previewDelayMs = 100;
constexpr int maxReportedFailures = 10;

// Indices match the order of the entries in the case combo box.
enum CaseTransform : int
{
    CaseUnchanged = 0,
    CaseLower,
    CaseUpper,
    CaseTitle
};

// Splits "name.ext" at the last dot, mirroring fccore::extensionOf (dotfiles
// such as ".gitignore" count as having no extension). The suffix keeps its dot.
void splitExtension(const QString& name, QString& stem, QString& suffix)
{
    const QStringView extension = extensionOf(name);
    if (extension.isEmpty())
    {
        stem = name;
        suffix.clear();
        return;
    }
    const qsizetype dot = name.size() - extension.size() - 1;
    stem = name.left(dot);
    suffix = name.mid(dot);
}

QString toTitleCase(const QString& text)
{
    QString result = text.toLower();
    bool wordStart = true;
    for (QChar& ch : result)
    {
        if (ch.isLetterOrNumber())
        {
            if (wordStart)
            {
                ch = ch.toUpper();
            }
            wordStart = false;
        }
        else
        {
            wordStart = true;
        }
    }
    return result;
}

QString formatCounter(qint64 value, int padding)
{
    const bool negative = value < 0;
    QString digits = QString::number(negative ? -value : value);
    if (padding > 0)
    {
        digits = digits.rightJustified(padding, u'0');
    }
    return negative ? u'-' + digits : digits;
}

// Expands $1..$9 (and $0 for the whole match) plus the \\ and \$ escapes.
QString expandReplacement(const QString& replacement, const QRegularExpressionMatch& match)
{
    QString result;
    result.reserve(replacement.size());
    for (qsizetype i = 0; i < replacement.size(); ++i)
    {
        const QChar ch = replacement.at(i);
        if (ch == u'$' && i + 1 < replacement.size() && replacement.at(i + 1).isDigit())
        {
            result += match.captured(replacement.at(i + 1).digitValue());
            ++i;
        }
        else if (ch == u'\\' && i + 1 < replacement.size()
                 && (replacement.at(i + 1) == u'$' || replacement.at(i + 1) == u'\\'))
        {
            result += replacement.at(i + 1);
            ++i;
        }
        else
        {
            result += ch;
        }
    }
    return result;
}

std::expected<void, QString> renameFile(const QString& from, const QString& to)
{
    QFile file(from);
    if (file.rename(to))
    {
        return {};
    }
    return std::unexpected(file.errorString());
}

} // namespace

MultiRenameModel::MultiRenameModel(QObject* parent)
    : QAbstractTableModel(parent)
{
}

void MultiRenameModel::setRows(QList<MultiRenamePreviewRow> rows)
{
    beginResetModel();
    m_rows = std::move(rows);
    m_hasConflicts = std::any_of(m_rows.cbegin(), m_rows.cend(),
                                [](const MultiRenamePreviewRow& row) { return !row.conflict.isEmpty(); });
    m_hasChanges =
        std::any_of(m_rows.cbegin(), m_rows.cend(), [](const MultiRenamePreviewRow& row) { return row.changed; });
    endResetModel();
}

const MultiRenamePreviewRow& MultiRenameModel::rowAt(int row) const
{
    return m_rows.at(row);
}

bool MultiRenameModel::hasConflicts() const noexcept
{
    return m_hasConflicts;
}

bool MultiRenameModel::hasChanges() const noexcept
{
    return m_hasChanges;
}

int MultiRenameModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
}

int MultiRenameModel::columnCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : ColumnCount;
}

QVariant MultiRenameModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= static_cast<int>(m_rows.size()))
    {
        return {};
    }
    const MultiRenamePreviewRow& row = m_rows.at(index.row());
    switch (role)
    {
    case Qt::DisplayRole:
        return index.column() == OldNameColumn ? row.oldName : row.newName;
    case Qt::ForegroundRole:
        if (!row.conflict.isEmpty())
        {
            return QBrush(Qt::red);
        }
        return {};
    case Qt::ToolTipRole:
        if (!row.conflict.isEmpty())
        {
            return row.conflict;
        }
        if (index.column() == NewNameColumn && row.changed)
        {
            return QDir::toNativeSeparators(row.targetPath);
        }
        return {};
    case Qt::TextAlignmentRole:
        return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
    default:
        return {};
    }
}

QVariant MultiRenameModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
    {
        return QAbstractTableModel::headerData(section, orientation, role);
    }
    switch (section)
    {
    case OldNameColumn:
        return tr("Old Name");
    case NewNameColumn:
        return tr("New Name");
    default:
        return {};
    }
}

MultiRenameDialog::MultiRenameDialog(const QStringList& paths, QWidget* parent)
    : QDialog(parent)
{
    m_entries.reserve(paths.size());
    for (const QString& path : paths)
    {
        Entry entry;
        entry.path = path;
        entry.name = QFileInfo(path).fileName();
        m_entries.append(std::move(entry));
    }
    buildUi();
    refreshPreview();
    resize(780, 560);
}

void MultiRenameDialog::buildUi()
{
    setWindowTitle(tr("Multi Rename"));

    // Widgets created with `new` are owned by the Qt parent-child tree.
    m_templateEdit = new QLineEdit(this); // NOLINT(cppcoreguidelines-owning-memory)
    m_templateEdit->setText(QStringLiteral("%n"));
    m_templateEdit->setPlaceholderText(QStringLiteral("%n_%c.%e"));
    m_templateEdit->setToolTip(tr("%n: base name, %e: extension, %c: counter, %d: date, %p: parent folder"));

    m_searchEdit = new QLineEdit(this);
    m_replaceEdit = new QLineEdit(this);
    m_regexCheck = new QCheckBox(tr("Regular expression"), this);

    m_caseCombo = new QComboBox(this);
    m_caseCombo->addItem(tr("Unchanged"));
    m_caseCombo->addItem(tr("lowercase"));
    m_caseCombo->addItem(tr("UPPERCASE"));
    m_caseCombo->addItem(tr("Title Case"));

    m_counterStart = new QSpinBox(this);
    m_counterStart->setRange(-999999, 999999);
    m_counterStart->setValue(1);
    m_counterStep = new QSpinBox(this);
    m_counterStep->setRange(-1000, 1000);
    m_counterStep->setValue(1);
    m_counterPadding = new QSpinBox(this);
    m_counterPadding->setRange(0, 12);
    m_counterPadding->setValue(1);

    auto* optionsRow = new QHBoxLayout();
    optionsRow->addWidget(new QLabel(tr("Case:"), this));
    optionsRow->addWidget(m_caseCombo);
    optionsRow->addSpacing(12);
    optionsRow->addWidget(new QLabel(tr("Counter start:"), this));
    optionsRow->addWidget(m_counterStart);
    optionsRow->addWidget(new QLabel(tr("Step:"), this));
    optionsRow->addWidget(m_counterStep);
    optionsRow->addWidget(new QLabel(tr("Padding:"), this));
    optionsRow->addWidget(m_counterPadding);
    optionsRow->addStretch(1);

    auto* searchRow = new QHBoxLayout();
    searchRow->addWidget(m_searchEdit, 1);
    searchRow->addWidget(new QLabel(tr("Replace with:"), this));
    searchRow->addWidget(m_replaceEdit, 1);
    searchRow->addWidget(m_regexCheck);

    auto* form = new QFormLayout();
    form->addRow(tr("Name template:"), m_templateEdit);
    form->addRow(tr("Search:"), searchRow);
    form->addRow(tr("Options:"), optionsRow);

    m_model = new MultiRenameModel(this);
    m_table = new QTableView(this);
    m_table->setModel(m_model);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    m_table->verticalHeader()->hide();
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setWordWrap(true);

    m_progress = new QProgressBar(this);
    m_progress->setVisible(false);

    m_buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    m_undoButton = m_buttons->addButton(tr("Undo"), QDialogButtonBox::ActionRole);
    m_undoButton->setEnabled(false);

    m_previewTimer = new QTimer(this);
    m_previewTimer->setSingleShot(true);
    m_previewTimer->setInterval(previewDelayMs);
    m_chunkTimer = new QTimer(this);
    m_chunkTimer->setInterval(0);

    connect(m_previewTimer, &QTimer::timeout, this, &MultiRenameDialog::refreshPreview);
    connect(m_chunkTimer, &QTimer::timeout, this, &MultiRenameDialog::processChunk);
    connect(m_buttons, &QDialogButtonBox::accepted, this, &MultiRenameDialog::applyRenames);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &MultiRenameDialog::reject);
    connect(m_undoButton, &QPushButton::clicked, this, &MultiRenameDialog::undoRenames);

    connect(m_templateEdit, &QLineEdit::textChanged, this, &MultiRenameDialog::schedulePreview);
    connect(m_searchEdit, &QLineEdit::textChanged, this, &MultiRenameDialog::schedulePreview);
    connect(m_replaceEdit, &QLineEdit::textChanged, this, &MultiRenameDialog::schedulePreview);
    connect(m_regexCheck, &QCheckBox::toggled, this, &MultiRenameDialog::schedulePreview);
    connect(m_caseCombo, &QComboBox::currentIndexChanged, this, &MultiRenameDialog::schedulePreview);
    connect(m_counterStart, &QSpinBox::valueChanged, this, &MultiRenameDialog::schedulePreview);
    connect(m_counterStep, &QSpinBox::valueChanged, this, &MultiRenameDialog::schedulePreview);
    connect(m_counterPadding, &QSpinBox::valueChanged, this, &MultiRenameDialog::schedulePreview);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(m_table, 1);
    layout->addWidget(m_statusLabel);
    layout->addWidget(m_progress);
    layout->addWidget(m_buttons);
}

void MultiRenameDialog::schedulePreview()
{
    m_previewTimer->start();
}

void MultiRenameDialog::refreshPreview()
{
    if (m_busy)
    {
        return;
    }

    const QString search = m_searchEdit->text();
    const bool useRegex = m_regexCheck->isChecked() && !search.isEmpty();
    QRegularExpression regex;
    QString globalProblem;
    if (useRegex)
    {
        regex.setPattern(search);
        if (!regex.isValid())
        {
            globalProblem = tr("Invalid regular expression: %1").arg(regex.errorString());
        }
    }

    QList<MultiRenamePreviewRow> rows;
    rows.reserve(m_entries.size());
    QHash<QString, QList<int>> targetGroups;
    for (int i = 0; i < m_entries.size(); ++i)
    {
        const Entry& entry = m_entries.at(i);
        MultiRenamePreviewRow row;
        row.oldName = entry.name;
        if (!globalProblem.isEmpty())
        {
            row.newName = entry.name;
            row.conflict = globalProblem;
        }
        else
        {
            const std::expected<QString, QString> computed = computeNewName(entry, i, useRegex, regex);
            if (computed)
            {
                row.newName = *computed;
            }
            else
            {
                row.newName = entry.name;
                row.conflict = computed.error();
            }
        }
        row.changed = row.newName != row.oldName;
        row.targetPath = QFileInfo(entry.path).dir().filePath(row.newName);
        targetGroups[row.targetPath.toLower()].append(i);
        rows.append(row);
    }

    for (auto it = targetGroups.cbegin(); it != targetGroups.cend(); ++it)
    {
        if (it.value().size() < 2)
        {
            continue;
        }
        for (const int index : it.value())
        {
            if (rows[index].conflict.isEmpty())
            {
                rows[index].conflict = tr("Duplicate target name in the batch");
            }
        }
    }

    for (int i = 0; i < rows.size(); ++i)
    {
        MultiRenamePreviewRow& row = rows[i];
        if (!row.conflict.isEmpty() || !row.changed)
        {
            continue;
        }
        // A case-only rename targets the very same file, which of course
        // "exists" already.
        if (row.targetPath.compare(m_entries.at(i).path, Qt::CaseInsensitive) == 0)
        {
            continue;
        }
        if (QFileInfo::exists(row.targetPath))
        {
            row.conflict = tr("A file with this name already exists");
        }
    }

    const int rowCount = static_cast<int>(rows.size());
    int conflictCount = 0;
    int changeCount = 0;
    for (const MultiRenamePreviewRow& row : std::as_const(rows))
    {
        if (!row.conflict.isEmpty())
        {
            ++conflictCount;
        }
        else if (row.changed)
        {
            ++changeCount;
        }
    }

    m_model->setRows(std::move(rows));

    if (!globalProblem.isEmpty())
    {
        m_statusLabel->setText(globalProblem);
    }
    else if (rowCount == 0)
    {
        m_statusLabel->setText(tr("No files selected."));
    }
    else if (conflictCount > 0)
    {
        m_statusLabel->setText(tr("%1 of %2 file(s) have conflicting target names.").arg(conflictCount).arg(rowCount));
    }
    else
    {
        m_statusLabel->setText(tr("%1 of %2 file(s) will be renamed.").arg(changeCount).arg(rowCount));
    }
    updateButtons();
}

std::expected<QString, QString> MultiRenameDialog::computeNewName(const Entry& entry, int index, bool useRegex,
                                                                  const QRegularExpression& regex) const
{
    const QString extension = extensionOf(entry.name).toString();
    const QString base =
        extension.isEmpty() ? entry.name : entry.name.left(entry.name.size() - extension.size() - 1);

    QString transformed = base;
    const QString search = m_searchEdit->text();
    const QString replacement = m_replaceEdit->text();
    if (!search.isEmpty())
    {
        if (useRegex)
        {
            QString result;
            qsizetype lastEnd = 0;
            QRegularExpressionMatchIterator iterator = regex.globalMatch(transformed);
            while (iterator.hasNext())
            {
                const QRegularExpressionMatch match = iterator.next();
                result += transformed.mid(lastEnd, match.capturedStart() - lastEnd);
                result += expandReplacement(replacement, match);
                lastEnd = match.capturedEnd();
            }
            result += transformed.mid(lastEnd);
            transformed = result;
        }
        else
        {
            transformed.replace(search, replacement);
        }
    }

    const QString tmpl = m_templateEdit->text();
    const qint64 counter =
        static_cast<qint64>(m_counterStart->value()) + static_cast<qint64>(index) * m_counterStep->value();
    const QString counterText = formatCounter(counter, m_counterPadding->value());
    const QString dateText = QDate::currentDate().toString(Qt::ISODate);
    const QString parentName = QFileInfo(entry.path).dir().dirName();

    QString expanded;
    bool usedExtension = false;
    for (qsizetype i = 0; i < tmpl.size(); ++i)
    {
        const QChar ch = tmpl.at(i);
        if (ch == u'%' && i + 1 < tmpl.size())
        {
            const QChar token = tmpl.at(i + 1);
            switch (token.unicode())
            {
            case u'%':
                expanded += u'%';
                ++i;
                continue;
            case u'n':
                expanded += transformed;
                ++i;
                continue;
            case u'e':
                expanded += extension;
                usedExtension = true;
                ++i;
                continue;
            case u'c':
                expanded += counterText;
                ++i;
                continue;
            case u'd':
                expanded += dateText;
                ++i;
                continue;
            case u'p':
                expanded += parentName;
                ++i;
                continue;
            default:
                break;
            }
        }
        expanded += ch;
    }
    if (tmpl.isEmpty())
    {
        expanded = transformed;
    }

    QString finalName = expanded;
    if (!usedExtension && !extension.isEmpty())
    {
        finalName += u'.';
        finalName += extension;
    }

    // The case transform applies to the name itself, never to the extension.
    QString stem;
    QString suffix;
    splitExtension(finalName, stem, suffix);
    switch (m_caseCombo->currentIndex())
    {
    case CaseLower:
        stem = stem.toLower();
        break;
    case CaseUpper:
        stem = stem.toUpper();
        break;
    case CaseTitle:
        stem = toTitleCase(stem);
        break;
    default:
        break;
    }
    finalName = stem + suffix;

    const QString problem = validateName(finalName);
    if (!problem.isEmpty())
    {
        return std::unexpected(problem);
    }
    return finalName;
}

QString MultiRenameDialog::validateName(const QString& name) const
{
    if (name.isEmpty())
    {
        return tr("Name is empty");
    }
    if (name == QLatin1String(".") || name == QLatin1String(".."))
    {
        return tr("Name is reserved");
    }
    static const QString invalidCharacters = QStringLiteral("<>:\"/\\|?*");
    for (const QChar ch : name)
    {
        if (ch.unicode() < 0x20 || invalidCharacters.contains(ch))
        {
            return tr("Name contains a character that Windows does not allow");
        }
    }
    if (name.endsWith(u'.') || name.endsWith(u' '))
    {
        return tr("Name ends with a dot or a space");
    }
    static const QSet<QString> reservedNames = {
        QStringLiteral("CON"),  QStringLiteral("PRN"),  QStringLiteral("AUX"),  QStringLiteral("NUL"),
        QStringLiteral("COM1"), QStringLiteral("COM2"), QStringLiteral("COM3"), QStringLiteral("COM4"),
        QStringLiteral("COM5"), QStringLiteral("COM6"), QStringLiteral("COM7"), QStringLiteral("COM8"),
        QStringLiteral("COM9"), QStringLiteral("LPT1"), QStringLiteral("LPT2"), QStringLiteral("LPT3"),
        QStringLiteral("LPT4"), QStringLiteral("LPT5"), QStringLiteral("LPT6"), QStringLiteral("LPT7"),
        QStringLiteral("LPT8"), QStringLiteral("LPT9")};
    if (reservedNames.contains(name.section(u'.', 0, 0).trimmed().toUpper()))
    {
        return tr("Name is reserved by Windows");
    }
    return {};
}

void MultiRenameDialog::updateButtons()
{
    if (QPushButton* ok = m_buttons->button(QDialogButtonBox::Ok))
    {
        ok->setEnabled(!m_busy && m_model->hasChanges() && !m_model->hasConflicts());
    }
    m_undoButton->setEnabled(!m_busy && !m_undoList.isEmpty());
}

void MultiRenameDialog::applyRenames()
{
    if (m_busy)
    {
        return;
    }
    // A pending debounced preview may be stale; never rename based on it.
    if (m_previewTimer->isActive())
    {
        m_previewTimer->stop();
        refreshPreview();
    }

    QList<RenameOp> ops;
    ops.reserve(m_entries.size());
    for (int i = 0; i < m_entries.size(); ++i)
    {
        const MultiRenamePreviewRow& row = m_model->rowAt(i);
        if (row.changed && row.conflict.isEmpty())
        {
            ops.append({m_entries.at(i).path, row.targetPath});
        }
    }
    if (ops.isEmpty())
    {
        return;
    }

    m_succeeded = 0;
    m_failures.clear();
    startQueue(std::move(ops), false);
}

void MultiRenameDialog::undoRenames()
{
    if (m_busy || m_undoList.isEmpty())
    {
        return;
    }

    QList<RenameOp> ops;
    ops.reserve(m_undoList.size());
    for (auto it = m_undoList.crbegin(); it != m_undoList.crend(); ++it)
    {
        ops.append({it->from, it->to});
    }

    m_succeeded = 0;
    m_failures.clear();
    m_undonePaths.clear();
    startQueue(std::move(ops), true);
}

void MultiRenameDialog::startQueue(QList<RenameOp> ops, bool undo)
{
    m_queue = std::move(ops);
    m_queueIndex = 0;
    m_queueIsUndo = undo;
    m_stopRequested = false;
    m_progress->setRange(0, static_cast<int>(m_queue.size()));
    m_progress->setValue(0);
    m_progress->setVisible(true);
    setBusy(true);
    m_chunkTimer->start();
}

void MultiRenameDialog::processChunk()
{
    int processed = 0;
    while (m_queueIndex < m_queue.size() && processed < chunkSize && !m_stopRequested)
    {
        const RenameOp op = m_queue.at(m_queueIndex);
        const std::expected<void, QString> result = renameFile(op.from, op.to);
        if (result)
        {
            ++m_succeeded;
            if (m_queueIsUndo)
            {
                m_undonePaths.insert(op.from);
            }
            else
            {
                m_undoList.append({op.to, op.from});
            }
            for (Entry& entry : m_entries)
            {
                if (entry.path == op.from)
                {
                    entry.path = op.to;
                    entry.name = QFileInfo(op.to).fileName();
                    break;
                }
            }
        }
        else
        {
            m_failures.append(tr("%1: %2").arg(QFileInfo(op.from).fileName(), result.error()));
        }
        ++m_queueIndex;
        ++processed;
    }
    m_progress->setValue(m_queueIndex);
    if (m_queueIndex >= m_queue.size() || m_stopRequested)
    {
        finishQueue();
    }
}

void MultiRenameDialog::finishQueue()
{
    m_chunkTimer->stop();
    const bool wasUndo = m_queueIsUndo;
    if (wasUndo)
    {
        QList<UndoEntry> remaining;
        remaining.reserve(m_undoList.size());
        for (const UndoEntry& entry : std::as_const(m_undoList))
        {
            if (!m_undonePaths.contains(entry.from))
            {
                remaining.append(entry);
            }
        }
        m_undoList = std::move(remaining);
        m_undonePaths.clear();
    }
    m_queue.clear();
    m_queueIndex = 0;
    m_queueIsUndo = false;
    m_progress->setVisible(false);
    setBusy(false);
    refreshPreview();
    if (m_succeeded > 0)
    {
        m_statusLabel->setText(wasUndo ? tr("Undid %1 rename(s).").arg(m_succeeded)
                                       : tr("Renamed %1 file(s).").arg(m_succeeded));
        emit renamed();
    }
    if (!m_failures.isEmpty())
    {
        const int failed = static_cast<int>(m_failures.size());
        QString details = m_failures.mid(0, maxReportedFailures).join(u'\n');
        if (failed > maxReportedFailures)
        {
            details += u'\n' + tr("... and %1 more.").arg(failed - maxReportedFailures);
        }
        m_failures.clear();
        QMessageBox::warning(this, tr("Rename"), tr("%1 rename(s) failed:").arg(failed) + u'\n' + details);
    }
}

void MultiRenameDialog::setBusy(bool busy)
{
    m_busy = busy;
    m_templateEdit->setEnabled(!busy);
    m_searchEdit->setEnabled(!busy);
    m_replaceEdit->setEnabled(!busy);
    m_regexCheck->setEnabled(!busy);
    m_caseCombo->setEnabled(!busy);
    m_counterStart->setEnabled(!busy);
    m_counterStep->setEnabled(!busy);
    m_counterPadding->setEnabled(!busy);
    m_table->setEnabled(!busy);
    if (QPushButton* cancel = m_buttons->button(QDialogButtonBox::Cancel))
    {
        cancel->setText(busy ? tr("Stop") : tr("Cancel"));
    }
    updateButtons();
}

void MultiRenameDialog::reject()
{
    if (m_busy)
    {
        // Cancel/Close during a batch stops the remaining renames; the
        // already renamed files stay in the undo list.
        m_stopRequested = true;
        return;
    }
    QDialog::reject();
}

} // namespace fc
