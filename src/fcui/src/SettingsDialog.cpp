#include "fcui/SettingsDialog.h"

#include "fccore/Settings.h"
#include "fcui/ExternalPreviewer.h"
#include "fcui/ThemeManager.h"

#include <QCheckBox>
#include <QColor>
#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontComboBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace fc {
namespace {

// Rebindable actions. The ids are persisted as "shortcuts/<id>" and the
// default sequences mirror the shortcuts currently assigned in
// MainWindow::createActions() (newTab/closeTab live in PanelTabs). Labels
// are translated with tr() when the rows are built.
struct ShortcutDefinition
{
    const char* id;
    const char* label;
    const char* defaultSequence;
};

const ShortcutDefinition kShortcutDefinitions[] = {
    {"quit", "Quit", ""},
    {"copy", "Copy to Other Panel", "F5"},
    {"move", "Move to Other Panel", "F6"},
    {"view", "View", "F3"},
    {"toggleViewer", "Toggle Viewer", "Ctrl+Q"},
    {"delete", "Delete to Recycle Bin", "F8"},
    {"newFolder", "New Folder", "F7"},
    {"rename", "Rename", "F2"},
    {"duplicate", "Duplicate", "Ctrl+Shift+D"},
    {"find", "Find Files...", "Ctrl+Shift+F"},
    {"refresh", "Refresh", "Ctrl+R"},
    {"goBack", "Back", "Alt+Left"},
    {"goForward", "Forward", "Alt+Right"},
    {"up", "Up", "Alt+Up"},
    {"terminal", "Open Terminal Here", "Ctrl+Alt+T"},
    {"driveLeft", "Select Drive (Left Panel)", "Alt+F1"},
    {"driveRight", "Select Drive (Right Panel)", "Alt+F2"},
    {"newTab", "New Tab", "Ctrl+T"},
    {"closeTab", "Close Tab", "Ctrl+W"},
    {"selectAll", "Select All", "Ctrl+A"},
    {"invertSelection", "Invert Selection", "Ctrl+I"},
    {"multiRename", "Multi Rename...", "Ctrl+M"},
    {"hashDialog", "Calculate Hashes...", "Ctrl+Shift+H"},
    {"diskAnalyzer", "Disk Analyzer...", ""},
    {"developerTools", "Developer Tools...", "Ctrl+F3"},
};

bool sameFilePath(const QString& lhs, const QString& rhs)
{
    const QString left = QFileInfo(lhs).canonicalFilePath();
    const QString right = QFileInfo(rhs).canonicalFilePath();
    if (!left.isEmpty() && !right.isEmpty()) {
        return left.compare(right, Qt::CaseInsensitive) == 0;
    }
    return QFileInfo(lhs).absoluteFilePath().compare(QFileInfo(rhs).absoluteFilePath(), Qt::CaseInsensitive) == 0;
}

}  // namespace

SettingsDialog::SettingsDialog(QWidget* parent) : QDialog(parent)
{
    setWindowTitle(tr("Settings"));

    m_themeCombo = new QComboBox(this);
    m_themeCombo->addItem(tr("System"), QStringLiteral("system"));
    m_themeCombo->addItem(tr("Light"), QStringLiteral("light"));
    m_themeCombo->addItem(tr("Dark"), QStringLiteral("dark"));

    m_fontCombo = new QFontComboBox(this);
    m_fontSizeSpin = new QSpinBox(this);
    m_fontSizeSpin->setRange(6, 24);
    m_fontSizeSpin->setSuffix(tr(" pt"));

    m_accentColorPreview = new QLabel(this);
    m_accentColorPreview->setFixedSize(28, 20);
    m_accentColorPreview->setFrameShape(QFrame::StyledPanel);
    m_accentColorButton = new QPushButton(tr("Choose..."), this);
    m_accentColorResetButton = new QPushButton(tr("Default"), this);
    auto* accentRow = new QHBoxLayout();
    accentRow->addWidget(m_accentColorPreview);
    accentRow->addWidget(m_accentColorButton);
    accentRow->addWidget(m_accentColorResetButton);
    accentRow->addStretch(1);

    connect(m_accentColorButton, &QPushButton::clicked, this, [this] {
        const QColor initial = m_accentColor.isEmpty() ? QColor(QStringLiteral("#3daee9")) : QColor(m_accentColor);
        const QColor chosen = QColorDialog::getColor(initial, this, tr("Select Accent Color"));
        if (chosen.isValid()) {
            m_accentColor = chosen.name(QColor::HexRgb);
            updateAccentColorUi();
        }
    });
    connect(m_accentColorResetButton, &QPushButton::clicked, this, [this] {
        m_accentColor.clear();
        updateAccentColorUi();
    });

    auto* appearancePage = new QWidget(this);
    auto* appearanceForm = new QFormLayout(appearancePage);
    appearanceForm->addRow(tr("Theme:"), m_themeCombo);
    appearanceForm->addRow(tr("Font:"), m_fontCombo);
    appearanceForm->addRow(tr("Font size:"), m_fontSizeSpin);
    appearanceForm->addRow(tr("Accent color:"), accentRow);

    m_showHiddenCheck = new QCheckBox(tr("Show hidden and system files"), this);
    m_confirmDeleteCheck = new QCheckBox(tr("Confirm permanent deletion"), this);
    m_indexFilesCheck = new QCheckBox(tr("Index files for fast search"), this);
    m_countFolderSizesCheck = new QCheckBox(tr("Calculate folder sizes"), this);

    m_viewModeCombo = new QComboBox(this);
    // Values mirror PanelWidget::ViewMode (persisted in view/modeV2).
    m_viewModeCombo->addItem(tr("Details"), 0);
    m_viewModeCombo->addItem(tr("List"), 1);
    m_viewModeCombo->addItem(tr("Icons"), 2);
    m_viewModeCombo->addItem(tr("Thumbnails"), 3);
    m_viewModeCombo->addItem(tr("Tiles"), 4);
    m_viewModeCombo->addItem(tr("Gallery"), 5);
    m_viewModeCombo->addItem(tr("Compact"), 6);
    m_viewModeCombo->addItem(tr("Preview"), 7);
    m_viewModeCombo->addItem(tr("Tree List"), 8);
    m_viewModeCombo->addItem(tr("Flat"), 9);
    m_viewModeCombo->addItem(tr("Branch"), 10);

    auto* panelsPage = new QWidget(this);
    auto* panelsForm = new QFormLayout(panelsPage);
    panelsForm->addRow(m_showHiddenCheck);
    panelsForm->addRow(m_confirmDeleteCheck);
    panelsForm->addRow(m_indexFilesCheck);
    panelsForm->addRow(m_countFolderSizesCheck);
    panelsForm->addRow(tr("Default view mode:"), m_viewModeCombo);

    m_searchUseIndexCheck = new QCheckBox(tr("Use file index by default"), this);
    auto* searchPage = new QWidget(this);
    auto* searchForm = new QFormLayout(searchPage);
    searchForm->addRow(m_searchUseIndexCheck);
    auto* searchHint = new QLabel(
        tr("When enabled, the Find Files dialog searches the file index instead of scanning the disk."), this);
    searchHint->setWordWrap(true);
    searchForm->addRow(searchHint);

    m_previewCommandEdit = new QLineEdit(this);
    m_previewCommandEdit->setPlaceholderText(tr("e.g. C:\\Program Files\\QuickLook\\QuickLook.exe"));
    auto* browsePreviewButton = new QPushButton(tr("Browse..."), this);
    auto* detectPreviewButton = new QPushButton(tr("Detect"), this);
    auto* previewRow = new QHBoxLayout();
    previewRow->addWidget(m_previewCommandEdit, 1);
    previewRow->addWidget(browsePreviewButton);
    previewRow->addWidget(detectPreviewButton);

    m_maxParallelSpin = new QSpinBox(this);
    m_maxParallelSpin->setRange(1, 16);
    m_maxParallelSpin->setToolTip(tr("Maximum operations running at the same time"));
    m_retryCountSpin = new QSpinBox(this);
    m_retryCountSpin->setRange(0, 10);
    m_retryCountSpin->setToolTip(tr("Retries for transient errors (locked/network files)"));
    m_retryDelaySpin = new QSpinBox(this);
    m_retryDelaySpin->setRange(0, 60000);
    m_retryDelaySpin->setSingleStep(100);
    m_retryDelaySpin->setSuffix(tr(" ms"));
    m_conflictPolicyCombo = new QComboBox(this);
    m_conflictPolicyCombo->addItem(tr("Ask each time"), QStringLiteral("ask"));
    m_conflictPolicyCombo->addItem(tr("Overwrite"), QStringLiteral("overwrite"));
    m_conflictPolicyCombo->addItem(tr("Skip"), QStringLiteral("skip"));
    m_conflictPolicyCombo->addItem(tr("Auto-rename"), QStringLiteral("rename"));
    m_conflictPolicyCombo->addItem(tr("Newer wins"), QStringLiteral("newer"));
    m_conflictPolicyCombo->addItem(tr("Older wins"), QStringLiteral("older"));
    m_verifyAfterCopyCheck = new QCheckBox(tr("Verify copied files with SHA-256"), this);

    auto* operationsPage = new QWidget(this);
    auto* operationsForm = new QFormLayout(operationsPage);
    operationsForm->addRow(tr("Parallel operations:"), m_maxParallelSpin);
    operationsForm->addRow(tr("Retry count:"), m_retryCountSpin);
    operationsForm->addRow(tr("Retry delay:"), m_retryDelaySpin);
    operationsForm->addRow(tr("When target exists:"), m_conflictPolicyCombo);
    operationsForm->addRow(m_verifyAfterCopyCheck);

    auto* previewPage = new QWidget(this);
    auto* previewForm = new QFormLayout(previewPage);
    previewForm->addRow(tr("Previewer command:"), previewRow);
    previewForm->addRow(tr("The selected file is appended as one argument (Space previews)."), new QWidget(this));

    connect(browsePreviewButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Select Previewer"), QString(),
                                                          tr("Executables (*.exe);;All files (*.*)"));
        if (!path.isEmpty()) {
            m_previewCommandEdit->setText(QDir::toNativeSeparators(path));
        }
    });
    connect(detectPreviewButton, &QPushButton::clicked, this, [this] {
        const QString detected = ExternalPreviewer::detectCommand();
        if (!detected.isEmpty()) {
            m_previewCommandEdit->setText(detected);
        }
    });

    // Hotkeys page: one row per rebindable action. An empty sequence means
    // the action is unbound; bindings take effect after saving (the main
    // window re-applies them on settingsApplied()).
    m_shortcutTable = new QTableWidget(this);
    m_shortcutTable->setColumnCount(3);
    m_shortcutTable->setHorizontalHeaderLabels({tr("Action"), tr("Shortcut"), QString()});
    m_shortcutTable->verticalHeader()->setVisible(false);
    m_shortcutTable->setSelectionMode(QAbstractItemView::NoSelection);
    m_shortcutTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_shortcutTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_shortcutTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);

    int rowIndex = 0;
    for (const ShortcutDefinition& definition : kShortcutDefinitions) {
        ShortcutRow row;
        row.id = QString::fromLatin1(definition.id);
        row.label = tr(definition.label);
        row.defaultSequence = QKeySequence(QString::fromLatin1(definition.defaultSequence));
        m_shortcutRows.push_back(row);
        ShortcutRow& stored = m_shortcutRows.back();

        m_shortcutTable->insertRow(rowIndex);
        m_shortcutTable->setItem(rowIndex, 0, new QTableWidgetItem(stored.label));

        stored.edit = new QKeySequenceEdit(m_shortcutTable);
        stored.edit->setKeySequence(stored.defaultSequence);
        m_shortcutTable->setCellWidget(rowIndex, 1, stored.edit);

        auto* resetButton = new QPushButton(tr("Reset"), m_shortcutTable);
        connect(resetButton, &QPushButton::clicked, this, [this, rowIndex] {
            ShortcutRow& target = m_shortcutRows.at(static_cast<std::size_t>(rowIndex));
            if (target.edit != nullptr) {
                target.edit->setKeySequence(target.defaultSequence);
            }
        });
        m_shortcutTable->setCellWidget(rowIndex, 2, resetButton);
        ++rowIndex;
    }

    auto* resetAllShortcutsButton = new QPushButton(tr("Reset All"), this);
    connect(resetAllShortcutsButton, &QPushButton::clicked, this, [this] {
        for (ShortcutRow& row : m_shortcutRows) {
            if (row.edit != nullptr) {
                row.edit->setKeySequence(row.defaultSequence);
            }
        }
    });

    auto* hotkeysPage = new QWidget(this);
    auto* hotkeysLayout = new QVBoxLayout(hotkeysPage);
    hotkeysLayout->addWidget(m_shortcutTable, 1);
    hotkeysLayout->addWidget(resetAllShortcutsButton, 0, Qt::AlignRight);

    // Config page: export/import the active profile's INI file.
    const QString activeProfile = Settings::instance().activeProfile();
    const QString profilePath = Settings::profileSettingsPath(activeProfile);
    auto* profileLabel = new QLabel(tr("Active profile: %1").arg(activeProfile), this);
    auto* profilePathLabel = new QLabel(profilePath, this);
    profilePathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto* exportConfigButton = new QPushButton(tr("Export Settings..."), this);
    auto* importConfigButton = new QPushButton(tr("Import Settings..."), this);
    connect(exportConfigButton, &QPushButton::clicked, this, &SettingsDialog::exportConfig);
    connect(importConfigButton, &QPushButton::clicked, this, &SettingsDialog::importConfig);
    auto* configButtonsRow = new QHBoxLayout();
    configButtonsRow->addWidget(exportConfigButton);
    configButtonsRow->addWidget(importConfigButton);
    configButtonsRow->addStretch(1);
    auto* importHint =
        new QLabel(tr("Importing replaces the active profile's settings file. Restart FileCommander for imported "
                      "settings to take effect."),
                   this);
    importHint->setWordWrap(true);

    auto* configPage = new QWidget(this);
    auto* configForm = new QFormLayout(configPage);
    configForm->addRow(profileLabel);
    configForm->addRow(profilePathLabel);
    configForm->addRow(configButtonsRow);
    configForm->addRow(importHint);

    auto* tabs = new QTabWidget(this);
    tabs->addTab(appearancePage, tr("Appearance"));
    tabs->addTab(panelsPage, tr("Panels"));
    tabs->addTab(searchPage, tr("Search"));
    tabs->addTab(previewPage, tr("Preview"));
    tabs->addTab(operationsPage, tr("Operations"));
    tabs->addTab(hotkeysPage, tr("Hotkeys"));
    tabs->addTab(configPage, tr("Config"));

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        save();
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(tabs);
    layout->addWidget(buttons);

    load();
    resize(680, 520);
}

void SettingsDialog::load()
{
    const Settings& settings = Settings::instance();
    const QString theme =
        settings.value(QLatin1String(settingsKey::appearanceTheme), QStringLiteral("system")).toString();
    m_themeCombo->setCurrentIndex(std::max(0, m_themeCombo->findData(theme)));

    const QFont currentFont = font();
    m_fontCombo->setCurrentFont(
        QFont(settings.value(QLatin1String(settingsKey::appearanceFontFamily), currentFont.family()).toString()));
    m_fontSizeSpin->setValue(
        settings.value(QLatin1String(settingsKey::appearanceFontSize), currentFont.pointSize()).toInt());
    m_accentColor = settings.value(QStringLiteral("appearance/accentColor")).toString();
    updateAccentColorUi();

    m_showHiddenCheck->setChecked(settings.value(QLatin1String(settingsKey::behaviorShowHidden), false).toBool());
    m_confirmDeleteCheck->setChecked(
        settings.value(QLatin1String(settingsKey::behaviorConfirmPermanentDelete), true).toBool());
    m_indexFilesCheck->setChecked(settings.value(QLatin1String(settingsKey::behaviorIndexFiles), true).toBool());
    m_countFolderSizesCheck->setChecked(
        settings.value(QLatin1String(settingsKey::behaviorCountFolderSizes), true).toBool());
    const QVariant savedViewMode = settings.value(QStringLiteral("view/modeV2"));
    const int viewMode =
        savedViewMode.isValid() ? savedViewMode.toInt() : settings.value(QStringLiteral("view/mode"), 0).toInt();
    m_viewModeCombo->setCurrentIndex(std::max(0, m_viewModeCombo->findData(std::clamp(viewMode, 0, 10))));

    m_searchUseIndexCheck->setChecked(settings.value(QStringLiteral("search/useIndex"), false).toBool());

    m_previewCommandEdit->setText(settings.value(QLatin1String(settingsKey::previewCommand)).toString());

    m_maxParallelSpin->setValue(std::clamp(settings.value(QStringLiteral("operations/maxParallel"), 2).toInt(), 1, 16));
    m_retryCountSpin->setValue(std::clamp(settings.value(QStringLiteral("operations/retryCount"), 2).toInt(), 0, 10));
    m_retryDelaySpin->setValue(
        std::clamp(settings.value(QStringLiteral("operations/retryDelayMs"), 500).toInt(), 0, 60000));
    const QString policy =
        settings.value(QStringLiteral("operations/defaultConflictPolicy"), QStringLiteral("ask")).toString();
    m_conflictPolicyCombo->setCurrentIndex(std::max(0, m_conflictPolicyCombo->findData(policy)));
    m_verifyAfterCopyCheck->setChecked(settings.value(QStringLiteral("operations/verifyAfterCopy"), false).toBool());

    for (ShortcutRow& row : m_shortcutRows) {
        if (row.edit == nullptr) {
            continue;
        }
        const QVariant saved = settings.value(QStringLiteral("shortcuts/%1").arg(row.id));
        row.edit->setKeySequence(saved.isValid() ? QKeySequence(saved.toString()) : row.defaultSequence);
    }
}

void SettingsDialog::save()
{
    // After a config import the on-disk INI must not be overwritten with the
    // stale in-memory values; the imported settings apply after a restart.
    if (m_configImported) {
        return;
    }

    Settings& settings = Settings::instance();
    settings.setValue(QLatin1String(settingsKey::appearanceTheme), m_themeCombo->currentData().toString());
    settings.setValue(QLatin1String(settingsKey::appearanceFontFamily), m_fontCombo->currentFont().family());
    settings.setValue(QLatin1String(settingsKey::appearanceFontSize), m_fontSizeSpin->value());
    settings.setValue(QStringLiteral("appearance/accentColor"), m_accentColor);
    settings.setValue(QLatin1String(settingsKey::behaviorShowHidden), m_showHiddenCheck->isChecked());
    settings.setValue(QLatin1String(settingsKey::behaviorConfirmPermanentDelete), m_confirmDeleteCheck->isChecked());
    settings.setValue(QLatin1String(settingsKey::behaviorIndexFiles), m_indexFilesCheck->isChecked());
    settings.setValue(QLatin1String(settingsKey::behaviorCountFolderSizes), m_countFolderSizesCheck->isChecked());
    settings.setValue(QStringLiteral("view/modeV2"), m_viewModeCombo->currentData().toInt());
    settings.setValue(QStringLiteral("search/useIndex"), m_searchUseIndexCheck->isChecked());
    settings.setValue(QLatin1String(settingsKey::previewCommand), m_previewCommandEdit->text().trimmed());
    settings.setValue(QStringLiteral("operations/maxParallel"), m_maxParallelSpin->value());
    settings.setValue(QStringLiteral("operations/retryCount"), m_retryCountSpin->value());
    settings.setValue(QStringLiteral("operations/retryDelayMs"), m_retryDelaySpin->value());
    settings.setValue(QStringLiteral("operations/defaultConflictPolicy"),
                      m_conflictPolicyCombo->currentData().toString());
    settings.setValue(QStringLiteral("operations/verifyAfterCopy"), m_verifyAfterCopyCheck->isChecked());

    for (const ShortcutRow& row : m_shortcutRows) {
        if (row.edit != nullptr) {
            settings.setValue(QStringLiteral("shortcuts/%1").arg(row.id), row.edit->keySequence().toString());
        }
    }

    settings.sync();

    ThemeManager::applyFromSettings();
    emit settingsApplied();
}

void SettingsDialog::updateAccentColorUi()
{
    const QColor color(m_accentColor);
    if (!m_accentColor.isEmpty() && color.isValid()) {
        m_accentColorPreview->setStyleSheet(QStringLiteral("background-color: %1;").arg(color.name(QColor::HexRgb)));
        m_accentColorPreview->setToolTip(m_accentColor);
    } else {
        m_accentColorPreview->setStyleSheet(QString());
        m_accentColorPreview->setToolTip(tr("Default"));
    }
}

void SettingsDialog::exportConfig()
{
    Settings& settings = Settings::instance();
    settings.sync();

    const QString sourcePath = Settings::profileSettingsPath(settings.activeProfile());
    const QString suggestedPath = QFileInfo(sourcePath).absolutePath() + QStringLiteral("/FileCommander-export.ini");
    const QString destinationPath = QFileDialog::getSaveFileName(this, tr("Export Settings"), suggestedPath,
                                                                 tr("INI files (*.ini);;All files (*.*)"));
    if (destinationPath.isEmpty()) {
        return;
    }
    if (sameFilePath(sourcePath, destinationPath)) {
        QMessageBox::warning(this, tr("Export Settings"),
                             tr("The export file must not be the active settings file itself."));
        return;
    }
    if (QFile::exists(destinationPath) && !QFile::remove(destinationPath)) {
        QMessageBox::critical(this, tr("Export Settings"),
                              tr("Cannot overwrite the selected file:\n%1").arg(destinationPath));
        return;
    }
    if (!QFile::copy(sourcePath, destinationPath)) {
        QMessageBox::critical(this, tr("Export Settings"), tr("Cannot export settings to:\n%1").arg(destinationPath));
        return;
    }
    QMessageBox::information(this, tr("Export Settings"), tr("Settings exported to:\n%1").arg(destinationPath));
}

void SettingsDialog::importConfig()
{
    const QString sourcePath =
        QFileDialog::getOpenFileName(this, tr("Import Settings"), QString(), tr("INI files (*.ini);;All files (*.*)"));
    if (sourcePath.isEmpty()) {
        return;
    }

    const QString destinationPath = Settings::profileSettingsPath(Settings::instance().activeProfile());
    if (sameFilePath(sourcePath, destinationPath)) {
        QMessageBox::warning(this, tr("Import Settings"), tr("The selected file is already the active settings file."));
        return;
    }
    const QMessageBox::StandardButton answer = QMessageBox::question(
        this, tr("Import Settings"),
        tr("Replace the active profile's settings file with:\n%1\n\nUnsaved changes in this dialog will not be "
           "applied to the imported file.")
            .arg(sourcePath));
    if (answer != QMessageBox::Yes) {
        return;
    }
    if (QFile::exists(destinationPath) && !QFile::remove(destinationPath)) {
        QMessageBox::critical(this, tr("Import Settings"),
                              tr("Cannot overwrite the active settings file:\n%1").arg(destinationPath));
        return;
    }
    if (!QFile::copy(sourcePath, destinationPath)) {
        QMessageBox::critical(this, tr("Import Settings"), tr("Cannot import settings from:\n%1").arg(sourcePath));
        return;
    }

    m_configImported = true;
    QMessageBox::information(this, tr("Import Settings"),
                             tr("Settings imported. Restart FileCommander for the imported settings to take "
                                "effect."));
}

}  // namespace fc
