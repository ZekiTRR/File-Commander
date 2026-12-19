#include "fcui/MultiRenameDialog.h"

#include "fccore/NameUtils.h"
#include "fccore/Settings.h"
#include "fcwin/FileMetadata.h"
#include "fcwin/PluginSdk.h"
#include "fcwin/ShellProperties.h"

#include <QAction>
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
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QShortcut>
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

// TC-style thousands grouping (NBSP) for preview sizes.
QString formatThousandsNBSP(std::uint64_t value)
{
    const QString digits = QString::number(value);
    QString out;
    int count = 0;
    for (int i = digits.size() - 1; i >= 0; --i)
    {
        if (count > 0 && count % 3 == 0)
        {
            out.prepend(QChar(0x00A0));
        }
        out.prepend(digits.at(i));
        ++count;
    }
    return out;
}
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

// Formats an external WDX field value (the QVariant types produced by
// WdxPluginHost::valueForFile) for use inside a rename mask. Numbers use the
// C locale so the decimal point stays '.' in file names; dates/times use the
// ISO-like shapes the built-in providers emit. A UTC ft_datetime value is
// shown in local time, as Total Commander does.
QString formatWdxValue(const QVariant& value)
{
    if (!value.isValid() || value.isNull())
    {
        return {};
    }
    switch (value.typeId())
    {
    case QMetaType::Bool:
        return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
    case QMetaType::Int:
    case QMetaType::UInt:
        return QString::number(value.toInt());
    case QMetaType::LongLong:
        return QString::number(value.toLongLong());
    case QMetaType::ULongLong:
        return QString::number(value.toULongLong());
    case QMetaType::Double:
    case QMetaType::Float:
        return QString::number(value.toDouble(), 'g', 15);
    case QMetaType::QDate:
        return value.toDate().toString(QStringLiteral("yyyy-MM-dd"));
    case QMetaType::QTime:
        return value.toTime().toString(QStringLiteral("hh:mm:ss"));
    case QMetaType::QDateTime:
        return value.toDateTime().toLocalTime().toString(QStringLiteral("yyyy-MM-dd hh:mm:ss"));
    case QMetaType::QByteArray:
        return QString::fromUtf8(value.toByteArray());
    case QMetaType::QString:
    default:
        return value.toString();
    }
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
    combo->addItem(QCoreApplication::translate("MultiRenameDialog", "Unchanged"));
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
        switch (index.column())
        {
        case OldNameColumn:
            return row.oldName;
        case ExtColumn:
            return row.oldExt;
        case NewNameColumn:
            return row.newName;
        case SizeColumn:
            return row.isDirectory ? QStringLiteral("<DIR>") : formatThousandsNBSP(row.size);
        case DateColumn:
            return row.date.isValid() ? row.date.toString(QStringLiteral("dd.MM.yyyy HH:mm:ss")) : QString{};
        case LocationColumn:
            return row.location;
        default:
            return {};
        }
    case Qt::EditRole:
        return index.column() == NewNameColumn ? row.newName : QVariant{};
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
        return static_cast<int>((index.column() == SizeColumn ? Qt::AlignRight : Qt::AlignLeft)
                                | Qt::AlignVCenter);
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
        return tr("Old name");
    case ExtColumn:
        return tr("Ext.");
    case NewNameColumn:
        return tr("New name");
    case SizeColumn:
        return tr("Size");
    case DateColumn:
        return tr("Date");
    case LocationColumn:
        return tr("Location");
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
    resize(1020, 620);
    setMinimumSize(760, 480);
}

void MultiRenameDialog::buildUi()
{
    setWindowTitle(tr("Multi-Rename Tool"));

    // Preset row.
    m_presetCombo = new QComboBox(this);
    m_presetCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_presetCombo->setVisible(false); // state holder only; F2 menu is the UI
    m_presetMenuButton = new QToolButton(this);
    m_presetMenuButton->setText(tr("F2  Load/save settings"));
    m_presetMenuButton->setToolTip(tr("Load/save settings (F2)"));
    m_presetMenuButton->setAccessibleName(tr("Load/save settings"));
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

    // TC "F2 Load/save settings": preset list as a dynamic Load submenu
    // at the top of the same menu (rebuilt on show; the hidden preset
    // combo remains the state holder for refreshPresetCombo()).
    auto* loadMenu = new QMenu(tr("Load settings"), presetMenu);
    presetMenu->insertMenu(presetMenu->actions().constFirst(), loadMenu);
    connect(presetMenu, &QMenu::aboutToShow, this, [this, loadMenu] {
        loadMenu->clear();
        if (m_presets.isEmpty())
        {
            auto* none = loadMenu->addAction(tr("(none)"));
            none->setEnabled(false);
            return;
        }
        for (int i = 0; i < m_presets.size(); ++i)
        {
            auto* action = loadMenu->addAction(m_presets.at(i).name);
            action->setCheckable(true);
            action->setChecked(
                m_presets.at(i).name.compare(m_loadedPresetName, Qt::CaseInsensitive) == 0);
            connect(action, &QAction::triggered, this, [this, i] { loadPresetAt(i); });
        }
    });
    auto* f2Shortcut = new QShortcut(QKeySequence(Qt::Key_F2), this);
    f2Shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(f2Shortcut, &QShortcut::activated, this, [this] { m_presetMenuButton->showMenu(); });

    // Name / extension mask groups with token insertion menus.
    m_nameMaskEdit = new QComboBox(this);
    m_nameMaskEdit->setEditable(true);
    m_nameMaskEdit->setInsertPolicy(QComboBox::NoInsert);
    m_nameStyleCombo = makeStyleCombo(this);
    m_extMaskEdit = new QComboBox(this);
    m_extMaskEdit->setEditable(true);
    m_extMaskEdit->setInsertPolicy(QComboBox::NoInsert);

    // TC token buttons: insert the token at the mask edit's cursor.
    const auto makeTokenButton = [this](const QString& text, QComboBox* target, const QString& token) {
        auto* button = new QPushButton(text, this);
        connect(button, &QPushButton::clicked, this, [target, token] {
            QLineEdit* edit = target->lineEdit();
            edit->setFocus();
            edit->insert(token);
        });
        return button;
    };

    auto* nameBlock = new QWidget(this);
    auto* nameLayout = new QVBoxLayout(nameBlock);
    nameLayout->setContentsMargins(0, 0, 0, 0);
    nameLayout->addWidget(new QLabel(tr("Rename mask: file name"), nameBlock));
    nameLayout->addWidget(m_nameMaskEdit);
    auto* nameTokens = new QGridLayout();
    nameTokens->setContentsMargins(0, 0, 0, 0);
    nameTokens->addWidget(makeTokenButton(tr("[N]  Name"), m_nameMaskEdit, QStringLiteral("[N]")), 0, 0);
    nameTokens->addWidget(makeTokenButton(QStringLiteral("±"), m_nameMaskEdit, QStringLiteral("±")), 0, 1);
    nameTokens->addWidget(makeTokenButton(tr("[YMD]  Date"), m_nameMaskEdit, QStringLiteral("[YMD]")), 0, 2);
    nameTokens->addWidget(makeTokenButton(tr("[N#-#]  Range"), m_nameMaskEdit, QStringLiteral("[N#-#]")), 1, 0);
    nameTokens->addWidget(makeTokenButton(QStringLiteral("#"), m_nameMaskEdit, QStringLiteral("#")), 1, 1);
    nameTokens->addWidget(makeTokenButton(tr("[hms]  Time"), m_nameMaskEdit, QStringLiteral("[hms]")), 1, 2);
    nameTokens->addWidget(makeTokenButton(tr("[C]  Counter"), m_nameMaskEdit, QStringLiteral("[C]")), 2, 0);
    // "[=?] Plugin": a plain click inserts the generic "[=]" placeholder;
    // the dropdown lists the loaded external WDX plugins and their fields
    // (with units) and inserts a ready-to-use [=Plugin(<name>).Field{}] token.
    auto* pluginTokenButton = new QToolButton(this);
    pluginTokenButton->setText(tr("[=?]  Plugin"));
    pluginTokenButton->setPopupMode(QToolButton::MenuButtonPopup);
    pluginTokenButton->setToolTip(tr("Insert a plugin field as [=Plugin(<plugin>).<field>{}]"));
    auto* pluginTokenMenu = new QMenu(pluginTokenButton);
    const auto insertPluginToken = [this](const QString& token) {
        QLineEdit* edit = m_nameMaskEdit != nullptr ? m_nameMaskEdit->lineEdit() : nullptr;
        if (edit != nullptr)
        {
            edit->setFocus();
            edit->insert(token);
        }
    };
    connect(pluginTokenMenu, &QMenu::aboutToShow, this, [this, pluginTokenMenu, insertPluginToken] {
        pluginTokenMenu->clear();
        pluginTokenMenu->addAction(tr("Insert placeholder [=]"), this,
                                   [insertPluginToken] { insertPluginToken(QStringLiteral("[=]")); });
        const auto& hosts = win::sharedPluginManager().wdxHosts();
        bool anyPlugin = false;
        for (const std::unique_ptr<win::WdxPluginHost>& host : hosts)
        {
            if (host == nullptr || !host->isLoaded())
            {
                continue;
            }
            const QString pluginName = QFileInfo(host->dllPath()).completeBaseName();
            if (pluginName.isEmpty())
            {
                continue;
            }
            anyPlugin = true;
            pluginTokenMenu->addSeparator();
            QMenu* pluginMenu = pluginTokenMenu->addMenu(pluginName);
            const QList<win::WdxField> fields = host->supportedFields();
            if (fields.isEmpty())
            {
                QAction* none = pluginMenu->addAction(tr("No fields reported"));
                none->setEnabled(false);
                continue;
            }
            for (const win::WdxField& field : fields)
            {
                QString label = field.name;
                if (!field.units.isEmpty())
                {
                    label += QStringLiteral(" (%1)").arg(field.units);
                }
                const QString token = QStringLiteral("[=Plugin(<%1>).%2{}]").arg(pluginName, field.name);
                pluginMenu->addAction(label, this,
                                      [insertPluginToken, token] { insertPluginToken(token); });
            }
        }
        if (!anyPlugin)
        {
            pluginTokenMenu->addSeparator();
            QAction* none = pluginTokenMenu->addAction(tr("No content (WDX) plugins loaded"));
            none->setEnabled(false);
        }
    });
    pluginTokenButton->setMenu(pluginTokenMenu);
    connect(pluginTokenButton, &QToolButton::clicked, this,
            [insertPluginToken] { insertPluginToken(QStringLiteral("[=]")); });
    nameTokens->addWidget(pluginTokenButton, 2, 1, 1, 2);
    nameLayout->addLayout(nameTokens);

    auto* extBlock = new QWidget(this);
    auto* extLayout = new QVBoxLayout(extBlock);
    extLayout->setContentsMargins(0, 0, 0, 0);
    extLayout->addWidget(new QLabel(tr("Extension"), extBlock));
    extLayout->addWidget(m_extMaskEdit);
    extLayout->addWidget(makeTokenButton(tr("[E]  Ext."), m_extMaskEdit, QStringLiteral("[E]")));
    extLayout->addWidget(makeTokenButton(tr("[E#-#]  Range"), m_extMaskEdit, QStringLiteral("[E#-#]")));
    extLayout->addWidget(makeTokenButton(tr("[C]  Counter"), m_extMaskEdit, QStringLiteral("[C]")));
    extLayout->addStretch(1);

    // Find & replace group.
    m_findEdit = new QComboBox(this);
    m_findEdit->setEditable(true);
    m_findEdit->setInsertPolicy(QComboBox::NoInsert);
    m_replaceEdit = new QComboBox(this);
    m_replaceEdit->setEditable(true);
    m_replaceEdit->setInsertPolicy(QComboBox::NoInsert);
    m_caseSensCheck = new QCheckBox(QStringLiteral("^"), this);
    m_caseSensCheck->setToolTip(tr("Respect upper/lowercase"));
    m_caseSensCheck->setAccessibleName(tr("Case sensitive"));
    m_onlyFirstCheck = new QCheckBox(tr("1x"), this);
    m_onlyFirstCheck->setToolTip(tr("Only first occurrence"));
    m_repExtCheck = new QCheckBox(QStringLiteral("[E]"), this);
    m_repExtCheck->setToolTip(tr("Also in extension"));
    m_regexCheck = new QCheckBox(tr("RegEx"), this);
    m_subsCheck = new QCheckBox(tr("Subst."), this);
    m_subsCheck->setToolTip(tr("Use substitutions ($1, $2...)"));
    auto* findBlock = new QWidget(this);
    auto* findLayout = new QVBoxLayout(findBlock);
    findLayout->setContentsMargins(0, 0, 0, 0);
    findLayout->addWidget(new QLabel(tr("Search & Replace"), findBlock));
    auto* findForm = new QFormLayout();
    findForm->addRow(tr("Search for:"), m_findEdit);
    findForm->addRow(tr("Replace with:"), m_replaceEdit);
    findLayout->addLayout(findForm);
    auto* findOptions = new QHBoxLayout();
    findOptions->addWidget(m_caseSensCheck);
    findOptions->addWidget(m_onlyFirstCheck);
    findOptions->addWidget(m_repExtCheck);
    findOptions->addWidget(m_regexCheck);
    findOptions->addWidget(m_subsCheck);
    findOptions->addStretch(1);
    findLayout->addLayout(findOptions);
    auto* caseRow = new QHBoxLayout();
    caseRow->addWidget(new QLabel(tr("Upper/lowercase"), findBlock));
    caseRow->addWidget(m_nameStyleCombo, 1);
    auto* caseHelpButton = new QPushButton(QStringLiteral("?"), findBlock);
    caseHelpButton->setToolTip(tr("Upper/lowercase help"));
    caseHelpButton->setAccessibleName(tr("Upper/lowercase help"));
    connect(caseHelpButton, &QPushButton::clicked, this, [this] {
        QMessageBox::information(
            this, tr("Upper/lowercase"),
            tr("Unchanged: do not change case.\n"
               "lowercase: convert all letters to lowercase.\n"
               "UPPERCASE: convert all letters to uppercase.\n"
               "Capitalize first letter: lowercase everything, then uppercase the first letter.\n"
               "Capitalize Every Word: uppercase the first letter of every word."));
    });
    caseRow->addWidget(caseHelpButton);
    auto* quickSaveButton = new QToolButton(findBlock);
    quickSaveButton->setIcon(style()->standardIcon(QStyle::SP_DialogSaveButton));
    quickSaveButton->setToolTip(tr("Save settings"));
    quickSaveButton->setAccessibleName(tr("Save settings"));
    connect(quickSaveButton, &QToolButton::clicked, this, [this] {
        if (m_loadedPresetName.isEmpty())
        {
            m_presetMenuButton->showMenu();
        }
        else
        {
            savePresetNamed(m_loadedPresetName);
        }
    });
    caseRow->addWidget(quickSaveButton);
    findLayout->addLayout(caseRow);

    // Counter + log row.
    m_counterStart = new QSpinBox(this);
    m_counterStart->setRange(-2000000000, 2000000000);
    m_counterInterval = new QSpinBox(this);
    m_counterInterval->setRange(-1000000, 1000000);
    m_counterWidth = new QSpinBox(this);
    m_counterWidth->setRange(0, 12);
    m_logCheck = new QCheckBox(tr("Log renames to:"), this);
    m_logFileEdit = new QLineEdit(this);
    m_logFileEdit->setPlaceholderText(QStringLiteral("rename.log"));
    m_logAppendCheck = new QCheckBox(tr("Append"), this);
    m_logCheck->setVisible(false);
    m_logFileEdit->setVisible(false);
    m_logAppendCheck->setVisible(false);
    // Log-to-file controls have no TC counterpart: the widgets stay
    // created (preset JSON round-trip) but are not laid out; the session
    // log is available via the Result list button instead.
    auto* counterBlock = new QWidget(this);
    auto* counterLayout = new QVBoxLayout(counterBlock);
    counterLayout->setContentsMargins(0, 0, 0, 0);
    counterLayout->addWidget(new QLabel(tr("Define counter [C]"), counterBlock));
    auto* counterForm = new QFormLayout();
    counterForm->addRow(tr("Start at:"), m_counterStart);
    counterForm->addRow(tr("Step by:"), m_counterInterval);
    counterForm->addRow(tr("Digits:"), m_counterWidth);
    counterLayout->addLayout(counterForm);
    counterLayout->addStretch(1);

    m_model = new MultiRenameModel(this);
    m_table = new QTableView(this);
    m_table->setModel(m_model);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    m_table->setAlternatingRowColors(true);
    m_table->verticalHeader()->hide();
    m_table->horizontalHeader()->setSectionResizeMode(MultiRenameModel::OldNameColumn, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(MultiRenameModel::ExtColumn, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(MultiRenameModel::NewNameColumn, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(MultiRenameModel::SizeColumn, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(MultiRenameModel::DateColumn, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(MultiRenameModel::LocationColumn, QHeaderView::Stretch);

    m_presetCombo->setAccessibleName(tr("Rename preset"));
    m_nameMaskEdit->setAccessibleName(tr("File name mask"));
    m_nameStyleCombo->setAccessibleName(tr("File name case style"));
    m_extMaskEdit->setAccessibleName(tr("Extension mask"));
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
        ok->setText(tr("Start"));
        ok->setDefault(true);
    }
    if (QPushButton* cancel = m_buttons->button(QDialogButtonBox::Cancel))
    {
        cancel->setText(tr("Close"));
    }
    m_undoButton = m_buttons->addButton(tr("Undo"), QDialogButtonBox::ActionRole);
    m_undoButton->setEnabled(false);
    m_resultButton = m_buttons->addButton(tr("Result list"), QDialogButtonBox::ActionRole);
    m_resultButton->setEnabled(false);
    connect(m_resultButton, &QPushButton::clicked, this, &MultiRenameDialog::showResultList);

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
    connect(m_findEdit, &QComboBox::currentTextChanged, this, markChanged);
    connect(m_replaceEdit, &QComboBox::currentTextChanged, this, markChanged);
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
    auto* topRow = new QHBoxLayout();
    topRow->addWidget(nameBlock, 3);
    topRow->addWidget(extBlock, 1);
    topRow->addWidget(findBlock, 2);
    topRow->addWidget(counterBlock, 1);
    topRow->addWidget(m_presetMenuButton);
    layout->addLayout(topRow);
    layout->addWidget(m_table, 1);
    layout->addWidget(m_progress);
    auto* bottomRow = new QHBoxLayout();
    bottomRow->addWidget(m_statusLabel, 1);
    auto* refreshPreviewButton = new QToolButton(this);
    refreshPreviewButton->setIcon(style()->standardIcon(QStyle::SP_BrowserReload));
    refreshPreviewButton->setToolTip(tr("Refresh preview"));
    refreshPreviewButton->setAccessibleName(tr("Refresh preview"));
    connect(refreshPreviewButton, &QToolButton::clicked, this, [this] {
        m_previewTimer->stop();
        refreshPreview();
    });
    bottomRow->addWidget(refreshPreviewButton);
    bottomRow->addWidget(m_buttons);
    layout->addLayout(bottomRow);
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
    m_hasRun = false;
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
    preset.extStyle = preset.nameStyle; // TC single Upper/lowercase combo drives both
    preset.find = m_findEdit->currentText();
    preset.replace = m_replaceEdit->currentText();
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
    const QSignalBlocker blocker5(m_findEdit);
    const QSignalBlocker blocker6(m_replaceEdit);
    const QSignalBlocker blocker7(m_counterStart);
    const QSignalBlocker blocker8(m_counterInterval);
    const QSignalBlocker blocker9(m_counterWidth);
    m_loadingPreset = true;
    m_nameMaskEdit->setCurrentText(preset.nameMask);
    m_extMaskEdit->setCurrentText(preset.extMask);
    m_nameStyleCombo->setCurrentIndex(std::clamp(preset.nameStyle, 0, 4));
    m_findEdit->setCurrentText(preset.find);
    m_replaceEdit->setCurrentText(preset.replace);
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

bool MultiRenameDialog::loadPresetAt(int index)
{
    if (m_loadingPreset || index < 0 || index >= m_presets.size())
    {
        return false;
    }
    const QString& name = m_presets.at(index).name;
    if (name.compare(m_loadedPresetName, Qt::CaseInsensitive) == 0)
    {
        return true;
    }
    if (!confirmDiscardIfModified())
    {
        return false;
    }
    m_loadedPresetName = name;
    applyPresetToControls(m_presets.at(index));
    m_presetDirty = false;
    m_manualNames.clear();
    Settings::instance().setValue(QStringLiteral("multiRename/lastPresetV1"), name);
    schedulePreview();
    return true;
}

void MultiRenameDialog::onPresetSelected(int index)
{
    if (m_loadingPreset || index < 0 || index >= m_presets.size())
    {
        return;
    }
    if (!loadPresetAt(index))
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
    }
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
        // External WDX plugins. Plugin and field names are matched
        // case-insensitively (PluginManager::wdxHost() and the field list
        // lookup); the host and field indices are cached per preview pass.
        return resolveWdxField(path, plugin, body.mid(dot + 1));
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

QString MultiRenameDialog::resolveWdxField(const QString& path, const QString& plugin,
                                           const QString& field) const
{
    // Optional DC-style "{unit}" suffix (e.g. field{1} selects a secondary
    // unit); the mask engine normalizes Plugin(name).Field{unit} and drops
    // the unit, so this only catches expressions given with the suffix.
    QString fieldName = field.trimmed();
    int unit = 0;
    const qsizetype brace = fieldName.indexOf(u'{');
    if (brace >= 0)
    {
        const qsizetype close = fieldName.indexOf(u'}', brace + 1);
        const QString unitText = (close >= 0 ? fieldName.mid(brace + 1, close - brace - 1)
                                             : fieldName.mid(brace + 1))
                                     .trimmed();
        bool ok = false;
        const int parsed = unitText.toInt(&ok);
        if (ok && parsed >= 0)
        {
            unit = parsed;
        }
        fieldName = fieldName.left(brace).trimmed();
    }
    if (fieldName.isEmpty())
    {
        return {};
    }

    const QString pluginKey = plugin.trimmed().toLower();
    const QString fieldKey = fieldName.toLower();
    win::PluginManager& manager = win::sharedPluginManager();
    auto it = m_wdxLookupCache.find(pluginKey);
    if (it == m_wdxLookupCache.end())
    {
        WdxPluginLookup entry;
        entry.host = manager.wdxHost(plugin); // case-insensitive match
        if (entry.host != nullptr)
        {
            const QList<win::WdxField> fields = entry.host->supportedFields();
            for (qsizetype i = 0; i < fields.size(); ++i)
            {
                const QString nameKey = fields.at(i).name.trimmed().toLower();
                if (!nameKey.isEmpty() && !entry.fieldIndex.contains(nameKey))
                {
                    entry.fieldIndex.insert(nameKey, static_cast<int>(i));
                }
            }
        }
        // A resolved plugin with no field stays cached as a miss (host is
        // kept so a later field hit in the same pass skips re-enumeration).
        it = m_wdxLookupCache.insert(pluginKey, entry);
    }
    win::WdxPluginHost* const host = it->host;
    if (host == nullptr)
    {
        return {};
    }
    const int fieldIndex = it->fieldIndex.value(fieldKey, -1);
    if (fieldIndex < 0)
    {
        return {};
    }
    const auto value = host->valueForFile(path, fieldIndex, unit);
    // Errors (ft_fieldempty, ft_fileerror, ft_ondemand, ...) resolve to an
    // empty string, like the built-in EXIF/AudioInfo providers; the preview
    // and name validation report the resulting name instead of plugin text.
    if (!value)
    {
        return {};
    }
    return formatWdxValue(*value);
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

    // Hosts/field indices are cached only for this pass: clear first so a
    // plugin reload (unloadAll()/enable/remove) can never leave a dangling
    // WdxPluginHost pointer in the cache.
    m_wdxLookupCache.clear();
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
        row.oldExt = fc::extensionOf(entry.name).toString();
        row.size = entry.size;
        row.isDirectory = entry.isDirectory;
        row.date = entry.modified;
        row.location = QDir::toNativeSeparators(QFileInfo(entry.path).dir().path());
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
    else if (!m_hasRun)
    {
        m_statusLabel->setText(tr("Please press 'Start' to start renaming!"));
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
    if (m_resultButton != nullptr)
    {
        m_resultButton->setEnabled(!m_busy && !m_logLines.isEmpty());
    }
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

void MultiRenameDialog::showResultList()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Result list"));
    dialog.resize(560, 360);
    auto* layout = new QVBoxLayout(&dialog);
    auto* edit = new QPlainTextEdit(&dialog);
    edit->setReadOnly(true);
    edit->setPlainText(m_logLines.join(u'\n'));
    layout->addWidget(edit, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::accept);
    layout->addWidget(buttons);
    dialog.exec();
}

void MultiRenameDialog::startQueue(QList<RenameOp> ops, bool undo)
{
    m_hasRun = true;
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
        cancel->setText(busy ? tr("Stop") : tr("Close"));
    }
    if (!busy)
    {
        m_subsCheck->setEnabled(m_regexCheck->isChecked());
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
