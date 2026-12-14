#include "fcui/ToolbarEditorDialog.h"

#include "fcui/IconPickerDialog.h"
#include "fcui/ToolbarTcBar.h"
#include "fcui/ToolbarDcBar.h"
#include "fcwin/IconLibrary.h"

#include <QAbstractItemModel>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <QtAlgorithms>

#include <functional>

namespace fc {
namespace {

void setComboData(QComboBox* combo, const QVariant& data)
{
    const int index = combo->findData(data);
    combo->setCurrentIndex(index >= 0 ? index : 0);
}

QStringList trimmedLines(const QString& text)
{
    QStringList lines;
    for (const QString& line : text.split(u'\n', Qt::SkipEmptyParts)) {
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty()) {
            lines.append(trimmed);
        }
    }
    return lines;
}

}  // namespace

ToolbarEditorDialog::ToolbarEditorDialog(const QStringList& knownActionIds, QWidget* parent,
                                         const QHash<QString, QString>& actionCategories)
    : QDialog(parent), m_knownActionIds(knownActionIds), m_knownActionCategories(actionCategories)
{
    setWindowTitle(tr("Toolbar Editor"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    buildUi();

    if (QFileInfo::exists(ToolbarDefinitions::filePath())) {
        m_toolbars = ToolbarDefinitions::load();
    } else {
        m_toolbars = ToolbarDefinitions::defaultMainToolbar();
    }
    m_currentIndex = m_toolbars.isEmpty() ? -1 : 0;
    refreshToolbarList();
    m_previewEnabled = true;
    resize(780, 540);
}

void ToolbarEditorDialog::buildUi()
{
    auto* outerLayout = new QVBoxLayout(this);

    auto* mainLayout = new QHBoxLayout();
    outerLayout->addLayout(mainLayout, 1);

    // Left: toolbar list and toolbar-level actions.
    auto* leftLayout = new QVBoxLayout();
    mainLayout->addLayout(leftLayout);
    leftLayout->addWidget(new QLabel(tr("Toolbars:"), this));
    m_toolbarList = new QListWidget(this);
    leftLayout->addWidget(m_toolbarList, 1);

    auto* addToolbarButton = new QPushButton(tr("Add Toolbar"), this);
    auto* addDriveBarButton = new QPushButton(tr("Add Drive Bar"), this);
    m_deleteToolbarButton = new QPushButton(tr("Delete Toolbar"), this);
    m_renameToolbarButton = new QPushButton(tr("Rename..."), this);
    m_duplicateToolbarButton = new QPushButton(tr("Duplicate"), this);
    leftLayout->addWidget(addToolbarButton);
    leftLayout->addWidget(addDriveBarButton);
    leftLayout->addWidget(m_deleteToolbarButton);
    leftLayout->addWidget(m_renameToolbarButton);
    leftLayout->addWidget(m_duplicateToolbarButton);

    // Right: buttons of the selected toolbar, then its settings.
    auto* rightLayout = new QVBoxLayout();
    mainLayout->addLayout(rightLayout, 1);
    rightLayout->addWidget(new QLabel(tr("Buttons:"), this));
    m_buttonList = new QListWidget(this);
    m_buttonList->setDragDropMode(QAbstractItemView::InternalMove);
    m_buttonList->setDefaultDropAction(Qt::MoveAction);
    rightLayout->addWidget(m_buttonList, 1);
    connect(m_buttonList->model(), &QAbstractItemModel::rowsMoved, this,
            [this](const QModelIndex&, int, int, const QModelIndex&, int destRow) {
                reorderButtonsFromList(destRow);
            });

    m_addActionButton = new QPushButton(tr("Add Action..."), this);
    m_addProgramButton = new QPushButton(tr("Add Program..."), this);
    m_addScriptButton = new QPushButton(tr("Add Script..."), this);
    m_addSeparatorButton = new QPushButton(tr("Add Separator"), this);
    m_addSubmenuButton = new QPushButton(tr("Add Submenu..."), this);
    m_editButtonButton = new QPushButton(tr("Edit..."), this);
    m_deleteButtonButton = new QPushButton(tr("Delete Button"), this);
    m_duplicateButtonButton = new QPushButton(tr("Duplicate"), this);
    m_moveUpButton = new QPushButton(tr("Move Up"), this);
    m_moveDownButton = new QPushButton(tr("Move Down"), this);

    auto* buttonRow1 = new QHBoxLayout();
    buttonRow1->addWidget(m_addActionButton);
    buttonRow1->addWidget(m_addProgramButton);
    buttonRow1->addWidget(m_addScriptButton);
    buttonRow1->addWidget(m_addSeparatorButton);
    buttonRow1->addStretch(1);
    auto* buttonRow2 = new QHBoxLayout();
    buttonRow2->addWidget(m_addSubmenuButton);
    buttonRow2->addWidget(m_editButtonButton);
    buttonRow2->addWidget(m_deleteButtonButton);
    buttonRow2->addWidget(m_duplicateButtonButton);
    buttonRow2->addStretch(1);
    auto* searchReplaceButton = new QPushButton(tr("Search & Replace..."), this);
    m_searchReplaceButton = searchReplaceButton;
    auto* buttonRow3 = new QHBoxLayout();
    buttonRow3->addWidget(m_moveUpButton);
    buttonRow3->addWidget(m_moveDownButton);
    buttonRow3->addWidget(searchReplaceButton);
    buttonRow3->addStretch(1);
    connect(searchReplaceButton, &QPushButton::clicked, this, [this] {
        const int index = currentToolbarIndex();
        if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives)
        {
            return;
        }
        commitSettings();
        const int count = searchReplaceInToolbar(this, m_toolbars[index]);
        if (count > 0)
        {
            refreshButtonList();
            QMessageBox::information(this, tr("Search & Replace"),
                                     tr("%n replacement(s) made.", nullptr, count));
        }
    });
    rightLayout->addLayout(buttonRow1);
    rightLayout->addLayout(buttonRow2);
    rightLayout->addLayout(buttonRow3);

    auto* settingsBox = new QGroupBox(tr("Toolbar Settings"), this);
    auto* settingsForm = new QFormLayout(settingsBox);
    rightLayout->addWidget(settingsBox);

    m_positionCombo = new QComboBox(settingsBox);
    m_positionCombo->addItem(tr("Top"), QStringLiteral("top"));
    m_positionCombo->addItem(tr("Bottom"), QStringLiteral("bottom"));
    m_positionCombo->addItem(tr("Left"), QStringLiteral("left"));
    m_positionCombo->addItem(tr("Right"), QStringLiteral("right"));
    m_positionCombo->addItem(tr("Between panels"), QStringLiteral("middle"));
    settingsForm->addRow(tr("Position:"), m_positionCombo);

    m_iconSizeCombo = new QComboBox(settingsBox);
    m_iconSizeCombo->addItem(tr("Auto"), 0);
    m_iconSizeCombo->addItem(QStringLiteral("16"), 16);
    m_iconSizeCombo->addItem(QStringLiteral("24"), 24);
    m_iconSizeCombo->addItem(QStringLiteral("32"), 32);
    m_iconSizeCombo->addItem(QStringLiteral("48"), 48);
    settingsForm->addRow(tr("Icon size:"), m_iconSizeCombo);

    m_buttonSizeCombo = new QComboBox(settingsBox);
    m_buttonSizeCombo->addItem(tr("Auto"), 0);
    for (int size : {20, 24, 28, 32, 40, 48, 64})
    {
        m_buttonSizeCombo->addItem(QString::number(size), size);
    }
    settingsForm->addRow(tr("Button size:"), m_buttonSizeCombo);

    m_textModeCombo = new QComboBox(settingsBox);
    m_textModeCombo->addItem(tr("Icon only"), 0);
    m_textModeCombo->addItem(tr("Beside icon"), 1);
    m_textModeCombo->addItem(tr("Under icon"), 2);
    settingsForm->addRow(tr("Text:"), m_textModeCombo);

    m_visibleCheck = new QCheckBox(tr("Visible"), settingsBox);
    settingsForm->addRow(QString(), m_visibleCheck);

    m_breakBeforeCheck = new QCheckBox(tr("New row (stack below previous bar on this edge)"), settingsBox);
    settingsForm->addRow(QString(), m_breakBeforeCheck);
    m_flatCheck = new QCheckBox(tr("Flat buttons"), settingsBox);
    settingsForm->addRow(QString(), m_flatCheck);
    m_reportErrorsCheck = new QCheckBox(tr("Report launch failures"), settingsBox);
    settingsForm->addRow(QString(), m_reportErrorsCheck);
    m_movableCheck = new QCheckBox(tr("Movable (drag to reposition)"), settingsBox);
    settingsForm->addRow(QString(), m_movableCheck);
    m_floatableCheck = new QCheckBox(tr("Floatable (detachable palette)"), settingsBox);
    settingsForm->addRow(QString(), m_floatableCheck);

    auto* importTcButton = new QPushButton(tr("Import TC .BAR..."), this);
    auto* exportTcButton = new QPushButton(tr("Export first toolbar to TC .BAR..."), this);
    auto* importDcButton = new QPushButton(tr("Import DC .toolbar..."), this);
    auto* exportDcButton = new QPushButton(tr("Export first toolbar to DC .toolbar..."), this);
    auto* tcBarRow = new QHBoxLayout();
    tcBarRow->addWidget(importTcButton);
    tcBarRow->addWidget(exportTcButton);
    tcBarRow->addWidget(importDcButton);
    tcBarRow->addWidget(exportDcButton);
    tcBarRow->addStretch(1);
    outerLayout->addLayout(tcBarRow);
    connect(importTcButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Import Total Commander Button Bar"), QString(),
            tr("Total Commander bars (*.bar);;wincmd.ini (wincmd.ini);;All Files (*.*)"));
        if (path.isEmpty())
        {
            return;
        }
        const TcBarImportResult result = importTcBarFile(path);
        if (result.toolbars.isEmpty())
        {
            QMessageBox::warning(this, tr("Import .BAR"),
                                 tr("No toolbars could be imported from:\n%1\n\n%2")
                                     .arg(path, result.warnings.join(u'\n')));
            return;
        }
        commitSettings();
        const int firstImported = m_toolbars.size();
        for (ToolbarDef imported : result.toolbars)
        {
            imported.name = uniqueToolbarName(imported.name);
            imported.breakBefore = true;
            m_toolbars.append(imported);
        }
        m_currentIndex = firstImported;
        refreshToolbarList();
    });
    connect(exportTcButton, &QPushButton::clicked, this, [this] {
        commitSettings();
        if (m_toolbars.isEmpty())
        {
            QMessageBox::warning(this, tr("Export .BAR"), tr("There is no toolbar to export."));
            return;
        }
        const QString path = QFileDialog::getSaveFileName(
            this, tr("Export Total Commander Button Bar"), QStringLiteral("exported.BAR"),
            tr("Total Commander bars (*.bar);;All Files (*.*)"));
        if (path.isEmpty())
        {
            return;
        }
        QString error;
        if (exportTcBarFile(m_toolbars, path, &error))
        {
            QMessageBox::information(this, tr("Export .BAR"), tr("Exported to:\n%1").arg(path));
        }
        else
        {
            QMessageBox::warning(this, tr("Export .BAR"), error);
        }
    });

    connect(importDcButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Import Double Commander Toolbar"), QString(),
            tr("Double Commander toolbars (*.toolbar);;DC configuration (doublecmd.xml);;All Files (*.*)"));
        if (path.isEmpty())
        {
            return;
        }
        const DcBarImportResult result = importDcToolbarFile(path);
        if (result.toolbars.isEmpty())
        {
            QMessageBox::warning(this, tr("Import .toolbar"),
                                 tr("No toolbar could be imported from:\n%1\n\n%2")
                                     .arg(path, result.warnings.join(u'\n')));
            return;
        }
        commitSettings();
        const int firstImported = m_toolbars.size();
        for (ToolbarDef imported : result.toolbars)
        {
            imported.name = uniqueToolbarName(imported.name);
            imported.breakBefore = true;
            m_toolbars.append(imported);
        }
        if (!result.warnings.isEmpty())
        {
            QMessageBox::information(this, tr("Import .toolbar"),
                                     tr("Imported with warnings:\n%1").arg(result.warnings.join(u'\n')));
        }
        m_currentIndex = firstImported;
        refreshToolbarList();
    });
    connect(exportDcButton, &QPushButton::clicked, this, [this] {
        commitSettings();
        if (m_toolbars.isEmpty())
        {
            QMessageBox::warning(this, tr("Export .toolbar"), tr("There is no toolbar to export."));
            return;
        }
        const QString path = QFileDialog::getSaveFileName(
            this, tr("Export Double Commander Toolbar"), QStringLiteral("exported.toolbar"),
            tr("Double Commander toolbars (*.toolbar);;All Files (*.*)"));
        if (path.isEmpty())
        {
            return;
        }
        QString error;
        if (exportDcToolbarFile(m_toolbars, path, &error))
        {
            QMessageBox::information(this, tr("Export .toolbar"), tr("Exported to:\n%1").arg(path));
        }
        else
        {
            QMessageBox::warning(this, tr("Export .toolbar"), error);
        }
    });

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    outerLayout->addWidget(buttons);

    connect(m_toolbarList, &QListWidget::currentRowChanged, this, [this](int row) {
        if (m_loading) {
            return;
        }
        commitSettings();
        m_currentIndex = row;
        loadSettingsForCurrent();
    });
    connect(m_positionCombo, &QComboBox::currentIndexChanged, this, [this](int) { commitSettings(); });
    connect(m_iconSizeCombo, &QComboBox::currentIndexChanged, this, [this](int) { commitSettings(); });
    connect(m_buttonSizeCombo, &QComboBox::currentIndexChanged, this, [this](int) { commitSettings(); });
    connect(m_textModeCombo, &QComboBox::currentIndexChanged, this, [this](int) { commitSettings(); });
    connect(m_visibleCheck, &QCheckBox::toggled, this, [this](bool) { commitSettings(); });
    connect(m_breakBeforeCheck, &QCheckBox::toggled, this, [this](bool) { commitSettings(); });
    connect(m_flatCheck, &QCheckBox::toggled, this, [this](bool) { commitSettings(); });
    connect(m_reportErrorsCheck, &QCheckBox::toggled, this, [this](bool) { commitSettings(); });
    connect(m_movableCheck, &QCheckBox::toggled, this, [this](bool) { commitSettings(); });
    connect(m_floatableCheck, &QCheckBox::toggled, this, [this](bool) { commitSettings(); });

    connect(m_buttonList, &QListWidget::currentRowChanged, this, [this](int row) {
        const int toolbarIndex = currentToolbarIndex();
        const int count = toolbarIndex >= 0 ? m_toolbars.at(toolbarIndex).buttons.size() : 0;
        const bool hasSelection = row >= 0 && row < count;
        m_editButtonButton->setEnabled(hasSelection);
        m_deleteButtonButton->setEnabled(hasSelection);
        m_duplicateButtonButton->setEnabled(hasSelection);
        m_moveUpButton->setEnabled(hasSelection && row > 0);
        m_moveDownButton->setEnabled(hasSelection && row + 1 < count);
    });
    connect(m_buttonList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) { editSelectedButton(); });

    connect(addToolbarButton, &QPushButton::clicked, this, [this] {
        commitSettings();
        ToolbarDef def;
        def.name = uniqueToolbarName(tr("New Toolbar"));
        def.breakBefore = true; // new bars stack below the previous one by default
        m_toolbars.append(def);
        m_currentIndex = m_toolbars.size() - 1;
        refreshToolbarList();
    });
    connect(addDriveBarButton, &QPushButton::clicked, this, [this] {
        commitSettings();
        for (const ToolbarDef& def : m_toolbars)
        {
            if (def.dynamicDrives)
            {
                QMessageBox::information(this, tr("Add Drive Bar"),
                                         tr("A drive bar toolbar already exists."));
                return;
            }
        }
        ToolbarDef def;
        def.name = uniqueToolbarName(tr("Drives"));
        def.dynamicDrives = true;
        def.position = QStringLiteral("top");
        def.textMode = 1;
        def.breakBefore = true;
        def.visible = true;
        m_toolbars.append(def);
        m_currentIndex = m_toolbars.size() - 1;
        refreshToolbarList();
    });
    connect(m_deleteToolbarButton, &QPushButton::clicked, this, [this] {
        const int index = currentToolbarIndex();
        if (index < 0) {
            return;
        }
        const QString name = m_toolbars.at(index).name;
        const auto answer = QMessageBox::question(this, tr("Delete Toolbar"), tr("Delete toolbar \"%1\"?").arg(name));
        if (answer != QMessageBox::Yes) {
            return;
        }
        m_toolbars.removeAt(index);
        m_currentIndex = m_toolbars.isEmpty() ? -1 : qMin(index, m_toolbars.size() - 1);
        refreshToolbarList();
    });
    connect(m_renameToolbarButton, &QPushButton::clicked, this, [this] {
        const int index = currentToolbarIndex();
        if (index < 0) {
            return;
        }
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Rename Toolbar"), tr("Name:"), QLineEdit::Normal,
                                                   m_toolbars.at(index).name, &ok);
        if (!ok || name.trimmed().isEmpty()) {
            return;
        }
        for (int i = 0; i < m_toolbars.size(); ++i) {
            if (i != index && m_toolbars.at(i).name.compare(name.trimmed(), Qt::CaseInsensitive) == 0) {
                QMessageBox::warning(this, tr("Rename Toolbar"),
                                     tr("A toolbar named \"%1\" already exists.").arg(name.trimmed()));
                return;
            }
        }
        m_toolbars[index].name = name.trimmed();
        refreshToolbarList();
    });
    connect(m_duplicateToolbarButton, &QPushButton::clicked, this, [this] {
        const int index = currentToolbarIndex();
        if (index < 0) {
            return;
        }
        if (m_toolbars.at(index).dynamicDrives) {
            return; // a drive bar is unique; do not duplicate it
        }
        commitSettings();
        ToolbarDef copy = m_toolbars.at(index);
        copy.name = uniqueToolbarName(QStringLiteral("%1 %2").arg(copy.name, tr("Copy")));
        copy.breakBefore = true;
        m_toolbars.insert(index + 1, copy);
        m_currentIndex = index + 1;
        refreshToolbarList();
    });

    connect(m_addActionButton, &QPushButton::clicked, this, [this] { addActionButton(); });
    connect(m_addProgramButton, &QPushButton::clicked, this, [this] { addProgramButton(); });
    connect(m_addScriptButton, &QPushButton::clicked, this, [this] { addScriptButton(); });
    connect(m_addSeparatorButton, &QPushButton::clicked, this, [this] {
        ToolbarButtonDef def;
        def.type = ToolbarButtonType::Separator;
        insertButton(def);
    });
    connect(m_addSubmenuButton, &QPushButton::clicked, this, [this] { addSubmenuButton(); });
    connect(m_editButtonButton, &QPushButton::clicked, this, [this] { editSelectedButton(); });
    connect(m_deleteButtonButton, &QPushButton::clicked, this, [this] { deleteSelectedButton(); });
    connect(m_duplicateButtonButton, &QPushButton::clicked, this, [this] { duplicateSelectedButton(); });
    connect(m_moveUpButton, &QPushButton::clicked, this, [this] { moveSelectedButton(-1); });
    connect(m_moveDownButton, &QPushButton::clicked, this, [this] { moveSelectedButton(1); });

    // Connect to the Save button itself rather than accepted(): whether a
    // Save-role button emits accepted() has varied, clicked() has not.
    if (QPushButton* saveButton = buttons->button(QDialogButtonBox::Save)) {
        connect(saveButton, &QPushButton::clicked, this, [this] {
            if (saveToFile()) {
                accept();
            }
        });
    }
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

int ToolbarEditorDialog::currentToolbarIndex() const
{
    return m_currentIndex;
}

bool ToolbarEditorDialog::currentToolbarIsDynamic() const
{
    const int index = currentToolbarIndex();
    return index >= 0 && index < m_toolbars.size() && m_toolbars.at(index).dynamicDrives;
}

void ToolbarEditorDialog::commitSettings()
{
    if (m_loading) {
        return;
    }
    const int index = currentToolbarIndex();
    if (index < 0 || index >= m_toolbars.size()) {
        return;
    }
    ToolbarDef& def = m_toolbars[index];
    const QString position = m_positionCombo->currentData().toString();
    if (!position.isEmpty()) {
        def.position = position;
    }
    def.iconSize = m_iconSizeCombo->currentData().toInt();
    def.buttonSize = m_buttonSizeCombo->currentData().toInt();
    def.textMode = m_textModeCombo->currentData().toInt();
    def.visible = m_visibleCheck->isChecked();
    def.breakBefore = m_breakBeforeCheck->isChecked();
    def.flat = m_flatCheck->isChecked();
    def.reportErrors = m_reportErrorsCheck->isChecked();
    def.movable = m_movableCheck->isChecked();
    def.floatable = m_floatableCheck->isChecked();
    if (m_previewEnabled)
    {
        emit previewChanged(m_toolbars);
    }
}

void ToolbarEditorDialog::loadSettingsForCurrent()
{
    m_loading = true;
    const int index = currentToolbarIndex();
    const bool hasToolbar = index >= 0 && index < m_toolbars.size();
    m_positionCombo->setEnabled(hasToolbar);
    m_iconSizeCombo->setEnabled(hasToolbar);
    m_buttonSizeCombo->setEnabled(hasToolbar);
    m_textModeCombo->setEnabled(hasToolbar);
    m_visibleCheck->setEnabled(hasToolbar);
    m_breakBeforeCheck->setEnabled(hasToolbar);
    m_flatCheck->setEnabled(hasToolbar);
    m_reportErrorsCheck->setEnabled(hasToolbar);
    m_movableCheck->setEnabled(hasToolbar);
    m_floatableCheck->setEnabled(hasToolbar);
    m_deleteToolbarButton->setEnabled(hasToolbar);
    m_renameToolbarButton->setEnabled(hasToolbar);
    m_duplicateToolbarButton->setEnabled(hasToolbar && !currentToolbarIsDynamic());
    if (hasToolbar) {
        const ToolbarDef& def = m_toolbars.at(index);
        setComboData(m_positionCombo, def.position);
        setComboData(m_iconSizeCombo, def.iconSize);
        setComboData(m_buttonSizeCombo, def.buttonSize);
        setComboData(m_textModeCombo, def.textMode);
        m_visibleCheck->setChecked(def.visible);
        m_breakBeforeCheck->setChecked(def.breakBefore);
        m_flatCheck->setChecked(def.flat);
        m_reportErrorsCheck->setChecked(def.reportErrors);
        m_movableCheck->setChecked(def.movable);
        m_floatableCheck->setChecked(def.floatable);
    }
    m_loading = false;
    refreshButtonList();
}

void ToolbarEditorDialog::refreshToolbarList()
{
    m_loading = true;
    m_toolbarList->clear();
    for (const ToolbarDef& def : m_toolbars) {
        m_toolbarList->addItem(def.name.isEmpty() ? tr("(unnamed)") : def.name);
    }
    int row = m_currentIndex;
    if (!m_toolbars.isEmpty()) {
        row = qBound(0, row, m_toolbars.size() - 1);
    } else {
        row = -1;
    }
    m_toolbarList->setCurrentRow(row);
    m_currentIndex = row;
    m_loading = false;
    loadSettingsForCurrent();
}

void ToolbarEditorDialog::refreshButtonList()
{
    m_buttonList->clear();
    const int index = currentToolbarIndex();
    const bool hasToolbar = index >= 0 && index < m_toolbars.size();
    const bool isDynamic = hasToolbar && m_toolbars.at(index).dynamicDrives;
    // A drive bar's buttons are generated from the mounted drives by
    // ToolbarHost; they are not stored in the definition and must not be
    // edited here.
    if (hasToolbar && !isDynamic) {
        const QList<ToolbarButtonDef>& buttons = m_toolbars.at(index).buttons;
        for (int buttonIndex = 0; buttonIndex < buttons.size(); ++buttonIndex) {
            auto* item = new QListWidgetItem(buttonDisplayText(buttons.at(buttonIndex)), m_buttonList);
            item->setData(Qt::UserRole, buttonIndex);
        }
    }
    const bool canEditButtons = hasToolbar && !isDynamic;
    m_addActionButton->setEnabled(canEditButtons);
    m_addProgramButton->setEnabled(canEditButtons);
    m_addScriptButton->setEnabled(canEditButtons);
    m_addSeparatorButton->setEnabled(canEditButtons);
    m_addSubmenuButton->setEnabled(canEditButtons);
    m_searchReplaceButton->setEnabled(canEditButtons);
    m_buttonList->setDragDropMode(canEditButtons ? QAbstractItemView::InternalMove
                                                : QAbstractItemView::NoDragDrop);
    m_editButtonButton->setEnabled(false);
    m_deleteButtonButton->setEnabled(false);
    m_duplicateButtonButton->setEnabled(false);
    m_moveUpButton->setEnabled(false);
    m_moveDownButton->setEnabled(false);
    if (m_previewEnabled && !m_loading)
    {
        emit previewChanged(m_toolbars);
    }
}

QString ToolbarEditorDialog::buttonDisplayText(const ToolbarButtonDef& def) const
{
    QString main;
    QString type;
    switch (def.type) {
    case ToolbarButtonType::Action:
        main = !def.label.isEmpty() ? def.label : (!def.id.isEmpty() ? def.id : tr("(no id)"));
        type = tr("Action");
        break;
    case ToolbarButtonType::Program:
        main = !def.label.isEmpty() ? def.label
                                    : (!def.command.isEmpty() ? QFileInfo(def.command).fileName() : tr("(no command)"));
        type = tr("Program");
        break;
    case ToolbarButtonType::Script:
        main = !def.label.isEmpty() ? def.label
                                    : (!def.command.isEmpty() ? QFileInfo(def.command).fileName() : tr("(no script)"));
        type = tr("Script");
        break;
    case ToolbarButtonType::Separator:
        return def.separatorStyle == 1 ? tr("Space")
               : def.separatorStyle == 2 ? tr("Line break")
                                         : tr("Separator");
    case ToolbarButtonType::Submenu:
        main = !def.label.isEmpty() ? def.label : tr("Submenu");
        type = tr("Submenu");
        break;
    }
    return QStringLiteral("%1  [%2]").arg(main, type);
}

QString ToolbarEditorDialog::uniqueToolbarName(const QString& wanted) const
{
    const QString base = wanted.trimmed().isEmpty() ? tr("New Toolbar") : wanted.trimmed();
    QString candidate = base;
    int suffix = 2;
    while (true) {
        bool taken = false;
        for (const ToolbarDef& def : m_toolbars) {
            if (def.name.compare(candidate, Qt::CaseInsensitive) == 0) {
                taken = true;
                break;
            }
        }
        if (!taken) {
            return candidate;
        }
        candidate = QStringLiteral("%1 (%2)").arg(base).arg(suffix++);
    }
}

void ToolbarEditorDialog::insertButton(const ToolbarButtonDef& def)
{
    const int index = currentToolbarIndex();
    if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives) {
        return;
    }
    commitSettings();
    ToolbarDef& toolbar = m_toolbars[index];
    const int row = m_buttonList->currentRow();
    const int insertAt = row >= 0 && row < toolbar.buttons.size() ? row + 1 : toolbar.buttons.size();
    toolbar.buttons.insert(insertAt, def);
    refreshButtonList();
    m_buttonList->setCurrentRow(insertAt);
}

bool ToolbarEditorDialog::editActionDef(ToolbarButtonDef& def)
{
    return editActionButton(this, def, m_knownActionIds, m_knownActionCategories);
}

bool ToolbarEditorDialog::editActionButton(QWidget* parent, ToolbarButtonDef& def,
                                           const QStringList& knownActionIds,
                                           const QHash<QString, QString>& actionCategories)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(tr("Action Button"));
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* categoryCombo = new QComboBox(&dialog);
    categoryCombo->addItem(tr("All categories"), QString());
    {
        QStringList categories;
        for (const QString& id : knownActionIds)
        {
            const QString category = actionCategories.value(id);
            if (!category.isEmpty() && !categories.contains(category))
            {
                categories.append(category);
            }
        }
        std::sort(categories.begin(), categories.end());
        for (const QString& category : categories)
        {
            categoryCombo->addItem(category, category);
        }
        const QString defCategory = actionCategories.value(def.id);
        if (!defCategory.isEmpty())
        {
            setComboData(categoryCombo, defCategory);
        }
    }
    auto* filterEdit = new QLineEdit(&dialog);
    filterEdit->setPlaceholderText(tr("Filter actions by id or caption text fragment..."));
    auto* idCombo = new QComboBox(&dialog);
    idCombo->setEditable(true);
    const auto rebuildIdItems = [idCombo, categoryCombo, filterEdit, &knownActionIds, &actionCategories, &def] {
        const QString category = categoryCombo->currentData().toString();
        const QString filter = filterEdit->text().trimmed().toLower();
        const QString previousText = idCombo->currentText();
        QStringList items;
        for (const QString& id : knownActionIds)
        {
            if (!category.isEmpty() && actionCategories.value(id) != category)
            {
                continue;
            }
            if (!filter.isEmpty() && !id.toLower().contains(filter))
            {
                continue;
            }
            items.append(id);
        }
        idCombo->clear();
        idCombo->addItems(items);
        if (!def.id.isEmpty() && items.contains(def.id))
        {
            idCombo->setCurrentText(def.id);
        }
        else if (!previousText.isEmpty())
        {
            idCombo->setCurrentText(previousText);
        }
        else if (!items.isEmpty())
        {
            idCombo->setCurrentIndex(0);
        }
    };
    rebuildIdItems();
    connect(categoryCombo, &QComboBox::currentIndexChanged, &dialog,
            [rebuildIdItems](int) { rebuildIdItems(); });
    connect(filterEdit, &QLineEdit::textChanged, &dialog,
            [rebuildIdItems](const QString&) { rebuildIdItems(); });
    auto* labelEdit = new QLineEdit(def.label, &dialog);
    labelEdit->setPlaceholderText(tr("Blank = the action's own text"));
    auto* tooltipEdit = new QLineEdit(def.tooltip, &dialog);
    tooltipEdit->setPlaceholderText(tr("Blank = the action's own tooltip"));
    auto* iconEdit = new QLineEdit(def.iconPath, &dialog);
    iconEdit->setPlaceholderText(tr("Blank = the action's own icon"));
    auto* pickIconButton = new QPushButton(tr("Pick Icon..."), &dialog);
    auto* iconIndexSpin = new QSpinBox(&dialog);
    iconIndexSpin->setRange(0, 100000);
    iconIndexSpin->setValue(def.iconIndex);
    iconIndexSpin->setToolTip(tr("Zero-based icon index for icon libraries (.icl/.dll/.exe/.ico)"));
    auto* iconPreview = new QLabel(&dialog);
    iconPreview->setFixedSize(32, 32);
    auto refreshIconPreview = [iconEdit, iconIndexSpin, iconPreview] {
        const QString path = iconEdit->text().trimmed();
        const int count = win::iconLibraryCount(path);
        if (count > 0)
        {
            iconIndexSpin->setMaximum(count - 1);
        }
        const QIcon icon = win::loadLibraryIcon(path, iconIndexSpin->value(), 32);
        iconPreview->setPixmap(icon.isNull() ? QPixmap{} : icon.pixmap(32, 32));
    };
    connect(iconEdit, &QLineEdit::textChanged, &dialog, refreshIconPreview);
    connect(iconIndexSpin, &QSpinBox::valueChanged, &dialog, refreshIconPreview);
    refreshIconPreview();
    auto* iconRow = new QWidget(&dialog);
    auto* iconRowLayout = new QHBoxLayout(iconRow);
    iconRowLayout->setContentsMargins(0, 0, 0, 0);
    iconRowLayout->addWidget(iconEdit, 1);
    iconRowLayout->addWidget(iconIndexSpin);
    iconRowLayout->addWidget(iconPreview);
    iconRowLayout->addWidget(pickIconButton);
    connect(pickIconButton, &QPushButton::clicked, &dialog, [iconEdit, iconIndexSpin, parent, &dialog] {
        IconPickerDialog picker(parent);
        picker.setSelection(iconEdit->text().trimmed(), iconIndexSpin->value());
        if (picker.exec() == QDialog::Accepted)
        {
            iconEdit->setText(QDir::toNativeSeparators(picker.iconPath()));
            iconIndexSpin->setValue(picker.iconIndex());
        }
    });

    auto* parametersEdit = new QPlainTextEdit(&dialog);
    parametersEdit->setPlaceholderText(
        tr("One parameter per line (placeholders %p %t %f %n expanded at click). "
           "Leave empty for plain actions."));
    parametersEdit->setPlainText(def.parameters.join(u'\n'));

    auto* hotkeyEdit = new QKeySequenceEdit(&dialog);
    hotkeyEdit->setKeySequence(QKeySequence(def.shortcut));
    auto* suggestTooltipButton = new QPushButton(tr("Suggest"), &dialog);
    connect(suggestTooltipButton, &QPushButton::clicked, &dialog,
            [labelEdit, tooltipEdit, parametersEdit] {
                QString base = tooltipEdit->text().trimmed();
                if (base.isEmpty())
                {
                    base = labelEdit->text().trimmed();
                }
                QStringList parts;
                if (!base.isEmpty())
                {
                    parts.append(base);
                }
                for (const QString& line : parametersEdit->toPlainText().split(u'\n', Qt::SkipEmptyParts))
                {
                    const QString trimmed = line.trimmed();
                    if (!trimmed.isEmpty())
                    {
                        parts.append(trimmed);
                    }
                }
                tooltipEdit->setText(parts.join(QStringLiteral(" | ")));
            });
    auto* tooltipRow = new QWidget(&dialog);
    auto* tooltipRowLayout = new QHBoxLayout(tooltipRow);
    tooltipRowLayout->setContentsMargins(0, 0, 0, 0);
    tooltipRowLayout->addWidget(tooltipEdit, 1);
    tooltipRowLayout->addWidget(suggestTooltipButton);

    auto* form = new QFormLayout(&dialog);
    form->addRow(tr("Category:"), categoryCombo);
    form->addRow(tr("Filter:"), filterEdit);
    form->addRow(tr("Action id:"), idCombo);
    form->addRow(tr("Label:"), labelEdit);
    form->addRow(tr("Icon:"), iconRow);
    form->addRow(tr("Parameters:"), parametersEdit);
    form->addRow(tr("Hotkey:"), hotkeyEdit);
    form->addRow(tr("Tooltip:"), tooltipRow);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&dialog, idCombo] {
        if (idCombo->currentText().trimmed().isEmpty()) {
            QMessageBox::warning(&dialog, tr("Action Button"), tr("An action id is required."));
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted) {
        return false;
    }
    def.type = ToolbarButtonType::Action;
    def.id = idCombo->currentText().trimmed();
    def.label = labelEdit->text().trimmed();
    def.iconPath = iconEdit->text().trimmed();
    def.iconIndex = iconIndexSpin->value();
    def.parameters = trimmedLines(parametersEdit->toPlainText());
    def.shortcut = hotkeyEdit->keySequence().toString();
    def.tooltip = tooltipEdit->text().trimmed();
    return true;
}

bool ToolbarEditorDialog::editProgramDef(ToolbarButtonDef& def)
{
    return editProgramButton(this, def);
}

bool ToolbarEditorDialog::editProgramButton(QWidget* parent, ToolbarButtonDef& def)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(tr("Program Button"));
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* labelEdit = new QLineEdit(def.label, &dialog);
    auto* commandEdit = new QLineEdit(def.command, &dialog);
    auto* browseCommandButton = new QPushButton(tr("Browse..."), &dialog);
    auto* commandRow = new QWidget(&dialog);
    auto* commandRowLayout = new QHBoxLayout(commandRow);
    commandRowLayout->setContentsMargins(0, 0, 0, 0);
    commandRowLayout->addWidget(commandEdit);
    commandRowLayout->addWidget(browseCommandButton);
    connect(browseCommandButton, &QPushButton::clicked, &dialog, [commandEdit, parent] {
        const QString path =
            QFileDialog::getOpenFileName(parent, tr("Select Program"), QFileInfo(commandEdit->text()).absolutePath(),
                                         tr("Programs (*.exe *.bat *.cmd *.com);;All Files (*.*)"));
        if (!path.isEmpty()) {
            commandEdit->setText(QDir::toNativeSeparators(path));
        }
    });

    auto* argumentsEdit = new QPlainTextEdit(&dialog);
    argumentsEdit->setPlaceholderText(tr(
        "One argument per line. Placeholders: %p active panel, %t other panel, %n selected files, %f first selected"));
    argumentsEdit->setPlainText(def.arguments.join(u'\n'));
    auto* iconEdit = new QLineEdit(def.iconPath, &dialog);
    auto* browseIconButton = new QPushButton(tr("Pick Icon..."), &dialog);
    auto* iconIndexSpin = new QSpinBox(&dialog);
    iconIndexSpin->setRange(0, 100000);
    iconIndexSpin->setValue(def.iconIndex);
    iconIndexSpin->setToolTip(tr("Zero-based icon index for icon libraries (.icl/.dll/.exe/.ico)"));
    auto* iconPreview = new QLabel(&dialog);
    iconPreview->setFixedSize(32, 32);
    auto refreshIconPreview = [iconEdit, iconIndexSpin, iconPreview] {
        const QString path = iconEdit->text().trimmed();
        const int count = win::iconLibraryCount(path);
        if (count > 0)
        {
            iconIndexSpin->setMaximum(count - 1);
        }
        const QIcon icon = win::loadLibraryIcon(path, iconIndexSpin->value(), 32);
        iconPreview->setPixmap(icon.isNull() ? QPixmap{} : icon.pixmap(32, 32));
    };
    connect(iconEdit, &QLineEdit::textChanged, &dialog, refreshIconPreview);
    connect(iconIndexSpin, &QSpinBox::valueChanged, &dialog, refreshIconPreview);
    refreshIconPreview();
    auto* iconRow = new QWidget(&dialog);
    auto* iconRowLayout = new QHBoxLayout(iconRow);
    iconRowLayout->setContentsMargins(0, 0, 0, 0);
    iconRowLayout->addWidget(iconEdit, 1);
    iconRowLayout->addWidget(iconIndexSpin);
    iconRowLayout->addWidget(iconPreview);
    iconRowLayout->addWidget(browseIconButton);
    connect(browseIconButton, &QPushButton::clicked, &dialog, [iconEdit, iconIndexSpin, parent] {
        IconPickerDialog picker(parent);
        picker.setSelection(iconEdit->text().trimmed(), iconIndexSpin->value());
        if (picker.exec() == QDialog::Accepted)
        {
            iconEdit->setText(QDir::toNativeSeparators(picker.iconPath()));
            iconIndexSpin->setValue(picker.iconIndex());
        }
    });
    auto* tooltipEdit = new QLineEdit(def.tooltip, &dialog);

    auto* workingDirEdit = new QLineEdit(def.workingDirectory, &dialog);
    workingDirEdit->setPlaceholderText(tr("Blank = active panel folder"));
    auto* browseWorkingDirButton = new QPushButton(tr("Browse..."), &dialog);
    auto* workingDirRow = new QWidget(&dialog);
    auto* workingDirRowLayout = new QHBoxLayout(workingDirRow);
    workingDirRowLayout->setContentsMargins(0, 0, 0, 0);
    workingDirRowLayout->addWidget(workingDirEdit, 1);
    workingDirRowLayout->addWidget(browseWorkingDirButton);
    connect(browseWorkingDirButton, &QPushButton::clicked, &dialog, [workingDirEdit, parent] {
        const QString dir = QFileDialog::getExistingDirectory(parent, tr("Select Working Directory"),
                                                              QFileInfo(workingDirEdit->text()).absolutePath());
        if (!dir.isEmpty())
        {
            workingDirEdit->setText(QDir::toNativeSeparators(dir));
        }
    });
    auto* runModeCombo = new QComboBox(&dialog);
    runModeCombo->addItem(tr("Normal"), 0);
    runModeCombo->addItem(tr("Terminal (stay open)"), 1);
    runModeCombo->addItem(tr("Terminal (close after)"), 2);
    runModeCombo->addItem(tr("Hidden"), 3);
    runModeCombo->addItem(tr("As administrator"), 4);
    runModeCombo->setCurrentIndex(qBound(0, def.runMode, 4));
    auto* waitCheck = new QCheckBox(tr("Wait for exit"), &dialog);
    waitCheck->setChecked(def.waitForExit);
    auto* throughShellCheck = new QCheckBox(tr("Through shell (.bat, one call per file)"), &dialog);
    throughShellCheck->setChecked(def.throughShell);
    auto* closeShellCheck = new QCheckBox(tr("Close shell window after the run"), &dialog);
    closeShellCheck->setChecked(def.closeShell);
    auto* hotkeyEdit = new QKeySequenceEdit(&dialog);
    hotkeyEdit->setKeySequence(QKeySequence(def.shortcut));
    auto* suggestTooltipButton = new QPushButton(tr("Suggest"), &dialog);
    connect(suggestTooltipButton, &QPushButton::clicked, &dialog,
            [labelEdit, tooltipEdit, commandEdit, argumentsEdit, workingDirEdit] {
                QString base = tooltipEdit->text().trimmed();
                if (base.isEmpty())
                {
                    base = labelEdit->text().trimmed();
                }
                QStringList parts;
                if (!base.isEmpty())
                {
                    parts.append(base);
                }
                if (!commandEdit->text().trimmed().isEmpty())
                {
                    parts.append(commandEdit->text().trimmed());
                }
                for (const QString& line : argumentsEdit->toPlainText().split(u'\n', Qt::SkipEmptyParts))
                {
                    const QString trimmed = line.trimmed();
                    if (!trimmed.isEmpty())
                    {
                        parts.append(trimmed);
                    }
                }
                if (!workingDirEdit->text().trimmed().isEmpty())
                {
                    parts.append(workingDirEdit->text().trimmed());
                }
                tooltipEdit->setText(parts.join(QStringLiteral(" | ")));
            });
    auto* tooltipRow = new QWidget(&dialog);
    auto* tooltipRowLayout = new QHBoxLayout(tooltipRow);
    tooltipRowLayout->setContentsMargins(0, 0, 0, 0);
    tooltipRowLayout->addWidget(tooltipEdit, 1);
    tooltipRowLayout->addWidget(suggestTooltipButton);

    auto* form = new QFormLayout(&dialog);
    form->addRow(tr("Label:"), labelEdit);
    form->addRow(tr("Command:"), commandRow);
    form->addRow(tr("Arguments:"), argumentsEdit);
    form->addRow(tr("Working directory:"), workingDirRow);
    form->addRow(tr("Run mode:"), runModeCombo);
    form->addRow(waitCheck);
    form->addRow(throughShellCheck);
    form->addRow(closeShellCheck);
    form->addRow(tr("Hotkey:"), hotkeyEdit);
    form->addRow(tr("Icon:"), iconRow);
    form->addRow(tr("Tooltip:"), tooltipRow);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&dialog, commandEdit] {
        if (commandEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dialog, tr("Program Button"), tr("A command is required."));
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted) {
        return false;
    }
    def.type = ToolbarButtonType::Program;
    def.label = labelEdit->text().trimmed();
    def.command = commandEdit->text().trimmed();
    def.arguments = trimmedLines(argumentsEdit->toPlainText());
    def.workingDirectory = workingDirEdit->text().trimmed();
    def.runMode = runModeCombo->currentData().toInt();
    def.waitForExit = waitCheck->isChecked();
    def.throughShell = throughShellCheck->isChecked();
    def.closeShell = closeShellCheck->isChecked();
    def.shortcut = hotkeyEdit->keySequence().toString();
    def.iconPath = iconEdit->text().trimmed();
    def.iconIndex = iconIndexSpin->value();
    def.tooltip = tooltipEdit->text().trimmed();
    return true;
}

bool ToolbarEditorDialog::editSubmenuButton(QWidget* parent, ToolbarButtonDef& def,
                                            const QStringList& knownActionIds,
                                            const QHash<QString, QString>& actionCategories)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(tr("Submenu Button"));
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* labelEdit = new QLineEdit(def.label, &dialog);
    auto* tooltipEdit = new QLineEdit(def.tooltip, &dialog);
    auto* hotkeyEdit = new QKeySequenceEdit(&dialog);
    hotkeyEdit->setKeySequence(QKeySequence(def.shortcut));
    auto* iconEdit = new QLineEdit(def.iconPath, &dialog);
    iconEdit->setPlaceholderText(tr("Blank = default folder icon"));
    auto* pickIconButton = new QPushButton(tr("Pick Icon..."), &dialog);
    auto* iconIndexSpin = new QSpinBox(&dialog);
    iconIndexSpin->setRange(0, 100000);
    iconIndexSpin->setValue(def.iconIndex);
    iconIndexSpin->setToolTip(tr("Zero-based icon index for icon libraries (.icl/.dll/.exe/.ico)"));
    auto* iconPreview = new QLabel(&dialog);
    iconPreview->setFixedSize(32, 32);
    auto refreshIconPreview = [iconEdit, iconIndexSpin, iconPreview] {
        const QString path = iconEdit->text().trimmed();
        const int count = win::iconLibraryCount(path);
        if (count > 0)
        {
            iconIndexSpin->setMaximum(count - 1);
        }
        const QIcon icon = win::loadLibraryIcon(path, iconIndexSpin->value(), 32);
        iconPreview->setPixmap(icon.isNull() ? QPixmap{} : icon.pixmap(32, 32));
    };
    connect(iconEdit, &QLineEdit::textChanged, &dialog, refreshIconPreview);
    connect(iconIndexSpin, &QSpinBox::valueChanged, &dialog, refreshIconPreview);
    refreshIconPreview();
    auto* iconRow = new QWidget(&dialog);
    auto* iconRowLayout = new QHBoxLayout(iconRow);
    iconRowLayout->setContentsMargins(0, 0, 0, 0);
    iconRowLayout->addWidget(iconEdit, 1);
    iconRowLayout->addWidget(iconIndexSpin);
    iconRowLayout->addWidget(iconPreview);
    iconRowLayout->addWidget(pickIconButton);
    connect(pickIconButton, &QPushButton::clicked, &dialog, [iconEdit, iconIndexSpin, parent] {
        IconPickerDialog picker(parent);
        picker.setSelection(iconEdit->text().trimmed(), iconIndexSpin->value());
        if (picker.exec() == QDialog::Accepted)
        {
            iconEdit->setText(QDir::toNativeSeparators(picker.iconPath()));
            iconIndexSpin->setValue(picker.iconIndex());
        }
    });

    // Nested buttons editor (recursive).
    QList<ToolbarButtonDef> children = def.children;
    auto* childrenList = new QListWidget(&dialog);
    const auto childText = [&dialog](const ToolbarButtonDef& child) {
        QString main;
        QString type;
        switch (child.type)
        {
        case ToolbarButtonType::Action:
            main = !child.label.isEmpty() ? child.label : child.id;
            type = tr("Action");
            break;
        case ToolbarButtonType::Program:
            main = !child.label.isEmpty() ? child.label : QFileInfo(child.command).fileName();
            type = tr("Program");
            break;
        case ToolbarButtonType::Script:
            main = !child.label.isEmpty() ? child.label : QFileInfo(child.command).fileName();
            type = tr("Script");
            break;
        case ToolbarButtonType::Separator:
            return child.separatorStyle == 1 ? tr("Space")
                   : child.separatorStyle == 2 ? tr("Line break")
                                               : tr("Separator");
        case ToolbarButtonType::Submenu:
            main = !child.label.isEmpty() ? child.label : tr("Submenu");
            type = tr("Submenu");
            break;
        }
        return QStringLiteral("%1  [%2]").arg(main, type);
    };
    const auto refreshChildren = [&children, childrenList, &childText](int selectRow) {
        childrenList->clear();
        for (int i = 0; i < children.size(); ++i)
        {
            auto* listItem = new QListWidgetItem(childText(children.at(i)), childrenList);
            listItem->setData(Qt::UserRole, i);
        }
        if (!children.isEmpty())
        {
            childrenList->setCurrentRow(qBound(0, selectRow, children.size() - 1));
        }
    };
    refreshChildren(0);

    const auto editChildAt = [&dialog, &children, &refreshChildren, childrenList, &knownActionIds,
                              &actionCategories](int row) {
        if (row < 0 || row >= children.size())
        {
            return;
        }
        ToolbarButtonDef& child = children[row];
        switch (child.type)
        {
        case ToolbarButtonType::Action:
            editActionButton(&dialog, child, knownActionIds, actionCategories);
            break;
        case ToolbarButtonType::Program:
            editProgramButton(&dialog, child);
            break;
        case ToolbarButtonType::Script:
            editScriptButton(&dialog, child);
            break;
        case ToolbarButtonType::Separator:
            editSeparatorButton(&dialog, child);
            break;
        case ToolbarButtonType::Submenu:
            editSubmenuButton(&dialog, child, knownActionIds, actionCategories);
            break;
        }
        refreshChildren(row);
    };
    const auto insertChild = [&children, &refreshChildren, childrenList](const ToolbarButtonDef& child) {
        const int row = childrenList->currentRow();
        const int insertAt = row >= 0 && row < children.size() ? row + 1 : children.size();
        children.insert(insertAt, child);
        refreshChildren(insertAt);
    };

    auto* addActionChild = new QPushButton(tr("Add Action..."), &dialog);
    auto* addProgramChild = new QPushButton(tr("Add Program..."), &dialog);
    auto* addScriptChild = new QPushButton(tr("Add Script..."), &dialog);
    auto* addSeparatorChild = new QPushButton(tr("Add Separator"), &dialog);
    auto* addSubmenuChild = new QPushButton(tr("Add Submenu..."), &dialog);
    auto* editChildButton = new QPushButton(tr("Edit..."), &dialog);
    auto* deleteChildButton = new QPushButton(tr("Delete"), &dialog);
    auto* moveChildUp = new QPushButton(tr("Move Up"), &dialog);
    auto* moveChildDown = new QPushButton(tr("Move Down"), &dialog);
    auto* childrenButtons = new QVBoxLayout();
    childrenButtons->addWidget(addActionChild);
    childrenButtons->addWidget(addProgramChild);
    childrenButtons->addWidget(addScriptChild);
    childrenButtons->addWidget(addSeparatorChild);
    childrenButtons->addWidget(addSubmenuChild);
    childrenButtons->addWidget(editChildButton);
    childrenButtons->addWidget(deleteChildButton);
    childrenButtons->addWidget(moveChildUp);
    childrenButtons->addWidget(moveChildDown);
    childrenButtons->addStretch(1);
    auto* childrenRow = new QHBoxLayout();
    childrenRow->addWidget(childrenList, 1);
    childrenRow->addLayout(childrenButtons);

    connect(addActionChild, &QPushButton::clicked, &dialog, [insertChild, &dialog, &knownActionIds, &actionCategories] {
        ToolbarButtonDef child;
        child.type = ToolbarButtonType::Action;
        if (!knownActionIds.isEmpty())
        {
            child.id = knownActionIds.first();
        }
        if (editActionButton(&dialog, child, knownActionIds, actionCategories))
        {
            insertChild(child);
        }
    });
    connect(addProgramChild, &QPushButton::clicked, &dialog, [insertChild, &dialog] {
        ToolbarButtonDef child;
        child.type = ToolbarButtonType::Program;
        if (editProgramButton(&dialog, child))
        {
            insertChild(child);
        }
    });
    connect(addScriptChild, &QPushButton::clicked, &dialog, [insertChild, &dialog] {
        ToolbarButtonDef child;
        child.type = ToolbarButtonType::Script;
        if (editScriptButton(&dialog, child))
        {
            insertChild(child);
        }
    });
    connect(addSeparatorChild, &QPushButton::clicked, &dialog, [insertChild, &dialog] {
        ToolbarButtonDef child;
        child.type = ToolbarButtonType::Separator;
        if (editSeparatorButton(&dialog, child))
        {
            insertChild(child);
        }
    });
    connect(addSubmenuChild, &QPushButton::clicked, &dialog, [insertChild, &dialog, &knownActionIds, &actionCategories] {
        ToolbarButtonDef child;
        child.type = ToolbarButtonType::Submenu;
        if (editSubmenuButton(&dialog, child, knownActionIds, actionCategories))
        {
            insertChild(child);
        }
    });
    connect(editChildButton, &QPushButton::clicked, &dialog,
            [editChildAt, childrenList] { editChildAt(childrenList->currentRow()); });
    connect(childrenList, &QListWidget::itemDoubleClicked, &dialog,
            [editChildAt](QListWidgetItem* item) { editChildAt(item->data(Qt::UserRole).toInt()); });
    connect(deleteChildButton, &QPushButton::clicked, &dialog, [&children, &refreshChildren, childrenList] {
        const int row = childrenList->currentRow();
        if (row < 0 || row >= children.size())
        {
            return;
        }
        children.removeAt(row);
        refreshChildren(row);
    });
    connect(moveChildUp, &QPushButton::clicked, &dialog, [&children, &refreshChildren, childrenList] {
        const int row = childrenList->currentRow();
        if (row > 0 && row < children.size())
        {
            children.swapItemsAt(row, row - 1);
            refreshChildren(row - 1);
        }
    });
    connect(moveChildDown, &QPushButton::clicked, &dialog, [&children, &refreshChildren, childrenList] {
        const int row = childrenList->currentRow();
        if (row >= 0 && row + 1 < children.size())
        {
            children.swapItemsAt(row, row + 1);
            refreshChildren(row + 1);
        }
    });

    auto* form = new QFormLayout(&dialog);
    form->addRow(tr("Label:"), labelEdit);
    form->addRow(tr("Icon:"), iconRow);
    form->addRow(tr("Hotkey:"), hotkeyEdit);
    form->addRow(tr("Tooltip:"), tooltipEdit);
    form->addRow(tr("Buttons in submenu:"), childrenRow);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted)
    {
        return false;
    }
    def.type = ToolbarButtonType::Submenu;
    def.label = labelEdit->text().trimmed();
    def.iconPath = iconEdit->text().trimmed();
    def.iconIndex = iconIndexSpin->value();
    def.shortcut = hotkeyEdit->keySequence().toString();
    def.tooltip = tooltipEdit->text().trimmed();
    def.children = children;
    return true;
}

bool ToolbarEditorDialog::editSeparatorButton(QWidget* parent, ToolbarButtonDef& def)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(tr("Separator"));
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* styleCombo = new QComboBox(&dialog);
    styleCombo->addItem(tr("Line"), 0);
    styleCombo->addItem(tr("Space (empty gap)"), 1);
    styleCombo->addItem(tr("Line break (new row below)"), 2);
    styleCombo->setCurrentIndex(qBound(0, def.separatorStyle, 2));

    auto* form = new QFormLayout(&dialog);
    form->addRow(tr("Style:"), styleCombo);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted)
    {
        return false;
    }
    def.type = ToolbarButtonType::Separator;
    def.separatorStyle = styleCombo->currentData().toInt();
    return true;
}

bool ToolbarEditorDialog::editScriptButton(QWidget* parent, ToolbarButtonDef& def)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(tr("Script Button"));
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* labelEdit = new QLineEdit(def.label, &dialog);
    auto* commandEdit = new QLineEdit(def.command, &dialog);
    commandEdit->setPlaceholderText(tr("Lua script path (.lua)"));
    auto* browseButton = new QPushButton(tr("Browse..."), &dialog);
    auto* commandRow = new QWidget(&dialog);
    auto* commandRowLayout = new QHBoxLayout(commandRow);
    commandRowLayout->setContentsMargins(0, 0, 0, 0);
    commandRowLayout->addWidget(commandEdit, 1);
    commandRowLayout->addWidget(browseButton);
    connect(browseButton, &QPushButton::clicked, &dialog, [commandEdit, parent] {
        const QString path =
            QFileDialog::getOpenFileName(parent, tr("Select Lua Script"),
                                         QFileInfo(commandEdit->text()).absolutePath(),
                                         tr("Lua scripts (*.lua);;All Files (*.*)"));
        if (!path.isEmpty())
        {
            commandEdit->setText(QDir::toNativeSeparators(path));
        }
    });

    auto* argumentsEdit = new QPlainTextEdit(&dialog);
    argumentsEdit->setPlaceholderText(tr(
        "One argument per line, passed to the script as varargs (...). "
        "Placeholders: %p active panel, %t other panel, %n selected files, %f first selected"));
    argumentsEdit->setPlainText(def.arguments.join(u'\n'));

    auto* iconEdit = new QLineEdit(def.iconPath, &dialog);
    iconEdit->setPlaceholderText(tr("Blank = default icon"));
    auto* pickIconButton = new QPushButton(tr("Pick Icon..."), &dialog);
    auto* iconIndexSpin = new QSpinBox(&dialog);
    iconIndexSpin->setRange(0, 100000);
    iconIndexSpin->setValue(def.iconIndex);
    auto* iconPreview = new QLabel(&dialog);
    iconPreview->setFixedSize(32, 32);
    auto refreshIconPreview = [iconEdit, iconIndexSpin, iconPreview] {
        const QString path = iconEdit->text().trimmed();
        const int count = win::iconLibraryCount(path);
        if (count > 0)
        {
            iconIndexSpin->setMaximum(count - 1);
        }
        const QIcon icon = win::loadLibraryIcon(path, iconIndexSpin->value(), 32);
        iconPreview->setPixmap(icon.isNull() ? QPixmap{} : icon.pixmap(32, 32));
    };
    connect(iconEdit, &QLineEdit::textChanged, &dialog, refreshIconPreview);
    connect(iconIndexSpin, &QSpinBox::valueChanged, &dialog, refreshIconPreview);
    refreshIconPreview();
    auto* iconRow = new QWidget(&dialog);
    auto* iconRowLayout = new QHBoxLayout(iconRow);
    iconRowLayout->setContentsMargins(0, 0, 0, 0);
    iconRowLayout->addWidget(iconEdit, 1);
    iconRowLayout->addWidget(iconIndexSpin);
    iconRowLayout->addWidget(iconPreview);
    iconRowLayout->addWidget(pickIconButton);
    connect(pickIconButton, &QPushButton::clicked, &dialog, [iconEdit, iconIndexSpin, parent] {
        IconPickerDialog picker(parent);
        picker.setSelection(iconEdit->text().trimmed(), iconIndexSpin->value());
        if (picker.exec() == QDialog::Accepted)
        {
            iconEdit->setText(QDir::toNativeSeparators(picker.iconPath()));
            iconIndexSpin->setValue(picker.iconIndex());
        }
    });

    auto* tooltipEdit = new QLineEdit(def.tooltip, &dialog);

    auto* hotkeyEdit = new QKeySequenceEdit(&dialog);
    hotkeyEdit->setKeySequence(QKeySequence(def.shortcut));

    auto* form = new QFormLayout(&dialog);
    form->addRow(tr("Label:"), labelEdit);
    form->addRow(tr("Script:"), commandRow);
    form->addRow(tr("Arguments:"), argumentsEdit);
    form->addRow(tr("Icon:"), iconRow);
    form->addRow(tr("Hotkey:"), hotkeyEdit);
    form->addRow(tr("Tooltip:"), tooltipEdit);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&dialog, commandEdit] {
        if (commandEdit->text().trimmed().isEmpty())
        {
            QMessageBox::warning(&dialog, tr("Script Button"), tr("A script path is required."));
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted)
    {
        return false;
    }
    def.type = ToolbarButtonType::Script;
    def.label = labelEdit->text().trimmed();
    def.command = commandEdit->text().trimmed();
    def.arguments = trimmedLines(argumentsEdit->toPlainText());
    def.iconPath = iconEdit->text().trimmed();
    def.iconIndex = iconIndexSpin->value();
    def.shortcut = hotkeyEdit->keySequence().toString();
    def.tooltip = tooltipEdit->text().trimmed();
    return true;
}

int ToolbarEditorDialog::searchReplaceInToolbar(QWidget* parent, ToolbarDef& bar)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(tr("Search & Replace in Toolbar"));
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* findEdit = new QLineEdit(&dialog);
    auto* replaceEdit = new QLineEdit(&dialog);
    auto* iconsCheck = new QCheckBox(tr("Icon paths"), &dialog);
    iconsCheck->setChecked(true);
    auto* commandsCheck = new QCheckBox(tr("Commands (ids, programs, scripts)"), &dialog);
    commandsCheck->setChecked(true);
    auto* paramsCheck = new QCheckBox(tr("Arguments and parameters"), &dialog);
    paramsCheck->setChecked(true);
    auto* workDirCheck = new QCheckBox(tr("Working directories"), &dialog);
    workDirCheck->setChecked(true);
    auto* caseCheck = new QCheckBox(tr("Case sensitive"), &dialog);

    auto* form = new QFormLayout(&dialog);
    form->addRow(tr("Find:"), findEdit);
    form->addRow(tr("Replace with:"), replaceEdit);
    form->addRow(iconsCheck);
    form->addRow(commandsCheck);
    form->addRow(paramsCheck);
    form->addRow(workDirCheck);
    form->addRow(caseCheck);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [findEdit, &dialog] {
        if (findEdit->text().isEmpty())
        {
            QMessageBox::warning(&dialog, tr("Search & Replace"), tr("The Find text must not be empty."));
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted)
    {
        return 0;
    }

    const QString find = findEdit->text();
    const QString replacement = replaceEdit->text();
    const Qt::CaseSensitivity sensitivity = caseCheck->isChecked() ? Qt::CaseSensitive : Qt::CaseInsensitive;
    int replacements = 0;
    const auto replaceIn = [&](QString& text, bool enabled) {
        if (!enabled || text.isEmpty())
        {
            return;
        }
        int count = 0;
        int from = 0;
        while (true)
        {
            const int at = text.indexOf(find, from, sensitivity);
            if (at < 0)
            {
                break;
            }
            ++count;
            from = at + qMax(1, replacement.size());
        }
        if (count > 0)
        {
            text.replace(find, replacement, sensitivity);
            replacements += count;
        }
    };
    const std::function<void(QList<ToolbarButtonDef>&)> visit =
        [&visit, &replaceIn, iconsCheck, commandsCheck, paramsCheck, workDirCheck](QList<ToolbarButtonDef>& buttons) {
            for (ToolbarButtonDef& button : buttons)
            {
                replaceIn(button.iconPath, iconsCheck->isChecked());
                if (button.type == ToolbarButtonType::Action)
                {
                    replaceIn(button.id, commandsCheck->isChecked());
                }
                else if (button.type == ToolbarButtonType::Program || button.type == ToolbarButtonType::Script)
                {
                    replaceIn(button.command, commandsCheck->isChecked());
                }
                for (QString& argument : button.arguments)
                {
                    replaceIn(argument, paramsCheck->isChecked());
                }
                for (QString& parameter : button.parameters)
                {
                    replaceIn(parameter, paramsCheck->isChecked());
                }
                replaceIn(button.workingDirectory, workDirCheck->isChecked());
                visit(button.children);
            }
        };
    visit(bar.buttons);
    return replacements;
}

void ToolbarEditorDialog::addActionButton()
{
    ToolbarButtonDef def;
    def.type = ToolbarButtonType::Action;
    if (!m_knownActionIds.isEmpty()) {
        def.id = m_knownActionIds.first();
    }
    if (editActionDef(def)) {
        insertButton(def);
    }
}

void ToolbarEditorDialog::addProgramButton()
{
    ToolbarButtonDef def;
    def.type = ToolbarButtonType::Program;
    if (editProgramDef(def)) {
        insertButton(def);
    }
}

void ToolbarEditorDialog::addScriptButton()
{
    ToolbarButtonDef def;
    def.type = ToolbarButtonType::Script;
    if (editScriptButton(this, def))
    {
        insertButton(def);
    }
}

void ToolbarEditorDialog::addSubmenuButton()
{
    ToolbarButtonDef def;
    def.type = ToolbarButtonType::Submenu;
    if (editSubmenuButton(this, def, m_knownActionIds, m_knownActionCategories)) {
        insertButton(def);
    }
}

void ToolbarEditorDialog::editSelectedButton()
{
    const int index = currentToolbarIndex();
    if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives) {
        return;
    }
    const int row = m_buttonList->currentRow();
    ToolbarDef& toolbar = m_toolbars[index];
    if (row < 0 || row >= toolbar.buttons.size()) {
        return;
    }
    ToolbarButtonDef& def = toolbar.buttons[row];
    switch (def.type) {
    case ToolbarButtonType::Action:
        editActionDef(def);
        break;
    case ToolbarButtonType::Program:
        editProgramDef(def);
        break;
    case ToolbarButtonType::Script:
        editScriptButton(this, def);
        break;
    case ToolbarButtonType::Submenu:
        editSubmenuButton(this, def, m_knownActionIds, m_knownActionCategories);
        break;
    case ToolbarButtonType::Separator:
        editSeparatorButton(this, def);
        break;
    }
    refreshButtonList();
    m_buttonList->setCurrentRow(row);
}

void ToolbarEditorDialog::deleteSelectedButton()
{
    const int index = currentToolbarIndex();
    if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives) {
        return;
    }
    const int row = m_buttonList->currentRow();
    ToolbarDef& toolbar = m_toolbars[index];
    if (row < 0 || row >= toolbar.buttons.size()) {
        return;
    }
    toolbar.buttons.removeAt(row);
    refreshButtonList();
    if (!toolbar.buttons.isEmpty()) {
        m_buttonList->setCurrentRow(qMin(row, toolbar.buttons.size() - 1));
    }
}

void ToolbarEditorDialog::duplicateSelectedButton()
{
    const int index = currentToolbarIndex();
    if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives)
    {
        return;
    }
    const int row = m_buttonList->currentRow();
    ToolbarDef& toolbar = m_toolbars[index];
    if (row < 0 || row >= toolbar.buttons.size())
    {
        return;
    }
    ToolbarButtonDef copy = toolbar.buttons.at(row);
    copy.shortcut.clear(); // a clone must not steal the original's hotkey
    toolbar.buttons.insert(row + 1, copy);
    refreshButtonList();
    m_buttonList->setCurrentRow(row + 1);
}

void ToolbarEditorDialog::reorderButtonsFromList(int destRow)
{
    const int index = currentToolbarIndex();
    if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives)
    {
        return;
    }
    ToolbarDef& toolbar = m_toolbars[index];
    QList<int> order;
    order.reserve(m_buttonList->count());
    for (int row = 0; row < m_buttonList->count(); ++row)
    {
        const QListWidgetItem* item = m_buttonList->item(row);
        if (item == nullptr)
        {
            return;
        }
        order.append(item->data(Qt::UserRole).toInt());
    }
    if (order.size() != toolbar.buttons.size())
    {
        return;
    }
    QList<ToolbarButtonDef> reordered;
    reordered.reserve(order.size());
    for (const int oldIndex : order)
    {
        if (oldIndex < 0 || oldIndex >= toolbar.buttons.size())
        {
            return;
        }
        reordered.append(toolbar.buttons.at(oldIndex));
    }
    toolbar.buttons = reordered;
    refreshButtonList();
    if (!toolbar.buttons.isEmpty())
    {
        m_buttonList->setCurrentRow(qBound(0, destRow, toolbar.buttons.size() - 1));
    }
}

void ToolbarEditorDialog::moveSelectedButton(int direction)
{
    const int index = currentToolbarIndex();
    if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives) {
        return;
    }
    const int row = m_buttonList->currentRow();
    ToolbarDef& toolbar = m_toolbars[index];
    const int target = row + direction;
    if (row < 0 || row >= toolbar.buttons.size() || target < 0 || target >= toolbar.buttons.size()) {
        return;
    }
    toolbar.buttons.swapItemsAt(row, target);
    refreshButtonList();
    m_buttonList->setCurrentRow(target);
}

bool ToolbarEditorDialog::saveToFile()
{
    commitSettings();
    if (!ToolbarDefinitions::save(m_toolbars)) {
        QMessageBox::warning(this, tr("Toolbar Editor"),
                             tr("Could not save toolbars to \"%1\".").arg(ToolbarDefinitions::filePath()));
        return false;
    }
    emit changed();
    return true;
}

}  // namespace fc
