#include "fcui/MultiRenameDialog.h"

#include "fccore/Settings.h"
#include "fcwin/FileMetadata.h"
#include "fcwin/PluginSdk.h"
#include "fcwin/ShellProperties.h"

#include <QApplication>
#include <QBrush>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHash>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableView>
#include <QTextStream>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrentRun>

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

std::expected<void, QString> renameFile(const QString& from, const QString& to)
{
    QFile file(from);
    if (file.rename(to))
    {
        return {};
    }
    return std::unexpected(file.errorString());
}

std::uint32_t approximateAttributes(const QFileInfo& info)
{
    std::uint32_t attributes = 0;
    if (info.isDir())
    {
        attributes |= 0x00000010; // FILE_ATTRIBUTE_DIRECTORY
    }
    else
    {
        attributes |= 0x00000020; // FILE_ATTRIBUTE_ARCHIVE
    }
    if (!info.isWritable())
    {
        attributes |= 0x00000001; // FILE_ATTRIBUTE_READONLY
    }
    if (info.isHidden())
    {
        attributes |= 0x00000002; // FILE_ATTRIBUTE_HIDDEN
    }
    return attributes;
}

QString formatDurationHms(const QString& secondsText)
{
    bool ok = false;
    const qint64 total = secondsText.toLongLong(&ok);
    if (!ok || total < 0)
    {
        return {};
    }
    const qint64 hours = total / 3600;
    const qint64 minutes = (total % 3600) / 60;
    const qint64 seconds = total % 60;
    return QStringLiteral("%1:%2:%3").arg(hours).arg(minutes, 2, 10, u'0').arg(seconds, 2, 10, u'0');
}

QComboBox* makeStyleCombo(QWidget* parent)
{
    auto* combo = new QComboBox(parent);
    combo->addItem(QCoreApplication::translate("MultiRenameDialog", "No change"));
    combo->addItem(QCoreApplication::translate("MultiRenameDialog", "UPPERCASE"));
    combo->addItem(QCoreApplication::translate("MultiRenameDialog", "lowercase"));
    combo->addItem(QCoreApplication::translate("MultiRenameDialog", "Capitalize first letter"));
    combo->addItem(QCoreApplication::translate("MultiRenameDialog", "Capitalize Every Word"));
    return combo;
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
    case Qt::EditRole:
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

bool MultiRenameModel::setData(const QModelIndex& index, const QVariant& value, int role)
{
    if (!index.isValid() || role != Qt::EditRole || index.column() != NewNameColumn)
    {
        return false;
    }
    emit newNameEdited(index.row(), value.toString());
    return true;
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
        const QFileInfo info(path);
        MultiRenameItem item;
        item.path = path;
        item.name = info.fileName();
        item.modified = info.lastModified();
        item.creation = info.birthTime();
        item.lastAccess = info.lastRead();
        item.size = static_cast<std::uint64_t>(info.size());
        item.attributes = approximateAttributes(info);
        item.isDirectory = info.isDir();
        m_entries.append(std::move(item));
    }
    buildUi();
    loadPresets();
    refreshPresetCombo(Settings::instance().value(QStringLiteral("multiRename/lastPresetV1")).toString());
    refreshPreview();
    resize(920, 660);
}

void MultiRenameDialog::buildUi()
{
    setWindowTitle(tr("Multi Rename"));

    // Preset row.
    m_presetCombo = new QComboBox(this);
    m_presetCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_presetMenuButton = new QToolButton(this);
    m_presetMenuButton->setText(tr("Presets"));
    m_presetMenuButton->setPopupMode(QToolButton::InstantPopup);
    auto* presetMenu = new QMenu(m_presetMenuButton);
    const auto addPresetAction = [&presetMenu, this](const QString& text, auto&& slot) {
        connect(presetMenu->addAction(text), &QAction::triggered, this, slot);
    };
    addPresetAction(tr("Save preset"), [this] {
        if (m_loadedPresetName.isEmpty())
        {
            bool ok = false;
            const QString name = QInputDialog::getText(this, tr("Save preset"), tr("Preset name:"), QLineEdit::Normal,
                                                       {}, &ok).trimmed();
            if (ok && !name.isEmpty())
            {
                savePresetNamed(name);
            }
        }
        else
        {
            savePresetNamed(m_loadedPresetName);
        }
    });
    addPresetAction(tr("Save preset as..."), [this] {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Save preset as"), tr("Preset name:"), QLineEdit::Normal,
                                                   m_loadedPresetName, &ok).trimmed();
        if (ok && !name.isEmpty())
        {
            savePresetNamed(name);
        }
    });
    addPresetAction(tr("Rename preset..."), [this] {
        if (m_loadedPresetName.isEmpty())
        {
            return;
        }
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Rename preset"), tr("New preset name:"),
                                                   QLineEdit::Normal, m_loadedPresetName, &ok).trimmed();
        if (!ok || name.isEmpty() || name.compare(m_loadedPresetName, Qt::CaseInsensitive) == 0)
        {
            return;
        }
        for (MultiRenamePreset& preset : m_presets)
        {
            if (preset.name.compare(m_loadedPresetName, Qt::CaseInsensitive) == 0)
            {
                preset.name = name;
                break;
            }
        }
        m_loadedPresetName = name;
        savePresets();
        refreshPresetCombo(name);
    });
    addPresetAction(tr("Delete preset"), [this] {
        if (m_loadedPresetName.isEmpty()
            || QMessageBox::question(this, tr("Delete preset"),
                                     tr("Delete preset '%1'?").arg(m_loadedPresetName))
                   != QMessageBox::Yes)
        {
            return;
        }
        m_presets.removeIf(
            [this](const MultiRenamePreset& preset) { return preset.name.compare(m_loadedPresetName, Qt::CaseInsensitive) == 0; });
        m_loadedPresetName.clear();
        m_presetDirty = true;
        savePresets();
        refreshPresetCombo({});
    });
    addPresetAction(tr("Sort presets A-Z"), [this] {
        std::sort(m_presets.begin(), m_presets.end(),
                  [](const MultiRenamePreset& lhs, const MultiRenamePreset& rhs) {
                      return lhs.name.toLower() < rhs.name.toLower();
                  });
        savePresets();
        refreshPresetCombo(m_loadedPresetName);
    });
    presetMenu->addSeparator();
    addPresetAction(tr("Load names from file..."), [this] {
        const QString filePath = QFileDialog::getOpenFileName(this, tr("Load names from file"), {},
                                                              tr("Text files (*.txt);;All files (*)"));
        if (filePath.isEmpty())
        {
            return;
        }
        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        {
            QMessageBox::warning(this, tr("Multi Rename"), tr("Could not open '%1'.").arg(filePath));
            return;
        }
        loadNamesFromLines(QString::fromUtf8(file.readAll()).split(u'\n'), filePath);
    });
    addPresetAction(tr("Load names from clipboard"), [this] {
        loadNamesFromLines(QApplication::clipboard()->text().split(u'\n'), tr("clipboard"));
    });
    m_presetMenuButton->setMenu(presetMenu);

    auto* presetRow = new QHBoxLayout();
    presetRow->addWidget(new QLabel(tr("Preset:"), this));
    presetRow->addWidget(m_presetCombo, 1);
    presetRow->addWidget(m_presetMenuButton);

    // Name / extension mask groups with token insertion menus.
    m_nameMaskEdit = new QComboBox(this);
    m_nameMaskEdit->setEditable(true);
    m_nameMaskEdit->setInsertPolicy(QComboBox::NoInsert);
    m_nameStyleCombo = makeStyleCombo(this);
    m_extMaskEdit = new QComboBox(this);
    m_extMaskEdit->setEditable(true);
    m_extMaskEdit->setInsertPolicy(QComboBox::NoInsert);
    m_extStyleCombo = makeStyleCombo(this);

    const auto makeInsertButton = [this](QComboBox* target) {
        auto* button = new QToolButton(this);
        button->setText(tr("Insert"));
        button->setPopupMode(QToolButton::InstantPopup);
        auto* menu = new QMenu(button);
        const auto addToken = [menu, target](const QString& caption, const QString& token) {
            connect(menu->addAction(caption), &QAction::triggered, target, [target, token] {
                QLineEdit* edit = target->lineEdit();
                edit->setFocus();
                edit->insert(token);
            });
        };
        addToken(tr("[N]  Name"), QStringLiteral("[N]"));
        addToken(tr("[E]  Extension"), QStringLiteral("[E]"));
        addToken(tr("[N1:3]  Name, chars 1 to 3"), QStringLiteral("[N1:3]"));
        addToken(tr("[N2,3]  Name, 3 chars from position 2"), QStringLiteral("[N2,3]"));
        addToken(tr("[N-3]  Name, 3rd from the end"), QStringLiteral("[N-3]"));
        addToken(tr("[C]  Counter"), QStringLiteral("[C]"));
        addToken(tr("[C1]  Counter starting at 1"), QStringLiteral("[C1]"));
        addToken(tr("[P-1]  Parent folder"), QStringLiteral("[P-1]"));
        addToken(tr("[P-2]  Grandparent folder"), QStringLiteral("[P-2]"));
        addToken(tr("[A]  Full path"), QStringLiteral("[A]"));
        addToken(tr("[G]  GUID"), QStringLiteral("[G]"));
        addToken(tr("[V:Name]  Variable"), QStringLiteral("[V:Name]"));
        addToken(tr("Date/time [yyyy-MM-dd]"), QStringLiteral("[yyyy-MM-dd]"));
        addToken(tr("Time [hh]-[nn]-[ss]"), QStringLiteral("[hh]-[nn]-[ss]"));
        addToken(tr("[=DC().GETFILESIZE{}]  File size"), QStringLiteral("[=DC().GETFILESIZE{}]"));
        addToken(tr("[=Plugin(<Exif>).Width{}]  Photo width"), QStringLiteral("[=Plugin(<Exif>).Width{}]"));
        addToken(tr("[=Plugin(<Exif>).Date taken{}]  Date taken"),
                 QStringLiteral("[=Plugin(<Exif>).Date taken{}]"));
        menu->addSeparator();
        addToken(tr("%n  Name (legacy)"), QStringLiteral("%n"));
        addToken(tr("%e  Extension (legacy)"), QStringLiteral("%e"));
        addToken(tr("%c  Counter (legacy)"), QStringLiteral("%c"));
        addToken(tr("%p  Parent folder (legacy)"), QStringLiteral("%p"));
        button->setMenu(menu);
        return button;
    };

    auto* nameGroup = new QGroupBox(tr("File name"), this);
    auto* nameLayout = new QHBoxLayout(nameGroup);
    nameLayout->addWidget(m_nameMaskEdit, 1);
    nameLayout->addWidget(makeInsertButton(m_nameMaskEdit));
    nameLayout->addWidget(m_nameStyleCombo);

    auto* extGroup = new QGroupBox(tr("Extension"), this);
    auto* extLayout = new QHBoxLayout(extGroup);
    extLayout->addWidget(m_extMaskEdit, 1);
    extLayout->addWidget(makeInsertButton(m_extMaskEdit));
    extLayout->addWidget(m_extStyleCombo);

    // Find & replace group.
    m_findEdit = new QLineEdit(this);
    m_replaceEdit = new QLineEdit(this);
    m_repExtCheck = new QCheckBox(tr("Also in extension"), this);
    m_regexCheck = new QCheckBox(tr("Regular expression"), this);
    m_subsCheck = new QCheckBox(tr("Use substitutions ($1, $2...)"), this);
    m_caseSensCheck = new QCheckBox(tr("Case sensitive"), this);
    m_onlyFirstCheck = new QCheckBox(tr("Only first"), this);
    auto* findGroup = new QGroupBox(tr("Find && Replace"), this);
    auto* findForm = new QFormLayout(findGroup);
    findForm->addRow(tr("Find:"), m_findEdit);
    findForm->addRow(tr("Replace with:"), m_replaceEdit);
    auto* findOptions = new QHBoxLayout();
    findOptions->addWidget(m_repExtCheck);
    findOptions->addWidget(m_regexCheck);
    findOptions->addWidget(m_subsCheck);
    findOptions->addWidget(m_caseSensCheck);
    findOptions->addWidget(m_onlyFirstCheck);
    findOptions->addStretch(1);
    findForm->addRow(QString{}, findOptions);

    // Counter + log row.
    m_counterStart = new QSpinBox(this);
    m_counterStart->setRange(-2000000000, 2000000000);
    m_counterInterval = new QSpinBox(this);
    m_counterInterval->setRange(-1000000, 1000000);
    m_counterWidth = new QSpinBox(this);
    m_counterWidth->setRange(0, 12);
    m_counterWidth->setSuffix(tr(" digits"));
    m_logCheck = new QCheckBox(tr("Log renames to:"), this);
    m_logFileEdit = new QLineEdit(this);
    m_logFileEdit->setPlaceholderText(QStringLiteral("rename.log"));
    m_logAppendCheck = new QCheckBox(tr("Append"), this);
    auto* logBrowse = new QPushButton(tr("Browse..."), this);
    connect(logBrowse, &QPushButton::clicked, this, [this] {
        const QString filePath = QFileDialog::getSaveFileName(this, tr("Rename log file"), m_logFileEdit->text(),
                                                              tr("Log files (*.log *.txt);;All files (*)"));
        if (!filePath.isEmpty())
        {
            m_logFileEdit->setText(filePath);
        }
    });

    auto* counterGroup = new QGroupBox(tr("Counter & log"), this);
    auto* counterForm = new QFormLayout(counterGroup);
    auto* counterRow = new QHBoxLayout();
    counterRow->addWidget(new QLabel(tr("Start:"), this));
    counterRow->addWidget(m_counterStart);
    counterRow->addWidget(new QLabel(tr("Interval:"), this));
    counterRow->addWidget(m_counterInterval);
    counterRow->addWidget(new QLabel(tr("Width:"), this));
    counterRow->addWidget(m_counterWidth);
    counterRow->addStretch(1);
    counterForm->addRow(QString{}, counterRow);
    auto* logRow = new QHBoxLayout();
    logRow->addWidget(m_logCheck);
    logRow->addWidget(m_logFileEdit, 1);
    logRow->addWidget(logBrowse);
    logRow->addWidget(m_logAppendCheck);
    counterForm->addRow(QString{}, logRow);

    m_model = new MultiRenameModel(this);
    m_table = new QTableView(this);
    m_table->setModel(m_model);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    m_table->setAlternatingRowColors(true);
    m_table->verticalHeader()->hide();
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);

    m_presetCombo->setAccessibleName(tr("Rename preset"));
    m_nameMaskEdit->setAccessibleName(tr("File name mask"));
    m_nameStyleCombo->setAccessibleName(tr("File name case style"));
    m_extMaskEdit->setAccessibleName(tr("Extension mask"));
    m_extStyleCombo->setAccessibleName(tr("Extension case style"));
    m_findEdit->setAccessibleName(tr("Find text"));
    m_replaceEdit->setAccessibleName(tr("Replace text"));
    m_counterStart->setAccessibleName(tr("Counter start"));
    m_counterInterval->setAccessibleName(tr("Counter interval"));
    m_counterWidth->setAccessibleName(tr("Counter width"));
    m_logFileEdit->setAccessibleName(tr("Rename log file"));
    m_table->setAccessibleName(tr("Rename preview"));
    m_table->setAccessibleDescription(tr("Old and new names; new names can be edited"));

    m_statusLabel = new QLabel(this);
    m_statusLabel->setWordWrap(true);

    m_progress = new QProgressBar(this);
    m_progress->setVisible(false);

    m_buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    if (QPushButton* ok = m_buttons->button(QDialogButtonBox::Ok))
    {
        ok->setText(tr("Rename"));
    }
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
    connect(m_presetCombo, &QComboBox::currentIndexChanged, this, &MultiRenameDialog::onPresetSelected);
    connect(m_model, &MultiRenameModel::newNameEdited, this, [this](int row, const QString& text) {
        m_manualNames.insert(row, text);
        refreshPreview();
    });
    connect(m_regexCheck, &QCheckBox::toggled, this, [this](bool checked) {
        m_subsCheck->setEnabled(checked);
    });

    const auto markChanged = [this] { onControlsChanged(); };
    connect(m_nameMaskEdit->lineEdit(), &QLineEdit::textChanged, this, markChanged);
    connect(m_extMaskEdit->lineEdit(), &QLineEdit::textChanged, this, markChanged);
    connect(m_nameStyleCombo, &QComboBox::currentIndexChanged, this, markChanged);
    connect(m_extStyleCombo, &QComboBox::currentIndexChanged, this, markChanged);
    connect(m_findEdit, &QLineEdit::textChanged, this, markChanged);
    connect(m_replaceEdit, &QLineEdit::textChanged, this, markChanged);
    connect(m_repExtCheck, &QCheckBox::toggled, this, markChanged);
    connect(m_regexCheck, &QCheckBox::toggled, this, markChanged);
    connect(m_subsCheck, &QCheckBox::toggled, this, markChanged);
    connect(m_caseSensCheck, &QCheckBox::toggled, this, markChanged);
    connect(m_onlyFirstCheck, &QCheckBox::toggled, this, markChanged);
    connect(m_counterStart, &QSpinBox::valueChanged, this, markChanged);
    connect(m_counterInterval, &QSpinBox::valueChanged, this, markChanged);
    connect(m_counterWidth, &QSpinBox::valueChanged, this, markChanged);
    connect(m_logCheck, &QCheckBox::toggled, this, markChanged);
    connect(m_logFileEdit, &QLineEdit::textChanged, this, markChanged);
    connect(m_logAppendCheck, &QCheckBox::toggled, this, markChanged);

    m_controlWidgets = {m_presetCombo,
                        m_presetMenuButton,
                        m_nameMaskEdit,
                        m_nameStyleCombo,
                        m_extMaskEdit,
                        m_extStyleCombo,
                        m_findEdit,
                        m_replaceEdit,
                        m_repExtCheck,
                        m_regexCheck,
                        m_subsCheck,
                        m_caseSensCheck,
                        m_onlyFirstCheck,
                        m_counterStart,
                        m_counterInterval,
                        m_counterWidth,
                        m_logCheck,
                        m_logFileEdit,
                        m_logAppendCheck,
                        m_table};

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(presetRow);
    layout->addWidget(nameGroup);
    layout->addWidget(extGroup);
    layout->addWidget(findGroup);
    layout->addWidget(counterGroup);
    layout->addWidget(m_table, 1);
    layout->addWidget(m_statusLabel);
    layout->addWidget(m_progress);
    layout->addWidget(m_buttons);
}

void MultiRenameDialog::schedulePreview()
{
    m_previewTimer->start();
}

void MultiRenameDialog::onControlsChanged()
{
    if (m_loadingPreset || m_busy)
    {
        return;
    }
    m_presetDirty = true;
    m_manualNames.clear(); // template edits supersede direct name edits
    schedulePreview();
}

MultiRenamePreset MultiRenameDialog::currentPreset() const
{
    MultiRenamePreset preset;
    preset.name = m_loadedPresetName;
    preset.nameMask = m_nameMaskEdit->currentText();
    preset.extMask = m_extMaskEdit->currentText();
    preset.nameStyle = m_nameStyleCombo->currentIndex();
    preset.extStyle = m_extStyleCombo->currentIndex();
    preset.find = m_findEdit->text();
    preset.replace = m_replaceEdit->text();
    preset.replaceExtension = m_repExtCheck->isChecked();
    preset.regExp = m_regexCheck->isChecked();
    preset.useSubstitutions = m_subsCheck->isChecked();
    preset.caseSensitive = m_caseSensCheck->isChecked();
    preset.onlyFirst = m_onlyFirstCheck->isChecked();
    preset.counterStart = m_counterStart->value();
    preset.counterInterval = m_counterInterval->value();
    preset.counterWidth = m_counterWidth->value();
    preset.logEnabled = m_logCheck->isChecked();
    preset.logFile = m_logFileEdit->text();
    preset.logAppend = m_logAppendCheck->isChecked();
    return preset;
}

void MultiRenameDialog::applyPresetToControls(const MultiRenamePreset& preset)
{
    const QSignalBlocker blocker1(m_nameMaskEdit);
    const QSignalBlocker blocker2(m_extMaskEdit);
    const QSignalBlocker blocker3(m_nameStyleCombo);
    const QSignalBlocker blocker4(m_extStyleCombo);
    const QSignalBlocker blocker5(m_findEdit);
    const QSignalBlocker blocker6(m_replaceEdit);
    const QSignalBlocker blocker7(m_counterStart);
    const QSignalBlocker blocker8(m_counterInterval);
    const QSignalBlocker blocker9(m_counterWidth);
    m_loadingPreset = true;
    m_nameMaskEdit->setCurrentText(preset.nameMask);
    m_extMaskEdit->setCurrentText(preset.extMask);
    m_nameStyleCombo->setCurrentIndex(std::clamp(preset.nameStyle, 0, 4));
    m_extStyleCombo->setCurrentIndex(std::clamp(preset.extStyle, 0, 4));
    m_findEdit->setText(preset.find);
    m_replaceEdit->setText(preset.replace);
    m_repExtCheck->setChecked(preset.replaceExtension);
    m_regexCheck->setChecked(preset.regExp);
    m_subsCheck->setChecked(preset.useSubstitutions);
    m_subsCheck->setEnabled(preset.regExp);
    m_caseSensCheck->setChecked(preset.caseSensitive);
    m_onlyFirstCheck->setChecked(preset.onlyFirst);
    m_counterStart->setValue(static_cast<int>(std::clamp<qint64>(preset.counterStart, -2000000000, 2000000000)));
    m_counterInterval->setValue(static_cast<int>(std::clamp<qint64>(preset.counterInterval, -1000000, 1000000)));
    m_counterWidth->setValue(std::clamp(preset.counterWidth, 0, 12));
    m_logCheck->setChecked(preset.logEnabled);
    m_logFileEdit->setText(preset.logFile);
    m_logAppendCheck->setChecked(preset.logAppend);
    m_loadingPreset = false;
}

void MultiRenameDialog::loadPresets()
{
    m_presets.clear();
    const QString stored =
        Settings::instance().value(QStringLiteral("multiRename/presetsV1")).toString();
    if (!stored.isEmpty())
    {
        const QJsonDocument document = QJsonDocument::fromJson(stored.toUtf8());
        if (document.isArray())
        {
            for (const QJsonValue& value : document.array())
            {
                if (value.isObject())
                {
                    MultiRenamePreset preset = MultiRenamePreset::fromJson(value.toObject());
                    if (!preset.name.isEmpty())
                    {
                        m_presets.append(std::move(preset));
                    }
                }
            }
        }
    }
    if (m_presets.isEmpty())
    {
        MultiRenamePreset fallback;
        fallback.name = QStringLiteral("Default");
        m_presets.append(fallback);
    }
}

void MultiRenameDialog::savePresets() const
{
    QJsonArray array;
    for (const MultiRenamePreset& preset : m_presets)
    {
        array.append(preset.toJson());
    }
    Settings::instance().setValue(QStringLiteral("multiRename/presetsV1"),
                                  QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

void MultiRenameDialog::refreshPresetCombo(const QString& selectName)
{
    const QSignalBlocker blocker(m_presetCombo);
    m_presetCombo->clear();
    int selected = -1;
    for (int i = 0; i < m_presets.size(); ++i)
    {
        m_presetCombo->addItem(m_presets.at(i).name);
        if (m_presets.at(i).name.compare(selectName, Qt::CaseInsensitive) == 0)
        {
            selected = i;
        }
    }
    if (selected < 0 && !m_presets.isEmpty())
    {
        selected = 0;
    }
    if (selected >= 0)
    {
        m_presetCombo->setCurrentIndex(selected);
        const MultiRenamePreset& preset = m_presets.at(selected);
        m_loadedPresetName = preset.name;
        applyPresetToControls(preset);
        m_presetDirty = false;
        Settings::instance().setValue(QStringLiteral("multiRename/lastPresetV1"), preset.name);
        // Seed the mask history combos with preset masks.
        for (const MultiRenamePreset& entry : m_presets)
        {
            if (m_nameMaskEdit->findText(entry.nameMask) < 0)
            {
                m_nameMaskEdit->addItem(entry.nameMask);
            }
            if (m_extMaskEdit->findText(entry.extMask) < 0)
            {
                m_extMaskEdit->addItem(entry.extMask);
            }
        }
        m_nameMaskEdit->setCurrentText(preset.nameMask);
        m_extMaskEdit->setCurrentText(preset.extMask);
    }
    schedulePreview();
}

bool MultiRenameDialog::confirmDiscardIfModified()
{
    if (!m_presetDirty)
    {
        return true;
    }
    auto* box = new QMessageBox(this);
    box->setWindowTitle(tr("Multi Rename"));
    box->setText(tr("The current preset settings were modified. Save them before switching?"));
    QPushButton* saveButton = box->addButton(tr("Save"), QMessageBox::AcceptRole);
    QPushButton* discardButton = box->addButton(tr("Discard"), QMessageBox::DestructiveRole);
    box->addButton(tr("Cancel"), QMessageBox::RejectRole);
    box->exec();
    if (box->clickedButton() == saveButton)
    {
        QString name = m_loadedPresetName;
        if (name.isEmpty())
        {
            bool ok = false;
            name = QInputDialog::getText(this, tr("Save preset"), tr("Preset name:"), QLineEdit::Normal, {}, &ok)
                       .trimmed();
            if (!ok || name.isEmpty())
            {
                return false;
            }
        }
        savePresetNamed(name);
        return true;
    }
    return box->clickedButton() == discardButton;
}

void MultiRenameDialog::savePresetNamed(const QString& name)
{
    MultiRenamePreset preset = currentPreset();
    preset.name = name;
    for (MultiRenamePreset& existing : m_presets)
    {
        if (existing.name.compare(name, Qt::CaseInsensitive) == 0)
        {
            existing = preset;
            m_loadedPresetName = name;
            m_presetDirty = false;
            savePresets();
            refreshPresetCombo(name);
            Settings::instance().setValue(QStringLiteral("multiRename/lastPresetV1"), name);
            return;
        }
    }
    m_presets.append(preset);
    m_loadedPresetName = name;
    m_presetDirty = false;
    savePresets();
    refreshPresetCombo(name);
    Settings::instance().setValue(QStringLiteral("multiRename/lastPresetV1"), name);
}

void MultiRenameDialog::onPresetSelected(int index)
{
    if (m_loadingPreset || index < 0 || index >= m_presets.size())
    {
        return;
    }
    const QString& name = m_presets.at(index).name;
    if (name.compare(m_loadedPresetName, Qt::CaseInsensitive) == 0)
    {
        return;
    }
    if (!confirmDiscardIfModified())
    {
        const QSignalBlocker blocker(m_presetCombo);
        for (int i = 0; i < m_presets.size(); ++i)
        {
            if (m_presets.at(i).name.compare(m_loadedPresetName, Qt::CaseInsensitive) == 0)
            {
                m_presetCombo->setCurrentIndex(i);
                break;
            }
        }
        return;
    }
    m_loadedPresetName = name;
    applyPresetToControls(m_presets.at(index));
    m_presetDirty = false;
    m_manualNames.clear();
    Settings::instance().setValue(QStringLiteral("multiRename/lastPresetV1"), name);
    schedulePreview();
}

void MultiRenameDialog::loadNamesFromLines(const QStringList& lines, const QString& sourceDescription)
{
    QStringList names;
    names.reserve(lines.size());
    for (const QString& line : lines)
    {
        names.append(line.left(line.size() - (line.endsWith(u'\r') ? 1 : 0)));
    }
    while (!names.isEmpty() && names.last().isEmpty())
    {
        names.removeLast();
    }
    if (names.size() != m_entries.size())
    {
        QMessageBox::warning(this, tr("Multi Rename"),
                             tr("The %1 contains %2 line(s), but %3 file(s) are selected.")
                                 .arg(sourceDescription)
                                 .arg(names.size())
                                 .arg(m_entries.size()));
        return;
    }
    m_manualNames.clear();
    for (int i = 0; i < names.size(); ++i)
    {
        m_manualNames.insert(i, names.at(i));
    }
    refreshPreview();
}

QString MultiRenameDialog::resolveFileFunction(const QString& path, const QString& expr) const
{
    static const QMap<QString, QString> emptyMap;
    const QMap<QString, QString>& props = m_filePropsCache.value(path, emptyMap);
    const auto lookup = [&props](const QString& key) { return props.value(key); };

    if (expr == QStringLiteral("dc.owner"))
    {
        return win::fileOwner(path).value_or(QString{});
    }
    if (expr.startsWith(QStringLiteral("plugin:")))
    {
        const QString body = expr.mid(7);
        const qsizetype dot = body.indexOf(u'.');
        if (dot < 0)
        {
            return {};
        }
        const QString plugin = body.left(dot).toLower();
        const QString field = body.mid(dot + 1).toLower();
        if (plugin == QStringLiteral("exif"))
        {
            static const QHash<QString, QString> fieldMap = {
                {QStringLiteral("manufacturer"), QStringLiteral("exif.make")},
                {QStringLiteral("camera model"), QStringLiteral("exif.model")},
                {QStringLiteral("width"), QStringLiteral("exif.width")},
                {QStringLiteral("height"), QStringLiteral("exif.height")},
                {QStringLiteral("date taken"), QStringLiteral("exif.datetime")},
                {QStringLiteral("orientation"), QStringLiteral("exif.orientation")},
            };
            return lookup(fieldMap.value(field));
        }
        if (plugin == QStringLiteral("audioinfo"))
        {
            static const QHash<QString, QString> fieldMap = {
                {QStringLiteral("title"), QStringLiteral("audio.title")},
                {QStringLiteral("artist"), QStringLiteral("audio.artist")},
                {QStringLiteral("album"), QStringLiteral("audio.album")},
                {QStringLiteral("track"), QStringLiteral("audio.track")},
                {QStringLiteral("track (zero-filled)"), QStringLiteral("audio.track")},
                {QStringLiteral("date"), QStringLiteral("audio.year")},
                {QStringLiteral("genre"), QStringLiteral("audio.genre")},
                {QStringLiteral("comment"), QStringLiteral("audio.comment")},
                {QStringLiteral("composer"), QStringLiteral("audio.composer")},
                {QStringLiteral("duration (seconds)"), QStringLiteral("audio.duration")},
                {QStringLiteral("bitrate"), QStringLiteral("audio.bitrate")},
                {QStringLiteral("channels"), QStringLiteral("audio.channels")},
                {QStringLiteral("bit depth"), QStringLiteral("audio.bitdepth")},
                {QStringLiteral("sample rate"), QStringLiteral("audio.samplerate")},
            };
            if (field == QStringLiteral("duration (h:m:s)"))
            {
                return formatDurationHms(lookup(QStringLiteral("audio.duration")));
            }
            return lookup(fieldMap.value(field));
        }
        // External WDX plugins via the shared PluginManager. The field
        // keeps its original case (plugin field matching is
        // case-insensitive in the manager).
        const QString fieldRaw = body.mid(dot + 1);
        auto value = win::sharedPluginManager().wdxValueForFile(plugin, fieldRaw, path);
        return value ? value->toString() : QString{};
    }
    const QString key = expr.toLower();
    if (props.contains(key))
    {
        return props.value(key);
    }
    for (auto it = props.constBegin(); it != props.constEnd(); ++it)
    {
        if (it.key().endsWith(u'.' + key))
        {
            return it.value();
        }
    }
    return {};
}

void MultiRenameDialog::ensureFileProperties(const MultiRenamePreset& preset)
{
    const bool usesFileFunctions =
        preset.nameMask.contains(QStringLiteral("[=")) || preset.extMask.contains(QStringLiteral("[="));
    if (!usesFileFunctions || m_propsFetchRunning)
    {
        return;
    }
    QStringList missing;
    for (const MultiRenameItem& item : m_entries)
    {
        if (!m_filePropsCache.contains(item.path))
        {
            missing.append(item.path);
        }
    }
    if (missing.isEmpty())
    {
        return;
    }
    m_propsFetchRunning = true;
    auto* watcher = new QFutureWatcher<QHash<QString, QMap<QString, QString>>>(this);
    m_propsWatcher = watcher;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        for (auto it = watcher->result().constBegin(); it != watcher->result().constEnd(); ++it)
        {
            m_filePropsCache.insert(it.key(), it.value());
        }
        m_propsFetchRunning = false;
        m_propsWatcher.clear();
        if (!m_busy)
        {
            refreshPreview();
        }
    });
    watcher->setFuture(QtConcurrent::run([missing] {
        QHash<QString, QMap<QString, QString>> collected;
        for (const QString& path : missing)
        {
            QMap<QString, QString> props = win::shellFileProperties(path);
            if (const auto version = win::fileVersion(path))
            {
                props.insert(QStringLiteral("version.company"), version->company);
                props.insert(QStringLiteral("version.product"), version->product);
                props.insert(QStringLiteral("version.description"), version->description);
                props.insert(QStringLiteral("version.version"), version->version);
                props.insert(QStringLiteral("version.original"), version->originalFilename);
            }
            const QFileInfo info(path);
            props.insert(QStringLiteral("file.size"), QString::number(info.size()));
            collected.insert(path, std::move(props));
        }
        return collected;
    }));
}

void MultiRenameDialog::refreshPreview()
{
    if (m_busy)
    {
        return;
    }

    const MultiRenamePreset preset = currentPreset();
    // Prefetch [=...] properties asynchronously; rows computed before the
    // cache arrives simply show empty fields and refresh again on arrival.
    ensureFileProperties(preset);

    m_context.fileFunction = [this](const QString& path, const QString& expr) {
        return resolveFileFunction(path, expr);
    };
    m_context.promptVariable = [this](const QString& variableName) -> std::optional<QString> {
        const QString suggested = m_context.variables.value(variableName, variableName);
        bool ok = false;
        const QString value = QInputDialog::getText(this, tr("Enter value"),
                                                    tr("Value for variable '%1':").arg(variableName),
                                                    QLineEdit::Normal, suggested, &ok);
        return ok ? std::optional<QString>(value) : std::nullopt;
    };

    QString globalProblem;
    if (preset.regExp && !preset.find.isEmpty())
    {
        const QRegularExpression probe(preset.find);
        if (!probe.isValid())
        {
            globalProblem = tr("Invalid regular expression: %1").arg(probe.errorString());
        }
    }

    QList<MultiRenamePreviewRow> rows;
    rows.reserve(m_entries.size());
    QHash<QString, QList<int>> targetGroups;
    for (int i = 0; i < m_entries.size(); ++i)
    {
        const MultiRenameItem& entry = m_entries.at(i);
        MultiRenamePreviewRow row;
        row.oldName = entry.name;
        if (!globalProblem.isEmpty())
        {
            row.newName = entry.name;
            row.conflict = globalProblem;
        }
        else if (const auto manual = m_manualNames.constFind(i); manual != m_manualNames.constEnd())
        {
            row.newName = manual.value();
            row.conflict = MultiRenameEngine::validateName(row.newName);
        }
        else
        {
            const MultiRenameEngine::Result computed =
                MultiRenameEngine::computeName(entry, i, preset, m_context);
            row.newName = computed.newName;
            row.conflict = computed.error;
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

    // Copy the (possibly manual) preview names into the entries model used
    // by the queue: ops already carry the target paths.
    m_succeeded = 0;
    m_failures.clear();
    m_logLines.clear();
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
    m_logLines.clear();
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
            m_logLines.append(QStringLiteral("OK      %1 -> %2").arg(QFileInfo(op.from).fileName(), QFileInfo(op.to).fileName()));
            if (m_queueIsUndo)
            {
                m_undonePaths.insert(op.from);
            }
            else
            {
                m_undoList.append({op.to, op.from});
            }
            for (MultiRenameItem& entry : m_entries)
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
            m_logLines.append(
                QStringLiteral("FAILED  %1 -> %2").arg(QFileInfo(op.from).fileName(), QFileInfo(op.to).fileName()));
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

void MultiRenameDialog::writeRenameLog(const QList<RenameOp>& /*ops*/, bool undo)
{
    const MultiRenamePreset preset = currentPreset();
    if (!preset.logEnabled || m_logLines.isEmpty())
    {
        return;
    }
    QString logPath = preset.logFile;
    if (logPath.isEmpty())
    {
        logPath = QStringLiteral("rename.log");
    }
    if (QFileInfo(logPath).isRelative() && !m_entries.isEmpty())
    {
        logPath = QFileInfo(m_entries.first().path).dir().filePath(logPath);
    }
    QFile file(logPath);
    const QIODevice::OpenMode mode =
        preset.logAppend ? (QIODevice::WriteOnly | QIODevice::Append) : QIODevice::WriteOnly;
    if (!file.open(mode | QIODevice::Text))
    {
        return;
    }
    QTextStream out(&file);
    out << QStringLiteral("--- Multi-rename %1 %2 ---\n")
               .arg(undo ? QStringLiteral("undo") : QStringLiteral("run"),
                    QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd hh:mm:ss")));
    for (const QString& line : std::as_const(m_logLines))
    {
        out << line << u'\n';
    }
}

void MultiRenameDialog::finishQueue()
{
    m_chunkTimer->stop();
    const bool wasUndo = m_queueIsUndo;
    QList<RenameOp> finishedOps = m_queue;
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
    writeRenameLog(finishedOps, wasUndo);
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
    for (QWidget* widget : std::as_const(m_controlWidgets))
    {
        widget->setEnabled(!busy);
    }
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
