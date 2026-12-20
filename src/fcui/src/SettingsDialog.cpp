#include "fcui/SettingsDialog.h"

#include <QPointer>
#include "AppearanceEditor.h"

#include "fccore/Settings.h"
#include "fcui/ActionIcons.h"
#include "fcui/ExternalPreviewer.h"
#include "fcui/IconPickerDialog.h"
#include "fcui/TcColorScheme.h"
#include "fcui/TcSettingsImport.h"
#include "fcui/TcUsercmdImport.h"
#include "fcui/ThemeManager.h"
#include "fcui/ToolbarEditorDialog.h"
#include "fcui/ToolbarTcBar.h"
#include "fcui/ToolbarDcBar.h"
#include "fcui/VfsCredentialsDialog.h"
#include "fcwin/IconLibrary.h"
#include "fcwin/MasterPasswordStore.h"
#include "fcwin/PluginSdk.h"
#include "fcwin/VfsProvider.h"

#include <QAbstractButton>
#include <QCheckBox>
#include <QColor>
#include <QColorDialog>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QClipboard>
#include <QApplication>
#include <QFontComboBox>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequenceEdit>
#include <QAbstractItemModel>
#include <QLabel>
#include <QLineEdit>
#include <QShortcut>
#include <QListWidget>
#include <QMessageBox>
#include <QPalette>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QPushButton>
#include <QSet>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTimer>
#include <QTreeWidget>
#include <QUuid>
#include <QVBoxLayout>
#include <QSaveFile>
#include <QTemporaryFile>

#include <algorithm>
#include <functional>
#include <optional>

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
    {"edit", "Edit", "F4"},
    {"toggleViewer", "Toggle Viewer", "Ctrl+Q"},
    {"flatView", "Flat View", "Ctrl+B"},
    {"delete", "Delete to Recycle Bin", "F8"},
    {"newFolder", "New Folder", "F7"},
    {"rename", "Rename", "F2"},
    {"duplicate", "Duplicate", "Ctrl+Shift+D"},
    {"findPanel", "Find Panel (live filter)", "Ctrl+F"},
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
    {"diskAnalyzer", "Disk Analyzer...", "Ctrl+Shift+G"},
    {"developerTools", "Developer Tools...", "Ctrl+F3"},
    {"userMenu", "User Menu...", "F9"},
    // Extended registry (docs/HOTKEYS-FC-AUDIT.md): previously baked-in
    // bindings plus defaults for actions that had none.
    {"permanentDelete", "Delete Permanently", "Shift+Delete"},
    {"newFile", "New File", "Shift+F4"},
    {"properties", "Properties", "Alt+Return"},
    {"selectMask", "Select by Mask...", "Ctrl+Shift+M"},
    {"selectRegex", "Select by Regular Expression...", "Ctrl+Shift+R"},
    {"compareDirs", "Compare Directories...", "Ctrl+Shift+C"},
    {"undo", "Undo Last Operation", "Ctrl+Z"},
    {"redo", "Redo Last Operation", "Ctrl+Y"},
    {"commandPalette", "Command Palette...", "Ctrl+Shift+P"},
    {"copyPath", "Copy Path", "Ctrl+Alt+C"},
    {"copyNames", "Copy Names", "Ctrl+Alt+N"},
    {"copyFiles", "Copy Files to Clipboard", "Ctrl+C"},
    {"cutFiles", "Cut Files to Clipboard", "Ctrl+X"},
    {"pasteFiles", "Paste Files from Clipboard", "Ctrl+V"},
    {"attributes", "Change Attributes...", "Ctrl+Shift+A"},
    {"runas", "Run as Administrator", "Ctrl+Shift+Return"},
    {"embeddedTerminal", "Toggle Embedded Terminal", "Ctrl+`"},
    {"newWindow", "New Window", "Ctrl+N"},
    {"settings", "Settings...", "Ctrl+,"},
    {"address", "Focus Address Bar", "Ctrl+L"},
    {"focusCommandLine", "Focus Command Line", "Ctrl+K"},
    {"orientation", "Toggle Panel Arrangement", "Ctrl+Shift+L"},
    {"fourPanes", "Four Panels", "Ctrl+Shift+Q"},
    {"columnMode", "OneCommander Mode", "`"},
    {"copyMultiple", "Copy to Multiple Targets...", "Ctrl+Alt+M"},
    {"addToCollection", "Add Selected to Collection...", "Ctrl+Shift+J"},
    {"openWith", "Open With...", "Ctrl+Shift+O"},
    {"createArchive", "Create Archive from Selected...", "Alt+A"},
    {"testArchive", "Test Archive", "Alt+Shift+E"},
    {"archiveProperties", "Archive Properties...", "Alt+Shift+P"},
    {"replaceInArchive", "Replace in Archive...", "Ctrl+Alt+E"},
    {"addFilesToArchive", "Add Files to Archive...", "Alt+Shift+A"},
    {"deleteFromArchive", "Delete from Archive", "Alt+Shift+D"},
    {"renameInArchive", "Rename in Archive", "Ctrl+Alt+R"},
    {"convertImages", "Convert Images...", "Ctrl+Shift+I"},
    {"lanTransfer", "Send via LAN...", "Ctrl+Alt+L"},
    {"export", "Export Listing...", "Ctrl+Shift+E"},
    {"diskTools", "Disk Tools...", "Ctrl+Shift+K"},
    {"folderIntelligence", "Folder Intelligence...", "Alt+Shift+I"},
    {"sync", "Synchronize Directories...", "Alt+Shift+Y"},
    {"gitHistory", "Git History...", "Alt+Shift+H"},
    {"gitPull", "Git Pull", "Alt+Shift+U"},
    {"gitPush", "Git Push", "Ctrl+Alt+U"},
    {"perfMonitor", "Performance Monitor...", "Alt+Shift+F"},
    {"treeExport", "Export Directory Tree...", "Alt+Shift+T"},
    {"createSymlink", "Create Symbolic Link...", "Alt+Shift+L"},
    {"createJunction", "Create Junction...", "Alt+Shift+J"},
    {"createHardLink", "Create Hard Link...", "Ctrl+Alt+H"},
    {"locking", "Show Locking Processes...", "Alt+Shift+K"},
    {"compareFiles", "Compare Files...", "Ctrl+Alt+F"},
    {"history", "Operation History...", "Ctrl+Shift+Y"},
    {"wipe", "Wipe...", "Ctrl+Shift+W"},
    {"split", "Split File...", "Alt+Shift+S"},
    {"combine", "Combine Parts", "Alt+Shift+B"},
    {"streams", "Data Streams...", "Ctrl+Alt+S"},
    {"copyBaseNames", "Copy Names Without Extension", "Ctrl+Alt+B"},
    {"pastePath", "Paste Path from Clipboard", "Ctrl+Alt+V"},
    {"shortcut", "Create Shortcut...", "Ctrl+Shift+S"},
    {"profiles", "Profiles...", "Alt+Shift+R"},
    {"about", "About FileCommander", "Ctrl+Alt+A"},
    {"keyboardShortcuts", "Keyboard Shortcuts", "F1"},
    {"indexFiles", "Index Files", "Ctrl+Alt+I"},
    {"folderSizes", "Calculate Folder Sizes", "Alt+Shift+G"},
    {"saveWorkspace", "Save Workspace...", "Alt+Shift+W"},
    {"gitBash", "Open Git Bash Here", "Ctrl+Shift+B"},
    {"operationsDock", "Toggle Operations Panel", "Alt+Shift+O"},
    {"stagingDock", "Toggle Staging Panel", "Ctrl+Alt+J"},
};

void setComboBoxData(QComboBox* combo, const QVariant& data)
{
    const int index = combo->findData(data);
    combo->setCurrentIndex(index >= 0 ? index : 0);
}

// System monitor normalization mirrors SystemMonitorBar: unknown ids are
// dropped, duplicates removed and missing ids appended in default order.
const QStringList& defaultMonitorMetricOrder()
{
    static const QStringList order = {QStringLiteral("cpu"), QStringLiteral("ram"), QStringLiteral("gpu")};
    return order;
}

bool isKnownMonitorMetric(const QString& metric)
{
    return defaultMonitorMetricOrder().contains(metric);
}

QStringList normalizeMonitorMetricOrder(const QString& raw)
{
    QStringList result;
    const QStringList parts = raw.split(u',', Qt::SkipEmptyParts);
    for (const QString& part : parts)
    {
        const QString id = part.trimmed().toLower();
        if (isKnownMonitorMetric(id) && !result.contains(id))
        {
            result.append(id);
        }
    }
    for (const QString& id : defaultMonitorMetricOrder())
    {
        if (!result.contains(id))
        {
            result.append(id);
        }
    }
    return result;
}

QString normalizeMonitorMetricMode(const QString& raw)
{
    const QString mode = raw.trimmed().toLower();
    if (mode == QLatin1String("percent") || mode == QLatin1String("graph")
        || mode == QLatin1String("combo"))
    {
        return mode;
    }
    return QStringLiteral("combo");
}

QString normalizeMonitorPosition(const QString& raw)
{
    const QString position = raw.trimmed().toLower();
    if (position == QLatin1String("bottom") || position == QLatin1String("top")
        || position == QLatin1String("title"))
    {
        return position;
    }
    return QStringLiteral("bottom");
}

QString monitorMetricLabel(const QString& metric)
{
    if (metric == QLatin1String("cpu"))
        return QStringLiteral("CPU");
    if (metric == QLatin1String("ram"))
        return QStringLiteral("RAM");
    if (metric == QLatin1String("gpu"))
        return QStringLiteral("GPU");
    return metric.toUpper();
}

QStringList defaultToolbarActionIds()
{
    QStringList ids;
    const QList<ToolbarDef> defs = ToolbarDefinitions::defaultMainToolbar();
    if (!defs.isEmpty())
    {
        for (const ToolbarButtonDef& button : defs.first().buttons)
        {
            if (button.type == ToolbarButtonType::Action && !button.id.isEmpty())
            {
                ids.append(button.id);
            }
        }
    }
    return ids;
}

QString settingsButtonText(const ToolbarButtonDef& def)
{
    QString main;
    QString type;
    switch (def.type)
    {
    case ToolbarButtonType::Action:
        main = !def.label.isEmpty() ? def.label : (!def.id.isEmpty() ? def.id : QStringLiteral("(no id)"));
        type = QStringLiteral("Action");
        break;
    case ToolbarButtonType::Program:
        main = !def.label.isEmpty() ? def.label
                                    : (!def.command.isEmpty() ? QFileInfo(def.command).fileName()
                                                              : QStringLiteral("(no command)"));
        type = QStringLiteral("Program");
        break;
    case ToolbarButtonType::Script:
        main = !def.label.isEmpty() ? def.label
                                    : (!def.command.isEmpty() ? QFileInfo(def.command).fileName()
                                                              : QStringLiteral("(no script)"));
        type = QStringLiteral("Script");
        break;
    case ToolbarButtonType::Separator:
        return def.separatorStyle == 1 ? QStringLiteral("Space")
               : def.separatorStyle == 2 ? QStringLiteral("Line break")
                                         : QStringLiteral("Separator");
    case ToolbarButtonType::Submenu:
        main = !def.label.isEmpty() ? def.label : QStringLiteral("Submenu");
        type = QStringLiteral("Submenu");
        break;
    }
    return QStringLiteral("%1  [%2]").arg(main, type);
}

bool sameFilePath(const QString& lhs, const QString& rhs)
{
    const QString left = QFileInfo(lhs).canonicalFilePath();
    const QString right = QFileInfo(rhs).canonicalFilePath();
    if (!left.isEmpty() && !right.isEmpty()) {
        return left.compare(right, Qt::CaseInsensitive) == 0;
    }
    return QFileInfo(lhs).absoluteFilePath().compare(QFileInfo(rhs).absoluteFilePath(), Qt::CaseInsensitive) == 0;
}

bool settingsButtonMatches(const ToolbarButtonDef& def, const QString& filter)
{
    if (filter.isEmpty()) return true;
    const QString haystack = QStringList{def.label, def.command, def.scriptPath, def.shortcut, def.id}.join(u'\n');
    if (haystack.contains(filter, Qt::CaseInsensitive)) return true;
    for (const ToolbarButtonDef& child : def.children)
        if (settingsButtonMatches(child, filter)) return true;
    return false;
}

struct ToolbarConfigLoadResult
{
    QList<ToolbarDef> definitions;
    QString error;
    bool valid = true;
};

bool validateToolbarPrimaryFile(const QString& path, QString* error)
{
    QFile source(path);
    if (!source.open(QIODevice::ReadOnly))
    {
        if (error != nullptr) *error = QObject::tr("Could not open %1").arg(path);
        return false;
    }
    const QByteArray contents = source.readAll();
    const QString suffix = QFileInfo(path).suffix();
    QTemporaryFile staged(QDir(QFileInfo(path).absolutePath())
                              .filePath(QStringLiteral(".fc-toolbar-validate-XXXXXX.%1").arg(suffix)));
    if (!staged.open() || staged.write(contents) != contents.size() || !staged.flush())
    {
        if (error != nullptr) *error = QObject::tr("Could not validate toolbar definition %1").arg(path);
        return false;
    }
    QString validationError;
    const auto validated = ToolbarDefinitions::loadFromFile(staged.fileName(), &validationError);
    Q_UNUSED(validated);
    if (error != nullptr) *error = validationError;
    return validationError.isEmpty();
}

ToolbarConfigLoadResult loadToolbarConfig()
{
    const QString jsonPath = ToolbarDefinitions::filePath();
    const QString xmlPath = ToolbarDefinitions::legacyFilePath();
    const bool hasJson = QFileInfo::exists(jsonPath);
    const bool hasJsonBackup = QFileInfo::exists(jsonPath + QStringLiteral(".bak"));
    const bool hasXml = QFileInfo::exists(xmlPath);
    const bool hasXmlBackup = QFileInfo::exists(xmlPath + QStringLiteral(".bak"));
    if (!hasJson && !hasJsonBackup && !hasXml && !hasXmlBackup)
    {
        return {ToolbarDefinitions::defaultMainToolbar(), {}, true};
    }

    const bool useJson = hasJson || hasJsonBackup;
    const bool hasPrimary = useJson ? hasJson : hasXml;
    const QString path = useJson ? jsonPath : xmlPath;
    ToolbarConfigLoadResult result;
    QString primaryError;
    if (hasPrimary && !validateToolbarPrimaryFile(path, &primaryError))
    {
        QString fallbackError;
        result.definitions = ToolbarDefinitions::loadFromFile(path, &fallbackError);
        result.valid = false;
        result.error = QObject::tr("The toolbar definition %1 is invalid: %2. Import a valid definition or reset toolbars explicitly before saving.")
                           .arg(path, primaryError);
        return result;
    }

    QString loadError;
    result.definitions = ToolbarDefinitions::loadFromFile(path, &loadError);
    if (!loadError.isEmpty())
    {
        result.valid = false;
        result.error = loadError;
        return result;
    }
    if (!useJson)
    {
        // Valid XML migration remains owned by the model's normal loader.
        result.definitions = ToolbarDefinitions::load();
    }
    return result;
}

bool restoreImportedFile(const QString& destination, const QString& backup, bool existed, QString* error)
{
    if (!existed)
    {
        if (QFileInfo::exists(destination) && !QFile::remove(destination))
        {
            if (error != nullptr) *error = QObject::tr("Could not remove incomplete import %1").arg(destination);
            return false;
        }
        return true;
    }
    if (!QFileInfo::exists(backup))
    {
        if (error != nullptr) *error = QObject::tr("The recovery backup is missing: %1").arg(backup);
        return false;
    }
    QFile source(backup);
    if (!source.open(QIODevice::ReadOnly))
    {
        if (error != nullptr) *error = QObject::tr("Could not restore %1; recovery data remains at %2").arg(destination, backup);
        return false;
    }
    const QByteArray contents = source.readAll();
    if (source.error() != QFileDevice::NoError)
    {
        if (error != nullptr) *error = QObject::tr("Could not read recovery data at %1").arg(backup);
        return false;
    }
    QSaveFile restored(destination);
    if (!restored.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        restored.write(contents) != contents.size() || !restored.commit())
    {
        if (error != nullptr) *error = QObject::tr("Could not restore %1; recovery data remains at %2").arg(destination, backup);
        return false;
    }
    source.close();
    if (!QFile::remove(backup))
    {
        if (error != nullptr) *error = QObject::tr("Restored %1, but could not remove the recovery copy %2").arg(destination, backup);
        return false;
    }
    return true;
}

void settingsAssignFreshUids(ToolbarButtonDef& def)
{
    def.uid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    def.shortcut.clear();
    for (ToolbarButtonDef& child : def.children) settingsAssignFreshUids(child);
}

void settingsEnsureUids(ToolbarButtonDef& def)
{
    if (def.uid.isEmpty()) def.uid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    for (ToolbarButtonDef& child : def.children) settingsEnsureUids(child);
}

}  // namespace

SettingsDialog::SettingsDialog(QWidget* parent) : QDialog(parent)
{
    setWindowTitle(tr("Settings"));
    // Freely resizable: the pages live in scroll areas, so even a very
    // narrow dialog stays usable instead of clipping its content. The
    // chosen geometry is restored on the next open (see done()).
    setMinimumSize(320, 240);
    setMaximumSize(QSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX));

    m_themeCombo = new QComboBox(this);
    m_themeCombo->addItem(tr("Gray (default)"), QStringLiteral("dark"));
    m_themeCombo->addItem(tr("System"), QStringLiteral("system"));
    m_themeCombo->addItem(tr("Custom (TC color scheme)"), QStringLiteral("custom"));

    m_fontCombo = new QFontComboBox(this);
    m_fontSizeSpin = new QSpinBox(this);
    m_fontSizeSpin->setRange(6, 24);
    m_fontSizeSpin->setSuffix(tr(" pt"));
    m_fontZoomSpin = new QSpinBox(this);
    m_fontZoomSpin->setRange(50, 250);
    m_fontZoomSpin->setSingleStep(5);
    m_fontZoomSpin->setSuffix(tr(" %"));
    m_fontZoomSpin->setToolTip(tr("Scales the interface font (also Ctrl+mouse wheel in the panels)"));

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
        const QString key = QStringLiteral("appearance/accentColor");
        const QVariant original = Settings::instance().value(key);
        auto* dialog = new QColorDialog(initial, this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setOption(QColorDialog::DontUseNativeDialog);
        dialog->setWindowTitle(tr("Select Accent Color"));
        const auto apply = [this, key](const QColor& chosen) {
            m_accentColor = chosen.name(QColor::HexRgb);
            updateAccentColorUi();
            previewSetValue(key, m_accentColor);
        };
        connect(dialog, &QColorDialog::currentColorChanged, this, apply);
        connect(dialog, &QColorDialog::colorSelected, this, apply);
        connect(dialog, &QDialog::rejected, this, [this, key, original] {
            if (Settings::instance().value(key) == m_accentColor)
            {
                previewSetValue(key, original);
            }
            m_accentColor = Settings::instance().value(key).toString();
            updateAccentColorUi();
        });
        dialog->QDialog::open();
    });
    connect(m_accentColorResetButton, &QPushButton::clicked, this, [this] {
        m_accentColor.clear();
        updateAccentColorUi();
        previewSetValue(QStringLiteral("appearance/accentColor"), {});
    });

    auto* appearancePage = new QTabWidget(this);
    auto* generalAppearance = new QWidget(appearancePage);
    appearancePage->addTab(generalAppearance, tr("General"));
    auto* appearanceForm = new QFormLayout(generalAppearance);
    appearanceForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    appearancePage->addTab(fcappearance::createEditor(appearancePage,
        [](const QString& key) { return Settings::instance().value(key); },
        [this](const QString& key, const QVariant& value) { previewSetValue(key, value); }),
        tr("Fonts and colors"));
    appearanceForm->addRow(tr("Theme:"), m_themeCombo);
    appearanceForm->addRow(tr("Font:"), m_fontCombo);
    appearanceForm->addRow(tr("Font size:"), m_fontSizeSpin);
    appearanceForm->addRow(tr("Interface zoom:"), m_fontZoomSpin);
    m_synchronizeZoomCheck = new QCheckBox(tr("Synchronize zoom between panels"), this);
    appearanceForm->addRow(m_synchronizeZoomCheck);
    m_resetZoomButton = new QPushButton(tr("Reset Zoom (font + panel icons + Places)"), this);
    appearanceForm->addRow(QString(), m_resetZoomButton);
    connect(m_resetZoomButton, &QPushButton::clicked, this, [this] {
        if (!m_previewEnabled || m_configImported)
        {
            return;
        }
        const QSignalBlocker zoomBlocker(m_fontZoomSpin);
        const QSignalBlocker iconBlocker(m_iconSizeSpin);
        m_fontZoomSpin->setValue(100);
        m_iconSizeSpin->setValue(48);
        QSignalBlocker batch(this);
        for (int paneIndex = 0; paneIndex < 4; ++paneIndex)
        {
            previewSetValue(QStringLiteral("view/fontZoomPane%1").arg(paneIndex), {});
        }
        previewSetValue(QStringLiteral("view/placesFontZoom"), {});
        previewSetValue(QStringLiteral("view/iconSizePx"), {});
        previewSetValue(QStringLiteral("view/fontZoom"), 100);
        batch.unblock();
        emit appearancePreview();
    });
    appearanceForm->addRow(tr("Accent color:"), accentRow);
    auto* accentHint = new QLabel(tr("A custom accent overrides the highlight color in all themes, including TC schemes. "
                                     "Click Default to restore the theme’s highlight color."), generalAppearance);
    accentHint->setWordWrap(true);
    appearanceForm->addRow(accentHint);

    // Total Commander color schemes as themes: every combo item carries
    // its palette JSON; applying selects the "custom" theme.
    m_tcSchemeCombo = new QComboBox(this);
    for (const QString& name : TcColorScheme::builtinSchemeNames())
    {
        const QJsonObject palette = TcColorScheme::builtinScheme(name);
        m_tcSchemeCombo->addItem(
            name, QString::fromUtf8(QJsonDocument(palette).toJson(QJsonDocument::Compact)));
    }
    auto* applySchemeButton = new QPushButton(tr("Apply as Theme"), this);
    auto* loadSchemeButton = new QPushButton(tr("Load Scheme File..."), this);
    auto* schemeRow = new QHBoxLayout();
    schemeRow->addWidget(m_tcSchemeCombo, 1);
    schemeRow->addWidget(applySchemeButton);
    schemeRow->addWidget(loadSchemeButton);
    connect(applySchemeButton, &QPushButton::clicked, this, &SettingsDialog::applyTcColorScheme);
    connect(loadSchemeButton, &QPushButton::clicked, this, &SettingsDialog::loadTcColorSchemeFile);
    appearanceForm->addRow(tr("TC color scheme:"), schemeRow);

    m_showHiddenCheck = new QCheckBox(tr("Show hidden and system files"), this);
    m_confirmDeleteCheck = new QCheckBox(tr("Confirm permanent deletion"), this);
    m_indexFilesCheck = new QCheckBox(tr("Index files for fast search"), this);
    m_countFolderSizesCheck = new QCheckBox(tr("Calculate folder sizes"), this);
    m_exactFileSizesCheck = new QCheckBox(tr("Show exact file sizes (bytes)"), this);
    m_showNavButtonsCheck = new QCheckBox(tr("Show navigation buttons (Back/Forward/Up)"), this);
    m_showRefreshButtonCheck = new QCheckBox(tr("Show refresh button"), this);
    m_showTreeButtonCheck = new QCheckBox(tr("Show directory tree button"), this);
    m_smartWorkspaceCheck = new QCheckBox(tr("Restore smart workspace on startup"), this);
    m_smartWorkspaceCheck->setToolTip(tr("Takes effect on the next start"));
    m_thumbnailsCheck = new QCheckBox(tr("Generate thumbnails"), this);
    m_showCommandLineCheck = new QCheckBox(tr("Show panel command line"), this);
    // Ported from Total Commander's Wincmd.ini ([Configuration]
    // ShowCentury/DirBrackets and the SpaceMovesDown behavior).
    m_showCenturyCheck = new QCheckBox(tr("Show century in dates (four-digit year)"), this);
    m_dirBracketsCheck = new QCheckBox(tr("Show directory names in brackets"), this);
    m_spaceMovesDownCheck = new QCheckBox(tr("Space moves the cursor down after marking"), this);
    m_historyLenSpin = new QSpinBox(this);
    m_historyLenSpin->setRange(5, 500);
    m_historyLenSpin->setToolTip(tr("How many recently visited folders are kept in the history"));
    m_statusBarCheck = new QCheckBox(tr("Show status bar"), this);
    m_tabHeaderCheck = new QCheckBox(tr("Show tab header"), this);
    m_tabShapeCombo = new QComboBox(this);
    m_tabShapeCombo->addItem(tr("Rounded"), QStringLiteral("rounded"));
    m_tabShapeCombo->addItem(tr("Rectangular (classic)"), QStringLiteral("square"));
    m_tabShapeCombo->setToolTip(tr("Shape of the file panel tabs"));
    m_tabShapeCombo->setAccessibleName(tr("Tab shape"));
    m_verifySftpHostKeysCheck = new QCheckBox(tr("Verify SFTP host keys (trust on first use)"), this);
    m_verifySftpHostKeysCheck->setToolTip(
        tr("Keys are stored in %1 (under the executable folder); a changed key blocks the connection. "
           "SFTP key authentication uses the sftp/privateKeyPath setting (unencrypted keys only; "
           "encrypted keys belong in an ssh-agent)")
            .arg(QDir::toNativeSeparators(
                QDir(Settings::dataDirectory()).filePath(QStringLiteral("config/known_hosts.sftp")))));
    m_singleInstanceCheck = new QCheckBox(tr("Single instance (forward new launches to the first window)"), this);
    m_singleInstanceCheck->setToolTip(tr("Takes effect on the next start"));
    m_minimizeToTrayCheck = new QCheckBox(tr("Minimize to tray instead of closing (Quit from the File menu or tray menu)"), this);
    m_explorerIntegrationCheck =
        new QCheckBox(tr("Use FileCommander as default file manager (folders and Win+E)"), this);
    m_explorerIntegrationCheck->setToolTip(
        tr("Registers the folder handler and the Win+E shortcut in HKCU without administrator rights; "
           "also installs a separate low-level hook"));
    m_dialogTabBarCheck = new QCheckBox(tr("Show FileCommander tab bar in Open/Save dialogs"), this);
    m_dialogTabBarCheck->setToolTip(
        tr("Shows an external bottom tab bar under the system Open/Save dialogs"));
    m_explorerOpenModeCombo = new QComboBox(this);
    m_explorerOpenModeCombo->addItem(tr("Open in a new tab"), QStringLiteral("tab"));
    m_explorerOpenModeCombo->addItem(tr("Open in a new window"), QStringLiteral("window"));
    m_explorerOpenModeCombo->setToolTip(
        tr("When FileCommander is the default file manager: new tab forwards folder opens to the running window; "
           "new window opens a separate FileCommander window"));
    connect(m_explorerIntegrationCheck, &QCheckBox::toggled, m_explorerOpenModeCombo, &QWidget::setEnabled);
    m_iconSizeSpin = new QSpinBox(this);
    m_iconSizeSpin->setRange(16, 256);
    m_iconSizeSpin->setSuffix(tr(" px"));
    m_iconSizeSpin->setToolTip(tr("Default icon size in the panels (icon-based view modes)"));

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

    m_orientationCombo = new QComboBox(this);
    m_orientationCombo->addItem(tr("Side by side"), static_cast<int>(Qt::Horizontal));
    m_orientationCombo->addItem(tr("Stacked"), static_cast<int>(Qt::Vertical));
    m_paneCountCombo = new QComboBox(this);
    m_paneCountCombo->addItem(tr("2 panels"), 2);
    m_paneCountCombo->addItem(tr("4 panels"), 4);

    m_highlightNewItemsCheck =
        new QCheckBox(tr("Highlight recently modified items (panels and Places tree)"), this);
    m_highlightNewItemsCheck->setToolTip(
        tr("Use one text color for the first hour after modification and another for the rest of the period."));
    m_highlightNewMaxAgeSpin = new QSpinBox(this);
    m_highlightNewMaxAgeSpin->setRange(1, 8760);
    m_highlightNewMaxAgeSpin->setSuffix(tr(" h"));
    m_highlightNewMaxAgeSpin->setToolTip(
        tr("Stop highlighting items this many hours after their last modification."));
    connect(m_highlightNewItemsCheck, &QCheckBox::toggled, this, [this](bool checked) {
        m_highlightNewMaxAgeSpin->setEnabled(checked);
    });

    auto* panelsPage = new QWidget(this);
    auto* panelsForm = new QFormLayout(panelsPage);
    panelsForm->addRow(m_showHiddenCheck);
    panelsForm->addRow(m_confirmDeleteCheck);
    panelsForm->addRow(m_indexFilesCheck);
    panelsForm->addRow(m_countFolderSizesCheck);
    panelsForm->addRow(m_exactFileSizesCheck);
    panelsForm->addRow(m_showCenturyCheck);
    panelsForm->addRow(m_dirBracketsCheck);
    panelsForm->addRow(m_spaceMovesDownCheck);
    panelsForm->addRow(tr("History length:"), m_historyLenSpin);
    panelsForm->addRow(m_statusBarCheck);
    panelsForm->addRow(m_tabHeaderCheck);
    panelsForm->addRow(tr("Tab shape:"), m_tabShapeCombo);
    panelsForm->addRow(m_showNavButtonsCheck);
    panelsForm->addRow(m_showRefreshButtonCheck);
    panelsForm->addRow(m_showTreeButtonCheck);
    panelsForm->addRow(m_smartWorkspaceCheck);
    panelsForm->addRow(m_thumbnailsCheck);
    panelsForm->addRow(m_showCommandLineCheck);
    panelsForm->addRow(m_verifySftpHostKeysCheck);
    panelsForm->addRow(m_singleInstanceCheck);
    panelsForm->addRow(m_minimizeToTrayCheck);
    panelsForm->addRow(m_explorerIntegrationCheck);
    panelsForm->addRow(tr("Explorer folder opening:"), m_explorerOpenModeCombo);
    panelsForm->addRow(m_dialogTabBarCheck);
    panelsForm->addRow(tr("Default view mode:"), m_viewModeCombo);
    panelsForm->addRow(tr("Panel icon size:"), m_iconSizeSpin);
    panelsForm->addRow(tr("Panel arrangement:"), m_orientationCombo);
    panelsForm->addRow(tr("Panel count:"), m_paneCountCombo);
    panelsForm->addRow(m_highlightNewItemsCheck);
    panelsForm->addRow(tr("Highlight duration:"), m_highlightNewMaxAgeSpin);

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
    // Roughly five times the default field: long command templates and
    // paths stay readable. Narrow dialogs scroll the page instead of
    // squeezing the buttons onto the field.
    m_previewCommandEdit->setMinimumWidth(600);
    m_viewerCacheSpin = new QSpinBox(this);
    m_viewerCacheSpin->setRange(16, 2048);
    m_viewerCacheSpin->setSuffix(tr(" MiB"));
    m_viewerCacheSpin->setToolTip(tr("Memory budget for the image viewer decode cache"));
    m_slideshowIntervalSpin = new QSpinBox(this);
    m_slideshowIntervalSpin->setRange(1, 3600);
    m_slideshowIntervalSpin->setSuffix(tr(" s"));
    m_slideshowIntervalSpin->setToolTip(tr("Seconds between images in the viewer slideshow"));
    // Ported from the Total Commander Lister ([Lister] Wrap, ShrinkBitmap,
    // CenterBitmap and the margins).
    m_viewerWordWrapCheck = new QCheckBox(tr("Wrap long lines in the text viewer"), this);
    m_viewerShrinkCheck = new QCheckBox(tr("Shrink large images to fit the viewer"), this);
    m_viewerCenterCheck = new QCheckBox(tr("Center images in the viewer"), this);
    m_viewerMarginSpin = new QSpinBox(this);
    m_viewerMarginSpin->setRange(0, 200);
    m_viewerMarginSpin->setSuffix(tr(" px"));
    m_viewerMarginSpin->setToolTip(tr("Content margin around text and images (0 = no margin)"));
    auto* browsePreviewButton = new QPushButton(tr("Browse..."), this);
    auto* detectPreviewButton = new QPushButton(tr("Detect"), this);
    auto* previewRow = new QHBoxLayout();
    // The field takes about five times the width of a button and can still
    // shrink when the dialog is narrowed (no hard minimum width).
    previewRow->addWidget(m_previewCommandEdit, 5);
    previewRow->addSpacing(12); // keep the field detached from the buttons
    previewRow->addWidget(browsePreviewButton);
    previewRow->addWidget(detectPreviewButton);

    m_editorCommandEdit = new QLineEdit(this);
    m_editorCommandEdit->setPlaceholderText(tr("e.g. notepad++.exe %f  (empty = built-in viewer)"));
    auto* browseEditorButton = new QPushButton(tr("Browse..."), this);
    auto* editorRow = new QHBoxLayout();
    editorRow->addWidget(m_editorCommandEdit, 5);
    editorRow->addSpacing(12);
    editorRow->addWidget(browseEditorButton);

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
    m_speedLimitSpin = new QSpinBox(this);
    m_speedLimitSpin->setRange(0, 1024);
    m_speedLimitSpin->setSuffix(tr(" MiB/s"));
    m_speedLimitSpin->setSpecialValueText(tr("Unlimited"));
    m_speedLimitSpin->setToolTip(tr("Total throughput cap for streamed copies; 0 means unlimited"));
    m_resumeCopiesCheck = new QCheckBox(tr("Resume interrupted file copies"), this);
    m_resumeCopiesCheck->setToolTip(
        tr("Keep a .fcpartial/.fcjournal pair for an interrupted copy so a later run can continue it"));
    m_copyAclCheck = new QCheckBox(tr("Copy ACLs (owner/group/permissions) with streamed copies"), this);
    m_copyAclCheck->setToolTip(
        tr("Apply the source file's security descriptor to the copied file instead of inheriting the target folder's"));
    // Total Commander's [Configuration] UseTrash.
    m_useRecycleBinCheck = new QCheckBox(tr("Move deleted files to the Recycle Bin"), this);
    m_useRecycleBinCheck->setToolTip(tr("When off, Delete removes files permanently (with confirmation)"));

    auto* operationsPage = new QWidget(this);
    auto* operationsForm = new QFormLayout(operationsPage);
    operationsForm->addRow(tr("Parallel operations:"), m_maxParallelSpin);
    operationsForm->addRow(tr("Retry count:"), m_retryCountSpin);
    operationsForm->addRow(tr("Retry delay:"), m_retryDelaySpin);
    operationsForm->addRow(tr("When target exists:"), m_conflictPolicyCombo);
    operationsForm->addRow(m_verifyAfterCopyCheck);
    operationsForm->addRow(tr("Copy speed limit:"), m_speedLimitSpin);
    operationsForm->addRow(m_resumeCopiesCheck);
    operationsForm->addRow(m_copyAclCheck);
    operationsForm->addRow(m_useRecycleBinCheck);

    m_unrarPathEdit = new QLineEdit(this);
    m_unrarPathEdit->setPlaceholderText(tr("Auto-detected when empty (UnRAR.exe)"));
    auto* browseUnrarButton = new QPushButton(tr("Browse..."), this);
    auto* unrarRow = new QHBoxLayout();
    unrarRow->addWidget(m_unrarPathEdit, 1);
    unrarRow->addWidget(browseUnrarButton);
    connect(browseUnrarButton, &QPushButton::clicked, this, [this] {
        const QString path =
            QFileDialog::getOpenFileName(this, tr("Select UnRAR Executable"), QString(),
                                         tr("Executables (*.exe);;All files (*.*)"));
        if (!path.isEmpty())
        {
            m_unrarPathEdit->setText(QDir::toNativeSeparators(path));
        }
    });

    auto* previewPage = new QWidget(this);
    auto* previewForm = new QFormLayout(previewPage);
    previewForm->addRow(tr("Previewer command:"), previewRow);
    previewForm->addRow(tr("The selected file is appended as one argument."), new QWidget(this));
    previewForm->addRow(tr("Editor command (F4):"), editorRow);
    previewForm->addRow(tr("External editor template; %f is the file to edit. Empty selects the "
                           "built-in viewer. Default when never set: notepad.exe %f."),
                        new QWidget(this));
    previewForm->addRow(tr("UnRAR executable:"), unrarRow);
    previewForm->addRow(tr("Used to open RAR archives when the built-in reader cannot."), new QWidget(this));
    previewForm->addRow(tr("Image viewer cache:"), m_viewerCacheSpin);
    previewForm->addRow(tr("Slideshow interval:"), m_slideshowIntervalSpin);
    previewForm->addRow(m_viewerWordWrapCheck);
    previewForm->addRow(m_viewerShrinkCheck);
    previewForm->addRow(m_viewerCenterCheck);
    previewForm->addRow(tr("Content margin:"), m_viewerMarginSpin);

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
    connect(browseEditorButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Select Editor"), QString(),
                                                          tr("Programs (*.exe *.bat *.cmd *.com);;All files (*.*)"));
        if (!path.isEmpty()) {
            m_editorCommandEdit->setText(QStringLiteral("\"%1\" %f").arg(QDir::toNativeSeparators(path)));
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
                // Programmatic setKeySequence() does not emit editingFinished,
                // so apply the default through the same live-preview path.
                previewSetValue(QStringLiteral("shortcuts/%1").arg(target.id),
                                target.defaultSequence.toString());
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
                previewSetValue(QStringLiteral("shortcuts/%1").arg(row.id), row.defaultSequence.toString());
            }
        }
    });

    auto* shortcutSearch = new QLineEdit(this);
    shortcutSearch->setPlaceholderText(tr("Search by action, id or shortcut..."));
    shortcutSearch->setClearButtonEnabled(true);
    shortcutSearch->setAccessibleName(tr("Search shortcuts"));
    connect(shortcutSearch, &QLineEdit::textChanged, this, [this](const QString& text) {
        for (int rowIndex = 0; rowIndex < m_shortcutTable->rowCount(); ++rowIndex) {
            const QTableWidgetItem* labelItem = m_shortcutTable->item(rowIndex, 0);
            const QString label = labelItem != nullptr ? labelItem->text() : QString();
            const QString id = rowIndex < static_cast<int>(m_shortcutRows.size())
                                   ? m_shortcutRows.at(static_cast<std::size_t>(rowIndex)).id
                                   : QString();
            const QKeySequence sequence =
                rowIndex < static_cast<int>(m_shortcutRows.size())
                        && m_shortcutRows.at(static_cast<std::size_t>(rowIndex)).edit != nullptr
                    ? m_shortcutRows.at(static_cast<std::size_t>(rowIndex)).edit->keySequence()
                    : QKeySequence();
            const QString nativeText = sequence.toString(QKeySequence::NativeText);
            const QString portableText = sequence.toString(QKeySequence::PortableText);
            // One field searches names, ids and key combinations. The
            // compact form also matches "shiftdel" against "Shift+Del".
            const QString needle = text.trimmed();
            QString compactNeedle = needle.toLower();
            compactNeedle.remove(u' ');
            QString compactSequences = (nativeText + u' ' + portableText).toLower();
            compactSequences.remove(u' ');
            const bool matches = needle.isEmpty() || label.contains(needle, Qt::CaseInsensitive)
                || id.contains(needle, Qt::CaseInsensitive)
                || nativeText.contains(needle, Qt::CaseInsensitive)
                || portableText.contains(needle, Qt::CaseInsensitive)
                || (!compactNeedle.isEmpty() && compactSequences.contains(compactNeedle));
            m_shortcutTable->setRowHidden(rowIndex, !matches);
        }
    });

    auto* hotkeysHint = new QLabel(
        tr("The Delete key always performs Delete to Recycle Bin in addition to the Delete shortcut in the list above. "
           "Leaving a shortcut empty clears the binding (except Delete)."),
        this);
    hotkeysHint->setWordWrap(true);
    hotkeysHint->setTextFormat(Qt::PlainText);
    hotkeysHint->setAccessibleName(tr("Shortcut help"));
    {
        QPalette hintPalette = hotkeysHint->palette();
        hintPalette.setColor(QPalette::WindowText, hintPalette.color(QPalette::PlaceholderText));
        hotkeysHint->setPalette(hintPalette);
    }

    auto* hotkeysPage = new QWidget(this);
    auto* hotkeysLayout = new QVBoxLayout(hotkeysPage);
    hotkeysLayout->addWidget(shortcutSearch);
    hotkeysLayout->addWidget(m_shortcutTable, 1);
    hotkeysLayout->addWidget(hotkeysHint);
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

    m_profileCombo = new QComboBox(this);
    m_profileCombo->setToolTip(tr("Switching the profile takes effect after restarting FileCommander"));
    auto* profileNote =
        new QLabel(tr("Switching profile requires a restart."), this);

    auto* configPage = new QWidget(this);
    auto* configForm = new QFormLayout(configPage);
    configForm->addRow(profileLabel);
    configForm->addRow(tr("Active profile:"), m_profileCombo);
    configForm->addRow(profileNote);
    configForm->addRow(profilePathLabel);
    configForm->addRow(configButtonsRow);
    configForm->addRow(importHint);

    // Master password (vault) section: the shared win::MasterPasswordStore
    // (<exe>/config/vault.dat). Unlock/lock, creating the first password
    // and changing it (while unlocked, via changePassword) act
    // immediately on the shared store; they are not part of the
    // OK/Cancel preview cycle (a typed password cannot be "un-typed"
    // on Cancel).
    m_vaultEnabledCheck = new QCheckBox(tr("Ask for master password at startup (when a vault exists)"), this);
    m_vaultEnabledCheck->setToolTip(tr("Takes effect on the next start"));
    m_vaultPasswordEdit = new QLineEdit(this);
    m_vaultPasswordEdit->setEchoMode(QLineEdit::Password);
    m_vaultConfirmEdit = new QLineEdit(this);
    m_vaultConfirmEdit->setEchoMode(QLineEdit::Password);
    m_vaultStatusLabel = new QLabel(this);
    m_vaultStatusLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_vaultHintLabel = new QLabel(
        tr("To change the master password: unlock the vault, type the new password twice above and press "
           "\"Change password\". The vault is re-encrypted with a fresh salt; stored entries stay unchanged."),
        this);
    m_vaultHintLabel->setWordWrap(true);
    m_vaultSetChangeButton = new QPushButton(tr("Set password"), this);
    m_vaultUnlockButton = new QPushButton(tr("Unlock"), this);
    m_vaultLockButton = new QPushButton(tr("Lock"), this);
    auto* vaultButtonsRow = new QHBoxLayout();
    vaultButtonsRow->addWidget(m_vaultSetChangeButton);
    vaultButtonsRow->addWidget(m_vaultUnlockButton);
    vaultButtonsRow->addWidget(m_vaultLockButton);
    vaultButtonsRow->addStretch(1);

    connect(m_vaultSetChangeButton, &QPushButton::clicked, this, [this] {
        win::MasterPasswordStore& store = vaultStore();
        const QString password = m_vaultPasswordEdit->text();
        if (password.isEmpty())
        {
            QMessageBox::warning(this, tr("Master password"), tr("Master password must not be empty."));
            return;
        }
        if (password != m_vaultConfirmEdit->text())
        {
            QMessageBox::warning(this, tr("Master password"), tr("The passwords do not match."));
            return;
        }
        // Existing unlocked vault: re-encrypt under the typed new
        // password instead of creating a new vault.
        if (store.isUnlocked() && QFileInfo::exists(store.vaultPath()))
        {
            if (!store.changePassword(password))
            {
                QMessageBox::critical(this, tr("Master password"),
                                      tr("Could not change the master password:\n%1").arg(store.lastError()));
                refreshVaultUi();
                return;
            }
            // Re-keyed vault: drop the plaintext VFS credential cache so no
            // copy taken under the old master password survives the change;
            // the next login re-resolves from Credential Manager / vault.
            win::clearAllVfsCredentials();
            m_vaultPasswordEdit->clear();
            m_vaultConfirmEdit->clear();
            refreshVaultUi();
            QMessageBox::information(this, tr("Master password"), tr("Master password changed."));
            return;
        }
        // unlock() on a missing vault file creates it under this
        // password and persists it immediately.
        if (!store.unlock(password))
        {
            QMessageBox::critical(this, tr("Master password"),
                                  tr("Could not create the vault:\n%1").arg(store.lastError()));
            refreshVaultUi();
            return;
        }
        m_vaultPasswordEdit->clear();
        m_vaultConfirmEdit->clear();
        if (!m_vaultEnabledCheck->isChecked())
        {
            m_vaultEnabledCheck->setChecked(true);
            previewSetValue(QStringLiteral("vault/enabled"), true);
        }
        refreshVaultUi();
        QMessageBox::information(this, tr("Master password"),
                                 tr("Vault created and unlocked: %1")
                                     .arg(QDir::toNativeSeparators(store.vaultPath())));
    });
    connect(m_vaultUnlockButton, &QPushButton::clicked, this, [this] {
        win::MasterPasswordStore& store = vaultStore();
        if (m_vaultPasswordEdit->text().isEmpty())
        {
            QMessageBox::warning(this, tr("Master password"), tr("Enter the master password first."));
            return;
        }
        // Note: unlock() re-derives from the typed password; a wrong
        // attempt leaves the store locked (previous unlocked state, if
        // any, is discarded by the store itself).
        if (!store.unlock(m_vaultPasswordEdit->text()))
        {
            // A failed unlock leaves the store locked, so the in-memory VFS
            // credential cache must not survive either.
            win::clearAllVfsCredentials();
            QMessageBox::critical(this, tr("Master password"),
                                  tr("Could not unlock the vault:\n%1").arg(store.lastError()));
        }
        m_vaultPasswordEdit->clear();
        refreshVaultUi();
    });
    connect(m_vaultLockButton, &QPushButton::clicked, this, [this] {
        vaultStore().lock();
        // Wiping the vault's key/entries must also drop the in-memory VFS
        // credential cache, otherwise a plaintext password cached before the
        // lock would still be served by cachedVfsCredentials() in bypass of
        // the locked vault.
        win::clearAllVfsCredentials();
        m_vaultPasswordEdit->clear();
        m_vaultConfirmEdit->clear();
        refreshVaultUi();
    });

    auto* vaultBox = new QGroupBox(tr("Master password (vault)"), this);
    auto* vaultForm = new QFormLayout(vaultBox);
    vaultForm->addRow(m_vaultEnabledCheck);
    vaultForm->addRow(tr("Master password:"), m_vaultPasswordEdit);
    vaultForm->addRow(tr("Confirm:"), m_vaultConfirmEdit);
    vaultForm->addRow(tr("Status:"), m_vaultStatusLabel);
    vaultForm->addRow(vaultButtonsRow);
    vaultForm->addRow(m_vaultHintLabel);
    configForm->addRow(vaultBox);

    // Toolbars page: full in-memory editing of the toolbar layout (saved on OK),
    // including per-button custom icons from packs or own image files.
    m_settingsToolbarList = new QListWidget(this);
    m_settingsButtonList = new QListWidget(this);
    m_settingsButtonFilter = new QLineEdit(this);
    m_settingsButtonFilter->setPlaceholderText(tr("Filter buttons by name, command, script or hotkey..."));
    m_settingsButtonList->setIconSize(QSize(32, 32)); // taller rows: easier to configure
    m_settingsButtonList->setDragDropMode(QAbstractItemView::InternalMove);
    m_settingsButtonList->setDefaultDropAction(Qt::MoveAction);
    connect(m_settingsButtonList->model(), &QAbstractItemModel::rowsMoved, this,
            [this](const QModelIndex&, int, int, const QModelIndex&, int destRow) {
                reorderSettingsButtonsFromList(destRow);
            });
    auto* copyButtonsShortcut = new QShortcut(QKeySequence::Copy, m_settingsButtonList);
    copyButtonsShortcut->setContext(Qt::WidgetShortcut);
    connect(copyButtonsShortcut, &QShortcut::activated, this, [this] {
        const int index = m_currentSettingsToolbar;
        const int buttonIndex = selectedSettingsButtonIndex();
        if (index >= 0 && index < m_toolbars.size() && buttonIndex >= 0 && buttonIndex < m_toolbars.at(index).buttons.size())
            QApplication::clipboard()->setText(QString::fromUtf8(serializeToolbarButton(m_toolbars.at(index).buttons.at(buttonIndex))));
    });
    auto* pasteButtonsShortcut = new QShortcut(QKeySequence::Paste, m_settingsButtonList);
    pasteButtonsShortcut->setContext(Qt::WidgetShortcut);
    connect(pasteButtonsShortcut, &QShortcut::activated, this, [this] {
        ToolbarButtonDef pasted;
        QString error;
        if (!deserializeToolbarButton(QApplication::clipboard()->text().toUtf8(), &pasted, &error))
        {
            QMessageBox::warning(this, tr("Paste Button"), tr("The clipboard does not contain a valid toolbar button."));
            return;
        }
        settingsAssignFreshUids(pasted);
        insertSettingsButton(pasted);
    });
    m_toolbarPositionCombo = new QComboBox(this);
    m_toolbarPositionCombo->addItem(tr("Top"), QStringLiteral("top"));
    m_toolbarPositionCombo->addItem(tr("Bottom"), QStringLiteral("bottom"));
    m_toolbarPositionCombo->addItem(tr("Left"), QStringLiteral("left"));
    m_toolbarPositionCombo->addItem(tr("Right"), QStringLiteral("right"));
    m_toolbarPositionCombo->addItem(tr("Middle (between panels)"), QStringLiteral("middle"));
    m_toolbarIconSizeCombo = new QComboBox(this);
    m_toolbarIconSizeCombo->addItem(tr("Auto"), 0);
    m_toolbarIconSizeCombo->addItem(QStringLiteral("16"), 16);
    m_toolbarIconSizeCombo->addItem(QStringLiteral("24"), 24);
    m_toolbarIconSizeCombo->addItem(QStringLiteral("32"), 32);
    m_toolbarIconSizeCombo->addItem(QStringLiteral("48"), 48);
    m_toolbarTextModeCombo = new QComboBox(this);
    m_toolbarTextModeCombo->addItem(tr("Icon only"), 0);
    m_toolbarTextModeCombo->addItem(tr("Beside icon"), 1);
    m_toolbarTextModeCombo->addItem(tr("Under icon"), 2);
    m_toolbarVisibleCheck = new QCheckBox(tr("Visible"), this);

    auto* addToolbarButton = new QPushButton(tr("Add Toolbar"), this);
    auto* addDriveBarButton = new QPushButton(tr("Add Drive Bar"), this);
    m_deleteToolbarButton = new QPushButton(tr("Delete Toolbar"), this);
    m_renameToolbarButton = new QPushButton(tr("Rename..."), this);
    m_duplicateToolbarButton = new QPushButton(tr("Duplicate"), this);
    auto* toolbarLeftLayout = new QVBoxLayout();
    toolbarLeftLayout->addWidget(new QLabel(tr("Toolbars:"), this));
    toolbarLeftLayout->addWidget(m_settingsToolbarList, 1);
    toolbarLeftLayout->addWidget(addToolbarButton);
    toolbarLeftLayout->addWidget(addDriveBarButton);
    toolbarLeftLayout->addWidget(m_deleteToolbarButton);
    toolbarLeftLayout->addWidget(m_renameToolbarButton);
    toolbarLeftLayout->addWidget(m_duplicateToolbarButton);

    m_addActionButton = new QPushButton(tr("Add Action..."), this);
    m_addProgramButton = new QPushButton(tr("Add Program..."), this);
    m_addScriptButton = new QPushButton(tr("Add Script..."), this);
    m_addSeparatorButton = new QPushButton(tr("Add Separator"), this);
    m_addSubmenuButton = new QPushButton(tr("Add Submenu..."), this);
    m_editSettingsButton = new QPushButton(tr("Edit..."), this);
    m_deleteSettingsButton = new QPushButton(tr("Delete Button"), this);
    m_duplicateSettingsButton = new QPushButton(tr("Duplicate"), this);
    m_moveSettingsUpButton = new QPushButton(tr("Move Up"), this);
    m_moveSettingsDownButton = new QPushButton(tr("Move Down"), this);
    m_pickSettingsIconButton = new QPushButton(tr("Set Icon..."), this);
    m_clearSettingsIconButton = new QPushButton(tr("Clear Icon"), this);

    auto* toolbarSettingsBox = new QGroupBox(tr("Toolbar Settings"), this);
    auto* toolbarSettingsForm = new QFormLayout(toolbarSettingsBox);
    m_toolbarButtonSizeCombo = new QComboBox(this);
    m_toolbarButtonSizeCombo->addItem(tr("Auto"), 0);
    for (int size : {20, 24, 28, 32, 40, 48, 64})
    {
        m_toolbarButtonSizeCombo->addItem(QString::number(size), size);
    }
    m_toolbarBreakBeforeCheck = new QCheckBox(tr("New row (stack below previous bar on this edge)"), this);
    m_toolbarFlatCheck = new QCheckBox(tr("Flat buttons"), this);
    m_toolbarReportErrorsCheck = new QCheckBox(tr("Report launch failures"), this);
    m_toolbarMovableCheck = new QCheckBox(tr("Movable (drag to reposition)"), this);
    m_toolbarFloatableCheck = new QCheckBox(tr("Floatable (detachable palette)"), this);

    toolbarSettingsForm->addRow(tr("Position:"), m_toolbarPositionCombo);
    toolbarSettingsForm->addRow(tr("Icon size:"), m_toolbarIconSizeCombo);
    toolbarSettingsForm->addRow(tr("Button size:"), m_toolbarButtonSizeCombo);
    toolbarSettingsForm->addRow(tr("Text:"), m_toolbarTextModeCombo);
    toolbarSettingsForm->addRow(QString(), m_toolbarVisibleCheck);
    toolbarSettingsForm->addRow(QString(), m_toolbarBreakBeforeCheck);
    toolbarSettingsForm->addRow(QString(), m_toolbarFlatCheck);
    toolbarSettingsForm->addRow(QString(), m_toolbarReportErrorsCheck);
    toolbarSettingsForm->addRow(QString(), m_toolbarMovableCheck);
    toolbarSettingsForm->addRow(QString(), m_toolbarFloatableCheck);

    auto* toolbarRightLayout = new QVBoxLayout();
    toolbarRightLayout->addWidget(new QLabel(tr("Buttons:"), this));
    toolbarRightLayout->addWidget(m_settingsButtonFilter);
    toolbarRightLayout->addWidget(m_settingsButtonList, 1);
    connect(m_settingsButtonFilter, &QLineEdit::textChanged, this, [this](const QString&) {
        refreshSettingsButtonList();
    });
    auto* settingsButtonRow1 = new QHBoxLayout();
    settingsButtonRow1->addWidget(m_addActionButton);
    settingsButtonRow1->addWidget(m_addProgramButton);
    settingsButtonRow1->addWidget(m_addScriptButton);
    settingsButtonRow1->addWidget(m_addSeparatorButton);
    settingsButtonRow1->addStretch(1);
    auto* settingsButtonRow2 = new QHBoxLayout();
    settingsButtonRow2->addWidget(m_addSubmenuButton);
    settingsButtonRow2->addWidget(m_editSettingsButton);
    settingsButtonRow2->addWidget(m_deleteSettingsButton);
    settingsButtonRow2->addWidget(m_duplicateSettingsButton);
    settingsButtonRow2->addStretch(1);
    auto* settingsButtonRow3 = new QHBoxLayout();
    settingsButtonRow3->addWidget(m_moveSettingsUpButton);
    settingsButtonRow3->addWidget(m_moveSettingsDownButton);
    m_searchReplaceButton = new QPushButton(tr("Search & Replace..."), this);
    settingsButtonRow3->addWidget(m_searchReplaceButton);
    connect(m_searchReplaceButton, &QPushButton::clicked, this, [this] {
        const int index = m_currentSettingsToolbar;
        if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives)
        {
            return;
        }
        commitToolbarSettings();
        QPointer<SettingsDialog> self(this);
        ToolbarDef working = m_toolbars.at(index);
        const int count = ToolbarEditorDialog::searchReplaceInToolbar(this, working);
        if (!self)
        {
            return;
        }
        if (count > 0)
        {
            if (index >= 0 && index < m_toolbars.size() && m_toolbars.at(index).name == working.name)
            {
                m_toolbars[index] = working;
            }
            refreshSettingsButtonList();
            QMessageBox::information(this, tr("Search & Replace"),
                                     tr("%n replacement(s) made.", nullptr, count));
        }
    });
    settingsButtonRow3->addWidget(m_pickSettingsIconButton);
    settingsButtonRow3->addWidget(m_clearSettingsIconButton);
    settingsButtonRow3->addStretch(1);
    toolbarRightLayout->addLayout(settingsButtonRow1);
    toolbarRightLayout->addLayout(settingsButtonRow2);
    toolbarRightLayout->addLayout(settingsButtonRow3);
    toolbarRightLayout->addWidget(toolbarSettingsBox);

    m_iconPackEdit = new QLineEdit(this);
    m_iconPackEdit->setPlaceholderText(tr("Icon pack file (.icl/.dll/.exe/.ico) or a single image"));
    auto* browsePackButton = new QPushButton(tr("Browse..."), this);
    m_iconPackCountLabel = new QLabel(this);
    m_iconPackTargetLabel = new QLabel(this);
    m_iconPackTargetLabel->setWordWrap(true);
    m_iconPackGallery = new QListWidget(this);
    m_iconPackGallery->setViewMode(QListView::IconMode);
    m_iconPackGallery->setFlow(QListView::LeftToRight);
    m_iconPackGallery->setWrapping(false);
    m_iconPackGallery->setMovement(QListView::Static);
    m_iconPackGallery->setResizeMode(QListView::Adjust);
    m_iconPackGallery->setSelectionMode(QAbstractItemView::NoSelection);
    m_iconPackGallery->setIconSize(QSize(32, 32));
    m_iconPackGallery->setGridSize(QSize(44, 44));
    m_iconPackGallery->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_iconPackGallery->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_iconPackGallery->setFixedHeight(76);
    m_iconPackRefreshTimer = new QTimer(this);
    m_iconPackRefreshTimer->setSingleShot(true);
    m_iconPackRefreshTimer->setInterval(200);
    m_applyIconPackButton = new QPushButton(tr("Apply Pack to Toolbar"), this);
    m_clearToolbarIconsButton = new QPushButton(tr("Clear Custom Icons in Toolbar"), this);
    auto* packRow = new QHBoxLayout();
    packRow->addWidget(m_iconPackEdit, 1);
    packRow->addWidget(browsePackButton);
    auto* packButtonsRow = new QHBoxLayout();
    packButtonsRow->addWidget(m_applyIconPackButton);
    packButtonsRow->addWidget(m_clearToolbarIconsButton);
    packButtonsRow->addWidget(m_iconPackCountLabel, 1);
    auto* packHintLabel = new QLabel(
        tr("Applying replaces the icons of all buttons and submenu items of the selected "
           "toolbar with icons from this pack, in order: separators are skipped and submenu "
           "children follow their parent. After applying, you can override a single button's "
           "icon with \"Set Icon...\"."),
        this);
    packHintLabel->setWordWrap(true);
    auto* packBox = new QGroupBox(tr("Icon Pack"), this);
    auto* packLayout = new QVBoxLayout(packBox);
    packLayout->addWidget(m_iconPackTargetLabel);
    packLayout->addLayout(packRow);
    packLayout->addWidget(m_iconPackGallery);
    packLayout->addLayout(packButtonsRow);
    packLayout->addWidget(packHintLabel);

    auto* toolbarsPage = new QWidget(this);
    auto* toolbarsLayout = new QVBoxLayout(toolbarsPage);
    auto* toolbarsMainRow = new QHBoxLayout();
    toolbarsMainRow->addLayout(toolbarLeftLayout);
    toolbarsMainRow->addLayout(toolbarRightLayout, 1);
    toolbarsLayout->addWidget(packBox);
    toolbarsLayout->addLayout(toolbarsMainRow, 1);

    // Selective per-action icons: the toolbar registry actions keep
    // their built-in icons unless overridden here; per-button icons in
    // the definitions above still win over these.
    m_actionIconList = new QListWidget(this);
    m_pickActionIconButton = new QPushButton(tr("Pick Icon..."), this);
    m_resetActionIconButton = new QPushButton(tr("Use Built-in Icon"), this);
    auto* actionIconButtonsRow = new QHBoxLayout();
    actionIconButtonsRow->addWidget(m_pickActionIconButton);
    actionIconButtonsRow->addWidget(m_resetActionIconButton);
    actionIconButtonsRow->addStretch(1);
    auto* actionIconsBox = new QGroupBox(tr("Action Icons"), this);
    auto* actionIconsLayout = new QVBoxLayout(actionIconsBox);
    actionIconsLayout->addWidget(m_actionIconList);
    actionIconsLayout->addLayout(actionIconButtonsRow);
    toolbarsLayout->addWidget(actionIconsBox);

    auto* importTcButton = new QPushButton(tr("Import TC .BAR..."), this);
    auto* exportTcButton = new QPushButton(tr("Export first toolbar to TC .BAR..."), this);
    auto* importDcButton = new QPushButton(tr("Import DC .toolbar..."), this);
    auto* exportDcButton = new QPushButton(tr("Export first toolbar to DC .toolbar..."), this);
    auto* resetToolbarsButton = new QPushButton(tr("Reset Toolbars to Default"), this);
    auto* importNativeToolbarsButton = new QPushButton(tr("Import Toolbar Definition..."), this);
    auto* exportNativeToolbarsButton = new QPushButton(tr("Export Toolbar Definition..."), this);
    auto* tcBarButtonsRow = new QHBoxLayout();
    tcBarButtonsRow->addWidget(importTcButton);
    tcBarButtonsRow->addWidget(exportTcButton);
    tcBarButtonsRow->addWidget(importDcButton);
    tcBarButtonsRow->addWidget(exportDcButton);
    tcBarButtonsRow->addWidget(resetToolbarsButton);
    tcBarButtonsRow->addWidget(importNativeToolbarsButton);
    tcBarButtonsRow->addWidget(exportNativeToolbarsButton);
    tcBarButtonsRow->addStretch(1);
    toolbarsLayout->addLayout(tcBarButtonsRow);
    m_hotPathsBarCombo = new QComboBox(this);
    m_hotPathsBarCombo->addItem(tr("Off"), QStringLiteral("off"));
    m_hotPathsBarCombo->addItem(tr("Top (below toolbars)"), QStringLiteral("top"));
    auto* hotPathsRow = new QHBoxLayout();
    hotPathsRow->addWidget(new QLabel(tr("Hot paths bar (bookmarks):"), this));
    hotPathsRow->addWidget(m_hotPathsBarCombo);
    hotPathsRow->addStretch(1);
    toolbarsLayout->addLayout(hotPathsRow);
    m_fKeyBarCheck = new QCheckBox(tr("Show bottom function-key bar (F1 Help, F2 Rename, F3 View, F4 Edit, F5 Copy, F6 Move, F7 New Folder, F8 Delete, F9 User Menu, F10 Exit; Shift+F8 deletes permanently)"), this);
    toolbarsLayout->addWidget(m_fKeyBarCheck);
    connect(resetToolbarsButton, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, tr("Reset Toolbars"),
                                  tr("Replace all toolbars with the default layout?"))
            == QMessageBox::Yes)
        {
            m_toolbars = ToolbarDefinitions::defaultMainToolbar();
            m_toolbarConfigValid = true;
            m_toolbarConfigError.clear();
            m_currentSettingsToolbar = 0;
            refreshSettingsToolbarList();
        }
    });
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
        commitToolbarSettings();
        const int firstImported = m_toolbars.size();
        for (ToolbarDef imported : result.toolbars)
        {
            imported.name = uniqueSettingsToolbarName(imported.name);
            imported.breakBefore = true;
            m_toolbars.append(imported);
        }
        refreshSettingsToolbarList();
        m_currentSettingsToolbar = firstImported;
        refreshSettingsToolbarList();
    });
    connect(exportTcButton, &QPushButton::clicked, this, [this] {
        commitToolbarSettings();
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
        commitToolbarSettings();
        const int firstImported = m_toolbars.size();
        for (ToolbarDef imported : result.toolbars)
        {
            imported.name = uniqueSettingsToolbarName(imported.name);
            imported.breakBefore = true;
            m_toolbars.append(imported);
        }
        if (!result.warnings.isEmpty())
        {
            QMessageBox::information(this, tr("Import .toolbar"),
                                     tr("Imported with warnings:\n%1").arg(result.warnings.join(u'\n')));
        }
        refreshSettingsToolbarList();
        m_currentSettingsToolbar = firstImported;
        refreshSettingsToolbarList();
    });
    connect(exportDcButton, &QPushButton::clicked, this, [this] {
        commitToolbarSettings();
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
    connect(m_pickActionIconButton, &QPushButton::clicked, this, &SettingsDialog::pickActionIcon);
    connect(m_resetActionIconButton, &QPushButton::clicked, this, &SettingsDialog::resetActionIcon);
    connect(m_actionIconList, &QListWidget::currentRowChanged, this, [this](int row) {
        const bool hasSelection = row >= 0 && row < m_actionIconTargets.size();
        m_pickActionIconButton->setEnabled(hasSelection);
        m_resetActionIconButton->setEnabled(
            hasSelection && m_actionIconOverrides.contains(m_actionIconTargets.at(row).first));
    });
    toolbarsLayout->addWidget(new QLabel(tr("Toolbar changes are saved when you press OK."), this));

    connect(m_settingsToolbarList, &QListWidget::currentRowChanged, this, [this](int row) {
        if (m_loadingSettingsToolbar)
        {
            return;
        }
        commitToolbarSettings();
        m_currentSettingsToolbar = row;
        loadToolbarSettingsForCurrent();
    });
    connect(m_toolbarPositionCombo, &QComboBox::currentIndexChanged, this, [this](int) { commitToolbarSettings(); });
    connect(m_toolbarIconSizeCombo, &QComboBox::currentIndexChanged, this, [this](int) { commitToolbarSettings(); });
    connect(m_toolbarButtonSizeCombo, &QComboBox::currentIndexChanged, this, [this](int) { commitToolbarSettings(); });
    connect(m_toolbarTextModeCombo, &QComboBox::currentIndexChanged, this, [this](int) { commitToolbarSettings(); });
    connect(m_toolbarVisibleCheck, &QCheckBox::toggled, this, [this](bool) { commitToolbarSettings(); });
    connect(m_toolbarBreakBeforeCheck, &QCheckBox::toggled, this, [this](bool) { commitToolbarSettings(); });
    connect(m_toolbarFlatCheck, &QCheckBox::toggled, this, [this](bool) { commitToolbarSettings(); });
    connect(m_toolbarReportErrorsCheck, &QCheckBox::toggled, this, [this](bool) { commitToolbarSettings(); });
    connect(m_toolbarMovableCheck, &QCheckBox::toggled, this, [this](bool) { commitToolbarSettings(); });
    connect(m_toolbarFloatableCheck, &QCheckBox::toggled, this, [this](bool) { commitToolbarSettings(); });
    connect(m_settingsButtonList, &QListWidget::currentRowChanged, this, [this](int) { updateSettingsButtonActions(); });
    connect(m_settingsButtonList, &QListWidget::itemDoubleClicked, this,
            [this](QListWidgetItem*) { editSelectedSettingsButton(); });

    connect(addToolbarButton, &QPushButton::clicked, this, [this] {
        commitToolbarSettings();
        ToolbarDef def;
        def.name = uniqueSettingsToolbarName(tr("New Toolbar"));
        def.breakBefore = true; // new bars stack below the previous one by default
        m_toolbars.append(def);
        m_currentSettingsToolbar = m_toolbars.size() - 1;
        refreshSettingsToolbarList();
    });
    connect(addDriveBarButton, &QPushButton::clicked, this, [this] {
        for (const ToolbarDef& existing : m_toolbars)
        {
            if (existing.dynamicDrives)
            {
                QMessageBox::information(this, tr("Add Drive Bar"),
                                         tr("A drive bar already exists in the toolbar list."));
                return;
            }
        }
        commitToolbarSettings();
        ToolbarDef driveBar;
        driveBar.name = uniqueSettingsToolbarName(tr("Drives"));
        driveBar.dynamicDrives = true;
        driveBar.position = QStringLiteral("top");
        driveBar.textMode = 1;
        driveBar.breakBefore = true;
        driveBar.visible = true;
        m_toolbars.append(driveBar);
        m_currentSettingsToolbar = m_toolbars.size() - 1;
        refreshSettingsToolbarList();
    });
    connect(m_deleteToolbarButton, &QPushButton::clicked, this, [this] {
        const int index = m_currentSettingsToolbar;
        if (index < 0 || index >= m_toolbars.size())
        {
            return;
        }
        const QString name = m_toolbars.at(index).name;
        if (QMessageBox::question(this, tr("Delete Toolbar"), tr("Delete toolbar \"%1\"?").arg(name)) != QMessageBox::Yes)
        {
            return;
        }
        m_toolbars.removeAt(index);
        m_currentSettingsToolbar = m_toolbars.isEmpty() ? -1 : qMin(index, m_toolbars.size() - 1);
        refreshSettingsToolbarList();
    });
    connect(m_renameToolbarButton, &QPushButton::clicked, this, [this] {
        const int index = m_currentSettingsToolbar;
        if (index < 0 || index >= m_toolbars.size())
        {
            return;
        }
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Rename Toolbar"), tr("Name:"), QLineEdit::Normal,
                                                   m_toolbars.at(index).name, &ok);
        const QString trimmed = name.trimmed();
        if (!ok || trimmed.isEmpty())
        {
            return;
        }
        for (int i = 0; i < m_toolbars.size(); ++i)
        {
            if (i != index && m_toolbars.at(i).name.compare(trimmed, Qt::CaseInsensitive) == 0)
            {
                QMessageBox::warning(this, tr("Rename Toolbar"),
                                     tr("A toolbar named \"%1\" already exists.").arg(trimmed));
                return;
            }
        }
        m_toolbars[index].name = trimmed;
        refreshSettingsToolbarList();
    });
    connect(m_duplicateToolbarButton, &QPushButton::clicked, this, [this] {
        const int index = m_currentSettingsToolbar;
        if (index < 0 || index >= m_toolbars.size())
        {
            return;
        }
        if (m_toolbars.at(index).dynamicDrives)
        {
            // A second drive generator would duplicate every drive button.
            return;
        }
        commitToolbarSettings();
        ToolbarDef copy = m_toolbars.at(index);
        copy.name = uniqueSettingsToolbarName(QStringLiteral("%1 %2").arg(copy.name, tr("Copy")));
        copy.breakBefore = true;
        m_toolbars.insert(index + 1, copy);
        m_currentSettingsToolbar = index + 1;
        refreshSettingsToolbarList();
    });

    connect(m_addActionButton, &QPushButton::clicked, this, [this] {
        ToolbarButtonDef def;
        def.type = ToolbarButtonType::Action;
        const QStringList ids = m_toolbarActionIds.isEmpty() ? defaultToolbarActionIds() : m_toolbarActionIds;
        if (!ids.isEmpty())
        {
            def.id = ids.first();
        }
        if (ToolbarEditorDialog::editActionButton(this, def, ids, m_toolbarActionCategories))
        {
            insertSettingsButton(def);
        }
    });
    connect(m_addProgramButton, &QPushButton::clicked, this, [this] {
        ToolbarButtonDef def;
        def.type = ToolbarButtonType::Program;
        if (ToolbarEditorDialog::editProgramButton(this, def, m_contextProvider))
        {
            insertSettingsButton(def);
        }
    });
    connect(m_addScriptButton, &QPushButton::clicked, this, [this] {
        ToolbarButtonDef def;
        def.type = ToolbarButtonType::Script;
        if (ToolbarEditorDialog::editScriptButton(this, def, m_contextProvider))
        {
            insertSettingsButton(def);
        }
    });
    connect(m_addSeparatorButton, &QPushButton::clicked, this, [this] {
        ToolbarButtonDef def;
        def.type = ToolbarButtonType::Separator;
        insertSettingsButton(def);
    });
    connect(m_addSubmenuButton, &QPushButton::clicked, this, [this] {
        ToolbarButtonDef def;
        def.type = ToolbarButtonType::Submenu;
        if (ToolbarEditorDialog::editSubmenuButton(
                this, def, m_toolbarActionIds.isEmpty() ? defaultToolbarActionIds() : m_toolbarActionIds,
                m_toolbarActionCategories, m_contextProvider))
        {
            insertSettingsButton(def);
        }
    });
    connect(m_editSettingsButton, &QPushButton::clicked, this, &SettingsDialog::editSelectedSettingsButton);
    connect(m_deleteSettingsButton, &QPushButton::clicked, this, &SettingsDialog::deleteSelectedSettingsButton);
    connect(m_duplicateSettingsButton, &QPushButton::clicked, this, &SettingsDialog::duplicateSelectedSettingsButton);
    connect(m_moveSettingsUpButton, &QPushButton::clicked, this, [this] { moveSelectedSettingsButton(-1); });
    connect(m_moveSettingsDownButton, &QPushButton::clicked, this, [this] { moveSelectedSettingsButton(1); });
    connect(m_pickSettingsIconButton, &QPushButton::clicked, this, &SettingsDialog::pickIconForSelectedSettingsButton);
    connect(m_clearSettingsIconButton, &QPushButton::clicked, this, &SettingsDialog::clearIconForSelectedSettingsButton);
    connect(m_applyIconPackButton, &QPushButton::clicked, this, &SettingsDialog::applyIconPackToSelectedToolbar);
    connect(m_clearToolbarIconsButton, &QPushButton::clicked, this, &SettingsDialog::clearIconsInSelectedToolbar);

    connect(browsePackButton, &QPushButton::clicked, this, [this] {
        const QString resolved = iconPackResolvedPath(m_iconPackEdit->text());
        const QString iconsDir = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("icons"));
        const QString fallbackDir = QDir(iconsDir).exists() ? iconsDir : QCoreApplication::applicationDirPath();
        QString startDir = resolved.isEmpty() ? QString() : QFileInfo(resolved).absolutePath();
        if (startDir.isEmpty() || !QDir(startDir).exists())
        {
            startDir = fallbackDir;
        }
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Select Icon Pack"), startDir,
            tr("Icon Packs (*.icl *.dll *.exe *.ico);;Images (*.png *.jpg *.jpeg *.bmp *.svg);;All Files (*.*)"));
        if (!path.isEmpty())
        {
            m_iconPackEdit->setText(QDir::toNativeSeparators(path));
            if (m_iconPackRefreshTimer != nullptr)
            {
                m_iconPackRefreshTimer->stop();
            }
            refreshIconPackPreview();
        }
    });
    connect(m_iconPackRefreshTimer, &QTimer::timeout, this, &SettingsDialog::refreshIconPackPreview);
    connect(m_iconPackEdit, &QLineEdit::textChanged, this, [this](const QString&) {
        if (m_iconPackRefreshTimer != nullptr)
        {
            m_iconPackRefreshTimer->start();
        }
    });

    // Context Menu page: user-defined items merged into the native
    // Windows shell context menu on right-click.
    m_contextMenuList = new QListWidget(this);
    m_contextMenuPositionCombo = new QComboBox(this);
    m_contextMenuPositionCombo->addItem(tr("At top"), QStringLiteral("top"));
    m_contextMenuPositionCombo->addItem(tr("At bottom"), QStringLiteral("bottom"));
    auto* addContextMenuButton = new QPushButton(tr("Add Item..."), this);
    m_editContextMenuButton = new QPushButton(tr("Edit..."), this);
    m_deleteContextMenuButton = new QPushButton(tr("Delete"), this);
    m_moveContextUpButton = new QPushButton(tr("Move Up"), this);
    m_moveContextDownButton = new QPushButton(tr("Move Down"), this);
    auto* contextButtonsRow = new QHBoxLayout();
    contextButtonsRow->addWidget(addContextMenuButton);
    contextButtonsRow->addWidget(m_editContextMenuButton);
    contextButtonsRow->addWidget(m_deleteContextMenuButton);
    contextButtonsRow->addWidget(m_moveContextUpButton);
    contextButtonsRow->addWidget(m_moveContextDownButton);
    contextButtonsRow->addStretch(1);
    auto* contextMenuPage = new QWidget(this);
    auto* contextMenuLayout = new QVBoxLayout(contextMenuPage);
    contextMenuLayout->addWidget(new QLabel(
        tr("Your items are added to the native Windows context menu on right-click:"), this));
    contextMenuLayout->addWidget(m_contextMenuList, 1);
    contextMenuLayout->addLayout(contextButtonsRow);
    auto* contextPositionRow = new QHBoxLayout();
    contextPositionRow->addWidget(new QLabel(tr("Insert custom items:"), this));
    contextPositionRow->addWidget(m_contextMenuPositionCombo);
    contextPositionRow->addStretch(1);
    contextMenuLayout->addLayout(contextPositionRow);
    auto* contextHint = new QLabel(
        tr("Placeholders in command/arguments: %p active panel, %t other panel, %d clicked folder, "
           "%f first clicked item, %n all clicked items (quoted)."),
        this);
    contextHint->setWordWrap(true);
    contextMenuLayout->addWidget(contextHint);

    connect(addContextMenuButton, &QPushButton::clicked, this, &SettingsDialog::addContextMenuItem);
    connect(m_editContextMenuButton, &QPushButton::clicked, this, &SettingsDialog::editSelectedContextMenuItem);
    connect(m_deleteContextMenuButton, &QPushButton::clicked, this, &SettingsDialog::deleteSelectedContextMenuItem);
    connect(m_moveContextUpButton, &QPushButton::clicked, this, [this] { moveSelectedContextMenuItem(-1); });
    connect(m_moveContextDownButton, &QPushButton::clicked, this, [this] { moveSelectedContextMenuItem(1); });
    connect(m_contextMenuList, &QListWidget::itemDoubleClicked, this,
            [this](QListWidgetItem*) { editSelectedContextMenuItem(); });
    connect(m_contextMenuList, &QListWidget::currentRowChanged, this, [this](int row) {
        const bool hasSelection = row >= 0 && row < m_contextMenuItems.size();
        m_editContextMenuButton->setEnabled(hasSelection);
        m_deleteContextMenuButton->setEnabled(hasSelection);
        m_moveContextUpButton->setEnabled(hasSelection && row > 0);
        m_moveContextDownButton->setEnabled(hasSelection && row + 1 < m_contextMenuItems.size());
    });
    connect(m_contextMenuList, &QListWidget::itemChanged, this, [this](QListWidgetItem* item) {
        const int row = m_contextMenuList->row(item);
        if (row >= 0 && row < m_contextMenuItems.size())
        {
            m_contextMenuItems[row].enabled = item->checkState() == Qt::Checked;
        }
    });

    // Places page: sections/density/custom places; controls write their
    // keys immediately (live preview, reverted on Cancel via snapshot).
    auto* placesPage = new QWidget(this);
    auto* placesLayout = new QVBoxLayout(placesPage);
    placesLayout->addWidget(new QLabel(tr("Places panel (applies immediately):"), this));
    const struct PlaceSectionDef
    {
        const char* id;
        const char* label;
    } placeSections[] = {
        {"quickAccess", "Quick Access"}, {"custom", "Custom"},          {"pinned", "Pinned"},
        {"drives", "Drives"},           {"recent", "Recent"},          {"system", "System"},
        {"remote", "Remote"},           {"smart", "Smart Folders"},    {"collections", "Collections"},
    };
    for (std::size_t i = 0; i < std::size(placeSections); ++i)
    {
        auto* check = new QCheckBox(tr(placeSections[i].label), this);
        m_placeSectionChecks[i] = check;
        placesLayout->addWidget(check);
        const QString key = QStringLiteral("places/sections/%1").arg(QLatin1String(placeSections[i].id));
        connect(check, &QCheckBox::toggled, this, [this, key](bool checked) { previewSetValue(key, checked); });
    }
    m_placesDensityCombo = new QComboBox(this);
    m_placesDensityCombo->addItem(tr("Comfortable"), QStringLiteral("comfortable"));
    m_placesDensityCombo->addItem(tr("Compact"), QStringLiteral("compact"));
    m_placesDensityCombo->addItem(tr("Minimal"), QStringLiteral("minimal"));
    connect(m_placesDensityCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        previewSetValue(QStringLiteral("places/density"), m_placesDensityCombo->currentData().toString());
    });
    m_placesModeCombo = new QComboBox(this);
    m_placesModeCombo->addItem(tr("Places list"), QStringLiteral("places"));
    m_placesModeCombo->addItem(tr("Directory tree"), QStringLiteral("tree"));
    m_placesModeCombo->addItem(tr("Both (tree above places)"), QStringLiteral("both"));
    connect(m_placesModeCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        previewSetValue(QStringLiteral("places/mode"), m_placesModeCombo->currentData().toString());
    });
    m_placesIndentationSpin = new QSpinBox(this);
    m_placesIndentationSpin->setRange(0, 40);
    m_placesIndentationSpin->setSuffix(tr(" px"));
    m_placesIndentationSpin->setToolTip(tr("0 = automatic per density"));
    connect(m_placesIndentationSpin, &QSpinBox::valueChanged, this,
            [this](int value) { previewSetValue(QStringLiteral("places/indentation"), value); });
    m_placesRecentSpin = new QSpinBox(this);
    m_placesRecentSpin->setRange(0, 50);
    connect(m_placesRecentSpin, &QSpinBox::valueChanged, this,
            [this](int value) { previewSetValue(QStringLiteral("places/recentCount"), value); });
    m_placesShowIconsCheck = new QCheckBox(tr("Show icons in Places"), this);
    connect(m_placesShowIconsCheck, &QCheckBox::toggled, this,
            [this](bool checked) { previewSetValue(QStringLiteral("places/showIcons"), checked); });

    auto* placesForm = new QFormLayout();
    placesForm->addRow(tr("Density:"), m_placesDensityCombo);
    placesForm->addRow(tr("Mode:"), m_placesModeCombo);
    placesForm->addRow(tr("Indentation:"), m_placesIndentationSpin);
    placesForm->addRow(tr("Recent entries:"), m_placesRecentSpin);
    placesForm->addRow(m_placesShowIconsCheck);
    placesLayout->addLayout(placesForm);
    placesLayout->addWidget(new QLabel(
        tr("In Tree/Both mode the directory tree follows the active panel's current folder."), this));

    m_customPlacesList = new QListWidget(this);
    auto* addPlaceButton = new QPushButton(tr("Add Place..."), this);
    auto* editPlaceButton = new QPushButton(tr("Edit..."), this);
    auto* deletePlaceButton = new QPushButton(tr("Delete"), this);
    auto* movePlaceUpButton = new QPushButton(tr("Move Up"), this);
    auto* movePlaceDownButton = new QPushButton(tr("Move Down"), this);
    auto* customPlacesButtons = new QHBoxLayout();
    customPlacesButtons->addWidget(addPlaceButton);
    customPlacesButtons->addWidget(editPlaceButton);
    customPlacesButtons->addWidget(deletePlaceButton);
    customPlacesButtons->addWidget(movePlaceUpButton);
    customPlacesButtons->addWidget(movePlaceDownButton);
    customPlacesButtons->addStretch(1);
    placesLayout->addWidget(new QLabel(tr("Custom places:"), this));
    placesLayout->addWidget(m_customPlacesList, 1);
    placesLayout->addLayout(customPlacesButtons);

    connect(addPlaceButton, &QPushButton::clicked, this, [this] {
        QString name;
        QString path;
        if (editCustomPlaceDialog(name, path))
        {
            m_customPlaces.append({name, path});
            saveCustomPlacesNow();
            refreshCustomPlacesList();
            m_customPlacesList->setCurrentRow(m_customPlaces.size() - 1);
        }
    });
    connect(editPlaceButton, &QPushButton::clicked, this, [this] {
        const int row = m_customPlacesList->currentRow();
        if (row < 0 || row >= m_customPlaces.size())
        {
            return;
        }
        QString name = m_customPlaces.at(row).first;
        QString path = m_customPlaces.at(row).second;
        if (editCustomPlaceDialog(name, path))
        {
            m_customPlaces[row] = {name, path};
            saveCustomPlacesNow();
            refreshCustomPlacesList();
            m_customPlacesList->setCurrentRow(row);
        }
    });
    connect(deletePlaceButton, &QPushButton::clicked, this, [this] {
        const int row = m_customPlacesList->currentRow();
        if (row < 0 || row >= m_customPlaces.size())
        {
            return;
        }
        m_customPlaces.removeAt(row);
        saveCustomPlacesNow();
        refreshCustomPlacesList();
    });
    connect(movePlaceUpButton, &QPushButton::clicked, this, [this] {
        const int row = m_customPlacesList->currentRow();
        if (row > 0 && row < m_customPlaces.size())
        {
            m_customPlaces.swapItemsAt(row, row - 1);
            saveCustomPlacesNow();
            refreshCustomPlacesList();
            m_customPlacesList->setCurrentRow(row - 1);
        }
    });
    connect(movePlaceDownButton, &QPushButton::clicked, this, [this] {
        const int row = m_customPlacesList->currentRow();
        if (row >= 0 && row + 1 < m_customPlaces.size())
        {
            m_customPlaces.swapItemsAt(row, row + 1);
            saveCustomPlacesNow();
            refreshCustomPlacesList();
            m_customPlacesList->setCurrentRow(row + 1);
        }
    });
    connect(m_customPlacesList, &QListWidget::itemDoubleClicked, this,
            [this, editPlaceButton](QListWidgetItem*) { emit editPlaceButton->clicked(); });

    // Accessible names/descriptions for the controls whose form labels do
    // not reliably reach assistive technology (names only, no behaviour).
    m_themeCombo->setAccessibleName(tr("Theme"));
    m_fontCombo->setAccessibleName(tr("Font"));
    m_fontSizeSpin->setAccessibleName(tr("Font size"));
    m_fontZoomSpin->setAccessibleName(tr("Interface zoom"));
    m_fontZoomSpin->setAccessibleDescription(tr("Scales the interface font"));
    m_accentColorPreview->setAccessibleName(tr("Accent color preview"));
    m_viewModeCombo->setAccessibleName(tr("Default view mode"));
    m_iconSizeSpin->setAccessibleName(tr("Panel icon size"));
    m_orientationCombo->setAccessibleName(tr("Panel arrangement"));
    m_paneCountCombo->setAccessibleName(tr("Panel count"));
    m_highlightNewMaxAgeSpin->setAccessibleName(tr("Highlight duration after modification"));
    m_previewCommandEdit->setAccessibleName(tr("Previewer command"));
    m_editorCommandEdit->setAccessibleName(tr("Editor command"));
    m_unrarPathEdit->setAccessibleName(tr("UnRAR executable"));
    m_viewerCacheSpin->setAccessibleName(tr("Image viewer cache size"));
    m_slideshowIntervalSpin->setAccessibleName(tr("Slideshow interval"));
    m_maxParallelSpin->setAccessibleName(tr("Parallel operations"));
    m_retryCountSpin->setAccessibleName(tr("Retry count"));
    m_retryDelaySpin->setAccessibleName(tr("Retry delay"));
    m_conflictPolicyCombo->setAccessibleName(tr("When target exists"));
    m_speedLimitSpin->setAccessibleName(tr("Copy speed limit"));
    m_shortcutTable->setAccessibleName(tr("Keyboard shortcuts"));
    m_shortcutTable->setAccessibleDescription(tr("Rebindable action shortcuts; an empty shortcut means unbound"));
    m_profileCombo->setAccessibleName(tr("Active profile"));
    m_placesDensityCombo->setAccessibleName(tr("Places density"));
    m_placesModeCombo->setAccessibleName(tr("Places mode"));
    m_placesIndentationSpin->setAccessibleName(tr("Places indentation"));
    m_placesRecentSpin->setAccessibleName(tr("Recent entries count"));
    m_customPlacesList->setAccessibleName(tr("Custom places"));
    m_settingsToolbarList->setAccessibleName(tr("Toolbars"));
    m_settingsButtonList->setAccessibleName(tr("Toolbar buttons"));
    m_toolbarPositionCombo->setAccessibleName(tr("Toolbar position"));
    m_iconPackEdit->setAccessibleName(tr("Icon pack file"));
    m_iconPackCountLabel->setAccessibleName(tr("Icon pack icon count"));
    m_iconPackTargetLabel->setAccessibleName(tr("Icon pack target toolbar"));
    m_iconPackGallery->setAccessibleName(tr("Icon pack preview"));
    m_actionIconList->setAccessibleName(tr("Action icons"));
    m_hotPathsBarCombo->setAccessibleName(tr("Hot paths bar"));
    m_contextMenuList->setAccessibleName(tr("Custom context menu items"));
    m_contextMenuPositionCombo->setAccessibleName(tr("Insert custom items at"));
    m_vaultEnabledCheck->setAccessibleName(tr("Ask for master password at startup"));
    m_vaultPasswordEdit->setAccessibleName(tr("Master password"));
    m_vaultConfirmEdit->setAccessibleName(tr("Confirm master password"));
    m_vaultStatusLabel->setAccessibleName(tr("Vault status"));

    // Plugins page: WDX/WLX/WCX/WFX hosts are loaded live through the
    // shared PluginManager (enable/disable applies immediately, persisted
    // in the exe-local INI); the plugin type is auto-detected from the
    // PE exports, the file extension or a pluginst.inf manifest.
    m_pluginKindCombo = new QComboBox(this);
    for (const auto kind :
         {win::PluginKind::Wdx, win::PluginKind::Wlx, win::PluginKind::Wcx, win::PluginKind::Wfx})
    {
        m_pluginKindCombo->addItem(win::pluginKindName(kind), static_cast<int>(kind));
    }
    m_pluginList = new QListWidget(this);
    m_addPluginButton = new QPushButton(tr("Add..."), this);
    m_installPluginButton = new QPushButton(tr("Install from folder..."), this);
    m_removePluginButton = new QPushButton(tr("Remove"), this);
    m_togglePluginButton = new QPushButton(tr("Enable/Disable"), this);
    m_pluginInfoLabel = new QLabel(this);
    m_pluginInfoLabel->setWordWrap(true);
    m_pluginInfoLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto* pluginButtonsRow = new QHBoxLayout();
    pluginButtonsRow->addWidget(m_addPluginButton);
    pluginButtonsRow->addWidget(m_installPluginButton);
    pluginButtonsRow->addWidget(m_removePluginButton);
    pluginButtonsRow->addWidget(m_togglePluginButton);
    pluginButtonsRow->addStretch(1);
    auto* pluginKindRow = new QHBoxLayout();
    pluginKindRow->addWidget(new QLabel(tr("Type:"), this));
    pluginKindRow->addWidget(m_pluginKindCombo);
    pluginKindRow->addStretch(1);
    auto* pluginsPage = new QWidget(this);
    auto* pluginsLayout = new QVBoxLayout(pluginsPage);
    pluginsLayout->addLayout(pluginKindRow);
    pluginsLayout->addWidget(m_pluginList, 1);
    pluginsLayout->addLayout(pluginButtonsRow);
    pluginsLayout->addWidget(new QLabel(
        tr("WDX content, WLX viewer, WCX packer and WFX filesystem plugins are loaded at runtime (x64 only). "
           "Add... accepts plugin DLLs (.wlx/.wdx/.wcx/.wfx/.dll and 64-bit variants) or a pluginst.inf manifest; "
           "Install from folder... installs a package containing pluginst.inf."),
        this));
    pluginsLayout->addWidget(m_pluginInfoLabel);
    connect(m_pluginKindCombo, &QComboBox::currentIndexChanged, this, [this](int) { refreshPluginList(); });
    connect(m_pluginList, &QListWidget::currentRowChanged, this, [this](int) { updatePluginInfo(); });
    connect(m_addPluginButton, &QPushButton::clicked, this, [this] { addPluginFromFile(); });
    connect(m_installPluginButton, &QPushButton::clicked, this, [this] { installPluginFromFolder(); });
    connect(m_removePluginButton, &QPushButton::clicked, this, [this] { removeSelectedPlugin(); });
    connect(m_togglePluginButton, &QPushButton::clicked, this, [this] { toggleSelectedPlugin(); });
    m_pluginList->setAccessibleName(tr("Plugins"));
    m_pluginKindCombo->setAccessibleName(tr("Plugin type"));
    m_addPluginButton->setAccessibleName(tr("Add plugin"));
    m_installPluginButton->setAccessibleName(tr("Install plugin from folder or pluginst.inf"));
    m_removePluginButton->setAccessibleName(tr("Remove plugin"));
    m_togglePluginButton->setAccessibleName(tr("Enable or disable plugin"));

    // Total Commander import page: compatible Wincmd.ini settings (with a
    // backup of the active profile) and Usercmd.ini user commands as
    // toolbar buttons; color schemes live on the Appearance page.
    m_tcIniPathEdit = new QLineEdit(this);
    m_tcIniPathEdit->setPlaceholderText(tr("Path to Wincmd.ini"));
    m_tcUsercmdPathEdit = new QLineEdit(this);
    m_tcUsercmdPathEdit->setPlaceholderText(tr("Path to Usercmd.ini"));
    if (QFileInfo::exists(QStringLiteral("E:/TCPU/Wincmd.ini")))
    {
        m_tcIniPathEdit->setText(QDir::toNativeSeparators(QStringLiteral("E:/TCPU/Wincmd.ini")));
    }
    if (QFileInfo::exists(QStringLiteral("E:/TCPU/Usercmd.ini")))
    {
        m_tcUsercmdPathEdit->setText(QDir::toNativeSeparators(QStringLiteral("E:/TCPU/Usercmd.ini")));
    }
    auto* browseTcIniButton = new QPushButton(tr("Browse..."), this);
    auto* scanTcButton = new QPushButton(tr("Scan"), this);
    auto* tcIniRow = new QHBoxLayout();
    tcIniRow->addWidget(m_tcIniPathEdit, 1);
    tcIniRow->addWidget(browseTcIniButton);
    tcIniRow->addWidget(scanTcButton);
    connect(browseTcIniButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Select Wincmd.ini"), QFileInfo(m_tcIniPathEdit->text()).absolutePath(),
            tr("INI files (*.ini);;All files (*.*)"));
        if (!path.isEmpty())
        {
            m_tcIniPathEdit->setText(QDir::toNativeSeparators(path));
        }
    });
    connect(scanTcButton, &QPushButton::clicked, this, &SettingsDialog::scanTcSettings);

    m_tcChangesTree = new QTreeWidget(this);
    m_tcChangesTree->setColumnCount(4);
    m_tcChangesTree->setHeaderLabels(
        {tr("Import"), tr("Total Commander"), tr("File Commander"), tr("New value")});
    m_tcChangesTree->setRootIsDecorated(false);
    m_tcChangesTree->setAlternatingRowColors(true);
    m_tcChangesTree->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_tcChangesTree->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_tcChangesTree->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_tcChangesTree->header()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_tcScanSummary =
        new QLabel(tr("Scan a Total Commander installation to see which settings can be imported."), this);
    m_tcScanSummary->setWordWrap(true);
    auto* selectAllTcButton = new QPushButton(tr("Select All"), this);
    auto* selectNoneTcButton = new QPushButton(tr("Select None"), this);
    auto* applyTcButton = new QPushButton(tr("Apply Selected..."), this);
    connect(selectAllTcButton, &QPushButton::clicked, this, [this] {
        for (int row = 0; row < m_tcChangesTree->topLevelItemCount(); ++row)
        {
            m_tcChangesTree->topLevelItem(row)->setCheckState(0, Qt::Checked);
        }
    });
    connect(selectNoneTcButton, &QPushButton::clicked, this, [this] {
        for (int row = 0; row < m_tcChangesTree->topLevelItemCount(); ++row)
        {
            m_tcChangesTree->topLevelItem(row)->setCheckState(0, Qt::Unchecked);
        }
    });
    connect(applyTcButton, &QPushButton::clicked, this, &SettingsDialog::applyTcSettings);

    auto* browseUsercmdButton = new QPushButton(tr("Browse..."), this);
    auto* importUsercmdButton = new QPushButton(tr("Import to Toolbars"), this);
    connect(browseUsercmdButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Select Usercmd.ini"), QFileInfo(m_tcUsercmdPathEdit->text()).absolutePath(),
            tr("INI files (*.ini);;All files (*.*)"));
        if (!path.isEmpty())
        {
            m_tcUsercmdPathEdit->setText(QDir::toNativeSeparators(path));
        }
    });
    connect(importUsercmdButton, &QPushButton::clicked, this, &SettingsDialog::importTcUsercmd);
    auto* usercmdRow = new QHBoxLayout();
    usercmdRow->addWidget(m_tcUsercmdPathEdit, 1);
    usercmdRow->addWidget(browseUsercmdButton);
    usercmdRow->addWidget(importUsercmdButton);

    auto* importPage = new QWidget(this);
    auto* importLayout = new QVBoxLayout(importPage);
    importLayout->addWidget(
        new QLabel(tr("Settings from Wincmd.ini (the active profile is backed up before applying):"), this));
    importLayout->addLayout(tcIniRow);
    importLayout->addWidget(m_tcScanSummary);
    importLayout->addWidget(m_tcChangesTree, 1);
    auto* tcChangesButtons = new QHBoxLayout();
    tcChangesButtons->addWidget(selectAllTcButton);
    tcChangesButtons->addWidget(selectNoneTcButton);
    tcChangesButtons->addStretch(1);
    tcChangesButtons->addWidget(applyTcButton);
    importLayout->addLayout(tcChangesButtons);
    importLayout->addWidget(new QLabel(tr("User commands (Usercmd.ini) become toolbar buttons:"), this));
    importLayout->addLayout(usercmdRow);
    auto* tcImportHint = new QLabel(
        tr("Imported values are written to the active profile. Some settings apply after restarting FileCommander."),
        this);
    tcImportHint->setWordWrap(true);
    importLayout->addWidget(tcImportHint);

    // System Monitor page: bar placement, per-metric enable/display mode and
    // metric order. All monitor/* keys go through previewSetValue() and are
    // direct-preview keys, so the bar and MainWindow react to Settings::changed
    // without triggering a toolbar rebuild.
    auto* monitorPage = new QWidget(this);
    auto* monitorLayout = new QVBoxLayout(monitorPage);
    auto* monitorHint = new QLabel(
        tr("Display mode: Percent shows text values, Graph shows recent history "
           "sparklines, Combo shows both. The Window Title position hides the bar "
           "and appends the enabled metrics to the window title."),
        this);
    monitorHint->setWordWrap(true);
    monitorLayout->addWidget(monitorHint);

    m_monitorPositionCombo = new QComboBox(this);
    m_monitorPositionCombo->setObjectName(QStringLiteral("monitorPositionCombo"));
    m_monitorPositionCombo->setAccessibleName(tr("Monitor bar position"));
    m_monitorPositionCombo->addItem(tr("Bottom"), QStringLiteral("bottom"));
    m_monitorPositionCombo->addItem(tr("Top"), QStringLiteral("top"));
    m_monitorPositionCombo->addItem(tr("Window Title"), QStringLiteral("title"));
    auto* monitorPositionForm = new QFormLayout();
    monitorPositionForm->addRow(tr("Monitor bar position:"), m_monitorPositionCombo);
    monitorLayout->addLayout(monitorPositionForm);

    auto* monitorMetricsBox = new QGroupBox(tr("Metrics"), this);
    auto* monitorMetricsForm = new QFormLayout(monitorMetricsBox);
    monitorMetricsForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    const auto addMonitorMetricRow = [this, monitorMetricsForm](const QString& objectPart,
                                                                const QString& label, QCheckBox*& check,
                                                                QComboBox*& modeCombo) {
        check = new QCheckBox(tr("Show %1 metric").arg(label), this);
        check->setObjectName(QStringLiteral("monitor%1EnabledCheck").arg(objectPart));
        check->setAccessibleName(tr("Show %1 metric").arg(label));
        modeCombo = new QComboBox(this);
        modeCombo->setObjectName(QStringLiteral("monitor%1ModeCombo").arg(objectPart));
        modeCombo->setAccessibleName(tr("%1 display mode").arg(label));
        modeCombo->addItem(tr("Percent"), QStringLiteral("percent"));
        modeCombo->addItem(tr("Graph"), QStringLiteral("graph"));
        modeCombo->addItem(tr("Combo"), QStringLiteral("combo"));
        auto* row = new QWidget(this);
        auto* rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        auto* metricLabel = new QLabel(tr("%1:").arg(label), row);
        rowLayout->addWidget(metricLabel);
        rowLayout->addWidget(check);
        rowLayout->addStretch(1);
        auto* modeLabel = new QLabel(tr("Display mode:"), row);
        rowLayout->addWidget(modeLabel);
        rowLayout->addWidget(modeCombo);
        monitorMetricsForm->addRow(row);
    };
    addMonitorMetricRow(QStringLiteral("Cpu"), QStringLiteral("CPU"),
                        m_monitorCpuEnabledCheck, m_monitorCpuModeCombo);
    addMonitorMetricRow(QStringLiteral("Ram"), QStringLiteral("RAM"),
                        m_monitorRamEnabledCheck, m_monitorRamModeCombo);
    addMonitorMetricRow(QStringLiteral("Gpu"), QStringLiteral("GPU"),
                        m_monitorGpuEnabledCheck, m_monitorGpuModeCombo);
    monitorLayout->addWidget(monitorMetricsBox);

    auto* monitorOrderBox = new QGroupBox(tr("Metric Order"), this);
    auto* monitorOrderLayout = new QHBoxLayout(monitorOrderBox);
    m_monitorOrderList = new QListWidget(this);
    m_monitorOrderList->setObjectName(QStringLiteral("monitorOrderList"));
    m_monitorOrderList->setAccessibleName(tr("Monitor metric order"));
    m_monitorOrderList->setMaximumHeight(110);
    monitorOrderLayout->addWidget(m_monitorOrderList, 1);
    auto* monitorOrderButtons = new QVBoxLayout();
    m_monitorMoveUpButton = new QPushButton(tr("Move Up"), this);
    m_monitorMoveUpButton->setObjectName(QStringLiteral("monitorOrderUpButton"));
    m_monitorMoveUpButton->setAccessibleName(tr("Move metric up"));
    m_monitorMoveDownButton = new QPushButton(tr("Move Down"), this);
    m_monitorMoveDownButton->setObjectName(QStringLiteral("monitorOrderDownButton"));
    m_monitorMoveDownButton->setAccessibleName(tr("Move metric down"));
    monitorOrderButtons->addWidget(m_monitorMoveUpButton);
    monitorOrderButtons->addWidget(m_monitorMoveDownButton);
    monitorOrderButtons->addStretch(1);
    monitorOrderLayout->addLayout(monitorOrderButtons);
    monitorLayout->addWidget(monitorOrderBox);
    monitorLayout->addStretch(1);
    connect(m_monitorOrderList, &QListWidget::currentRowChanged, this,
            [this](int) { updateMonitorOrderButtons(); });
    connect(m_monitorMoveUpButton, &QPushButton::clicked, this,
            [this] { moveSelectedMonitorMetric(-1); });
    connect(m_monitorMoveDownButton, &QPushButton::clicked, this,
            [this] { moveSelectedMonitorMetric(1); });

    // Vertical page navigation instead of horizontal tabs: a grouped tree
    // on the left, the current page on the right. The search box filters
    // pages by their title and by the captions of their controls, and
    // focuses the first matching control of the opened page.
    m_pagesTree = new QTreeWidget(this);
    m_pagesTree->setHeaderHidden(true);
    m_pagesTree->setUniformRowHeights(true);
    m_pagesTree->setAccessibleName(tr("Settings pages"));
    m_pagesSearch = new QLineEdit(this);
    m_pagesSearch->setPlaceholderText(tr("Search settings..."));
    m_pagesSearch->setClearButtonEnabled(true);
    m_pagesSearch->setAccessibleName(tr("Search settings"));
    m_pagesStack = new QStackedWidget(this);
    auto* pagesSearchEmpty = new QLabel(this);
    pagesSearchEmpty->setObjectName(QStringLiteral("fcSettingsSearchEmpty"));
    pagesSearchEmpty->setTextFormat(Qt::PlainText);
    pagesSearchEmpty->setWordWrap(true);
    pagesSearchEmpty->setAlignment(Qt::AlignCenter);
    pagesSearchEmpty->setAccessibleName(tr("Settings search results"));
    {
        QPalette emptyPalette = pagesSearchEmpty->palette();
        emptyPalette.setColor(QPalette::WindowText, emptyPalette.color(QPalette::PlaceholderText));
        pagesSearchEmpty->setPalette(emptyPalette);
    }
    pagesSearchEmpty->hide();

    const struct PageDef
    {
        const char* group;
        QWidget* page;
        const char* title;
    } pageDefs[] = {
        {"View", appearancePage, "Appearance"},
        {"Panels", panelsPage, "Panels"},
        {"Panels", placesPage, "Places"},
        {"Files", operationsPage, "Operations"},
        {"Tools", searchPage, "Search"},
        {"Tools", previewPage, "Preview"},
        {"Interface", toolbarsPage, "Toolbars & Icons"},
        {"Interface", contextMenuPage, "Context Menu"},
        {"Tools", importPage, "Total Commander"},
        {"System", hotkeysPage, "Hotkeys"},
        {"System", pluginsPage, "Plugins"},
        {"System", configPage, "Config"},
        // Appended last so existing numeric page indices (settingsDialog/lastPage)
        // stay stable; the tree still groups it under Interface.
        {"Interface", monitorPage, "System Monitor"},
    };
    QHash<QString, QTreeWidgetItem*> groupItems;
    for (const PageDef& def : pageDefs)
    {
        const QString group = tr(def.group);
        QTreeWidgetItem* groupItem = groupItems.value(group);
        if (groupItem == nullptr)
        {
            groupItem = new QTreeWidgetItem(m_pagesTree, {group});
            groupItem->setFlags(groupItem->flags() & ~Qt::ItemIsSelectable);
            QFont groupFont = groupItem->font(0);
            groupFont.setBold(true);
            groupItem->setFont(0, groupFont);
            groupItems.insert(group, groupItem);
        }
        auto* item = new QTreeWidgetItem(groupItem, {tr(def.title)});
        item->setData(0, Qt::UserRole, m_pagesStack->count());
        // Searchable text: the page title plus every label, button and
        // group-box caption on the page.
        QStringList texts{tr(def.title)};
        for (QWidget* child : def.page->findChildren<QWidget*>())
        {
            if (const auto* label = qobject_cast<QLabel*>(child))
            {
                texts.append(label->text());
            }
            else if (const auto* button = qobject_cast<QAbstractButton*>(child))
            {
                texts.append(button->text());
            }
            else if (const auto* box = qobject_cast<QGroupBox*>(child))
            {
                texts.append(box->title());
            }
        }
        item->setData(0, Qt::UserRole + 1, texts.join(u' '));
        // Scroll area per page: keeps the dialog freely resizable (the page
        // scrolls instead of forcing a large minimum width).
        auto* pageScroll = new QScrollArea(this);
        pageScroll->setWidgetResizable(true);
        pageScroll->setFrameShape(QFrame::NoFrame);
        pageScroll->setWidget(def.page);
        m_pagesStack->addWidget(pageScroll);
    }
    m_pagesTree->expandAll();

    connect(m_pagesTree, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem* current, QTreeWidgetItem*) {
                if (current == nullptr)
                {
                    return;
                }
                const QVariant index = current->data(0, Qt::UserRole);
                if (!index.isValid())
                {
                    return;
                }
                m_pagesStack->setCurrentIndex(index.toInt());
                const QString needle = m_pagesSearch->text().trimmed();
                if (needle.isEmpty())
                {
                    return;
                }
                // Focus the first control on the page whose caption matches.
                const auto captions = [](QWidget* widget) {
                    if (const auto* label = qobject_cast<QLabel*>(widget))
                    {
                        return label->text();
                    }
                    if (const auto* button = qobject_cast<QAbstractButton*>(widget))
                    {
                        return button->text();
                    }
                    if (const auto* box = qobject_cast<QGroupBox*>(widget))
                    {
                        return box->title();
                    }
                    return QString();
                };
                for (QWidget* child : m_pagesStack->currentWidget()->findChildren<QWidget*>())
                {
                    if (child->focusPolicy() != Qt::NoFocus
                        && captions(child).contains(needle, Qt::CaseInsensitive))
                    {
                        child->setFocus();
                        break;
                    }
                }
            });
    // Key combinations are editable at run time, so they are collected from
    // the live widgets while filtering instead of being baked into the page
    // metadata at construction time.
    const auto liveKeyText = [](QWidget* page) {
        QStringList sequences;
        for (const QKeySequenceEdit* edit : page->findChildren<QKeySequenceEdit*>())
        {
            sequences.append(edit->keySequence().toString(QKeySequence::NativeText));
        }
        return sequences.join(u' ');
    };
    connect(m_pagesSearch, &QLineEdit::textChanged, this, [this, liveKeyText, pagesSearchEmpty](const QString& text) {
        const QString needle = text.trimmed();
        QTreeWidgetItem* firstVisible = nullptr;
        for (int groupRow = 0; groupRow < m_pagesTree->topLevelItemCount(); ++groupRow)
        {
            QTreeWidgetItem* groupItem = m_pagesTree->topLevelItem(groupRow);
            int visibleChildren = 0;
            for (int row = 0; row < groupItem->childCount(); ++row)
            {
                QTreeWidgetItem* item = groupItem->child(row);
                bool matches = needle.isEmpty()
                    || item->data(0, Qt::UserRole + 1).toString().contains(needle, Qt::CaseInsensitive);
                if (!matches && !needle.isEmpty())
                {
                    QWidget* page = m_pagesStack->widget(item->data(0, Qt::UserRole).toInt());
                    matches = page != nullptr && liveKeyText(page).contains(needle, Qt::CaseInsensitive);
                }
                item->setHidden(!matches);
                visibleChildren += matches ? 1 : 0;
                if (matches && firstVisible == nullptr)
                {
                    firstVisible = item;
                }
            }
            groupItem->setHidden(visibleChildren == 0);
        }
        if (!needle.isEmpty())
        {
            m_pagesTree->expandAll();
        }
        if (!needle.isEmpty() && firstVisible == nullptr)
        {
            pagesSearchEmpty->setText(tr("No settings match \"%1\".").arg(needle));
            pagesSearchEmpty->show();
            m_pagesTree->hide();
            return;
        }
        pagesSearchEmpty->hide();
        m_pagesTree->show();
        if (needle.isEmpty())
        {
            return;
        }
        // If the selected page was filtered out, open the first visible one
        // so the stack never shows a page that does not match the query.
        // Block the currentItemChanged handler while doing so: it moves
        // focus to a matching control on the page, which must not steal
        // focus from the search box while the user is typing.
        QTreeWidgetItem* current = m_pagesTree->currentItem();
        const bool currentPageVisible = current != nullptr && current->data(0, Qt::UserRole).isValid()
            && !current->isHidden();
        if (!currentPageVisible && firstVisible != nullptr)
        {
            const QSignalBlocker blocker(m_pagesTree);
            m_pagesTree->setCurrentItem(firstVisible);
            m_pagesStack->setCurrentIndex(firstVisible->data(0, Qt::UserRole).toInt());
        }
    });

    auto* pagesNav = new QWidget(this);
    auto* pagesNavLayout = new QVBoxLayout(pagesNav);
    pagesNavLayout->setContentsMargins(0, 0, 0, 0);
    pagesNavLayout->addWidget(m_pagesSearch);
    pagesNavLayout->addWidget(m_pagesTree, 1);
    pagesNavLayout->addWidget(pagesSearchEmpty, 1);
    // Keep the navigation usable at any interface zoom: the splitter must
    // not squeeze it down to a few truncated characters.
    pagesNav->setMinimumWidth(160);
    m_pagesTree->setMinimumWidth(140);
    m_pagesTree->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    auto* pagesSplitter = new QSplitter(Qt::Horizontal, this);
    pagesSplitter->setChildrenCollapsible(false);
    pagesSplitter->addWidget(pagesNav);
    pagesSplitter->addWidget(m_pagesStack);
    pagesSplitter->setStretchFactor(0, 0);
    pagesSplitter->setStretchFactor(1, 1);
    pagesSplitter->setSizes({220, 660});

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, [this, hotkeysPage] {
        // Reject duplicate shortcut assignments instead of silently
        // leaving one of the actions unreachable.
        struct ShortcutConflict
        {
            int rowIndex = -1;
            QString message;
        };
        QList<ShortcutConflict> conflicts;
        QHash<QString, int> seenShortcuts; // sequence -> first row index
        const QString deleteKey = QKeySequence(Qt::Key_Delete).toString();
        QString deleteLabel;
        bool deleteRowHasDeleteKey = false;
        for (const ShortcutRow& row : m_shortcutRows)
        {
            if (row.id == QStringLiteral("delete"))
            {
                deleteLabel = row.label;
                deleteRowHasDeleteKey = row.edit != nullptr && !row.edit->keySequence().isEmpty()
                    && row.edit->keySequence().toString() == deleteKey;
                break;
            }
        }
        for (int rowIndex = 0; rowIndex < static_cast<int>(m_shortcutRows.size()); ++rowIndex)
        {
            const ShortcutRow& row = m_shortcutRows.at(static_cast<std::size_t>(rowIndex));
            if (row.edit == nullptr || row.edit->keySequence().isEmpty())
            {
                continue;
            }
            const QString sequence = row.edit->keySequence().toString();
            const auto existing = seenShortcuts.constFind(sequence);
            if (existing != seenShortcuts.constEnd())
            {
                const ShortcutRow& other =
                    m_shortcutRows.at(static_cast<std::size_t>(existing.value()));
                conflicts.append({rowIndex,
                                  tr("Shortcut \"%1\" is assigned to both \"%2\" and \"%3\". "
                                     "Choose a different shortcut or leave one empty.")
                                      .arg(sequence, other.label, row.label)});
                continue;
            }
            seenShortcuts.insert(sequence, rowIndex);
        }
        // MainWindow::applyHotkeys() always adds the plain Delete key to
        // "Delete to Recycle Bin" in addition to its configured shortcut.
        // When the delete row itself is bound to Delete, the duplicate scan
        // above already reports every conflict with it.
        if (!deleteRowHasDeleteKey)
        {
            const QString fallbackDeleteLabel = tr("Delete to Recycle Bin");
            for (int rowIndex = 0; rowIndex < static_cast<int>(m_shortcutRows.size()); ++rowIndex)
            {
                const ShortcutRow& row = m_shortcutRows.at(static_cast<std::size_t>(rowIndex));
                if (row.edit == nullptr || row.id == QStringLiteral("delete"))
                {
                    continue;
                }
                if (row.edit->keySequence().toString() != deleteKey)
                {
                    continue;
                }
                conflicts.append({rowIndex,
                                  tr("Shortcut \"%1\" is assigned to both \"%2\" and \"%3\". "
                                     "Choose a different shortcut or leave one empty.")
                                      .arg(deleteKey,
                                           deleteLabel.isEmpty() ? fallbackDeleteLabel : deleteLabel,
                                           row.label)});
            }
        }
        if (!conflicts.isEmpty())
        {
            QStringList messages;
            messages.reserve(conflicts.size());
            for (const ShortcutConflict& conflict : conflicts)
            {
                messages.append(conflict.message);
            }
            QMessageBox::warning(this, tr("Keyboard shortcuts"), messages.join(u'\n'));
            // Switch to the Hotkeys page before focusing the table so the
            // focus does not land on a widget hidden on another page.
            int hotkeysStackIndex = -1;
            for (int index = 0; index < m_pagesStack->count(); ++index)
            {
                const auto* scroll = qobject_cast<QScrollArea*>(m_pagesStack->widget(index));
                if (scroll != nullptr && scroll->widget() == hotkeysPage)
                {
                    hotkeysStackIndex = index;
                    break;
                }
            }
            if (hotkeysStackIndex >= 0)
            {
                QTreeWidgetItem* hotkeysItem = nullptr;
                for (int groupRow = 0; groupRow < m_pagesTree->topLevelItemCount() && hotkeysItem == nullptr;
                     ++groupRow)
                {
                    QTreeWidgetItem* groupItem = m_pagesTree->topLevelItem(groupRow);
                    for (int row = 0; row < groupItem->childCount(); ++row)
                    {
                        QTreeWidgetItem* item = groupItem->child(row);
                        if (item->data(0, Qt::UserRole).toInt() == hotkeysStackIndex)
                        {
                            hotkeysItem = item;
                            break;
                        }
                    }
                }
                if (hotkeysItem != nullptr && hotkeysItem->isHidden() && m_pagesSearch != nullptr)
                {
                    // Clear an active page search that hides the Hotkeys page.
                    m_pagesSearch->clear();
                }
                if (hotkeysItem != nullptr)
                {
                    const QSignalBlocker blocker(m_pagesTree);
                    if (QTreeWidgetItem* parentItem = hotkeysItem->parent())
                    {
                        parentItem->setExpanded(true);
                    }
                    m_pagesTree->setCurrentItem(hotkeysItem);
                }
                m_pagesStack->setCurrentIndex(hotkeysStackIndex);
            }
            // Put the user directly on the first conflicting row.
            const int conflictRow = conflicts.first().rowIndex;
            if (conflictRow >= 0 && conflictRow < m_shortcutTable->rowCount())
            {
                m_shortcutTable->setCurrentCell(conflictRow, 1);
                if (QTableWidgetItem* item = m_shortcutTable->item(conflictRow, 0))
                {
                    m_shortcutTable->scrollToItem(item, QAbstractItemView::PositionAtCenter);
                }
                if (conflictRow < static_cast<int>(m_shortcutRows.size()))
                {
                    ShortcutRow& row = m_shortcutRows.at(static_cast<std::size_t>(conflictRow));
                    if (row.edit != nullptr)
                    {
                        row.edit->setFocus(Qt::OtherFocusReason);
                    }
                }
            }
            return;
        }
        if (save()) accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(pagesSplitter, 1);
    layout->addWidget(buttons);

    // Restore the page that was open the last time the dialog was used.
    const int lastPage = Settings::instance().value(QStringLiteral("settingsDialog/lastPage"), 0).toInt();
    for (int groupRow = 0; groupRow < m_pagesTree->topLevelItemCount(); ++groupRow)
    {
        QTreeWidgetItem* groupItem = m_pagesTree->topLevelItem(groupRow);
        for (int row = 0; row < groupItem->childCount(); ++row)
        {
            QTreeWidgetItem* item = groupItem->child(row);
            if (item->data(0, Qt::UserRole).toInt() == lastPage)
            {
                m_pagesTree->setCurrentItem(item);
                groupRow = m_pagesTree->topLevelItemCount();
                break;
            }
        }
    }

    // Live preview: widget changes write their Settings key immediately
    // and re-apply (guarded by m_previewEnabled during load()). Cancel
    // restores only the keys edited by this dialog.
    const auto connectCombo = [this](QComboBox* combo, const QString& key) {
        connect(combo, &QComboBox::currentIndexChanged, this, [this, combo, key](int) {
            previewSetValue(key, combo->currentData());
        });
    };
    const auto connectSpin = [this](QSpinBox* spin, const QString& key) {
        connect(spin, &QSpinBox::valueChanged, this, [this, spin, key](int value) {
            previewSetValue(key, value);
        });
    };
    const auto connectCheck = [this](QCheckBox* check, const QString& key) {
        connect(check, &QCheckBox::toggled, this, [this, check, key](bool) {
            previewSetValue(key, check->isChecked());
        });
    };
    connectCombo(m_themeCombo, QLatin1String(settingsKey::appearanceTheme));
    connect(m_fontCombo, &QFontComboBox::currentFontChanged, this,
            [this](const QFont& font) { previewSetValue(QLatin1String(settingsKey::appearanceFontFamily), font.family()); });
    connectSpin(m_fontSizeSpin, QLatin1String(settingsKey::appearanceFontSize));
    connectSpin(m_fontZoomSpin, QStringLiteral("view/fontZoom"));
    connectCheck(m_synchronizeZoomCheck, QStringLiteral("view/synchronizeZoom"));
    connectCheck(m_showHiddenCheck, QLatin1String(settingsKey::behaviorShowHidden));
    connectCheck(m_confirmDeleteCheck, QLatin1String(settingsKey::behaviorConfirmPermanentDelete));
    connectCheck(m_indexFilesCheck, QLatin1String(settingsKey::behaviorIndexFiles));
    connectCheck(m_countFolderSizesCheck, QLatin1String(settingsKey::behaviorCountFolderSizes));
    connectCheck(m_exactFileSizesCheck, QLatin1String(settingsKey::behaviorExactFileSizes));
    connectCheck(m_showCenturyCheck, QStringLiteral("panels/showCentury"));
    connectCheck(m_dirBracketsCheck, QStringLiteral("panels/dirBrackets"));
    connectCheck(m_spaceMovesDownCheck, QStringLiteral("panels/spaceMovesDown"));
    connectSpin(m_historyLenSpin, QStringLiteral("panels/historyLen"));
    connectCheck(m_statusBarCheck, QStringLiteral("layout/statusBar"));
    connectCheck(m_tabHeaderCheck, QStringLiteral("layout/tabHeader"));
    connectCombo(m_tabShapeCombo, QStringLiteral("layout/tabShape"));
    connectCheck(m_showNavButtonsCheck, QLatin1String(settingsKey::behaviorShowNavButtons));
    connectCheck(m_showRefreshButtonCheck, QLatin1String(settingsKey::behaviorShowRefreshButton));
    connectCheck(m_showTreeButtonCheck, QLatin1String(settingsKey::behaviorShowTreeButton));
    connectCheck(m_smartWorkspaceCheck, QStringLiteral("behavior/smartWorkspaceRestore"));
    connectCheck(m_thumbnailsCheck, QStringLiteral("behavior/thumbnails"));
    connectCheck(m_showCommandLineCheck, QStringLiteral("behavior/showCommandLine"));
    connectCheck(m_verifySftpHostKeysCheck, QStringLiteral("sftp/verifyHostKeys"));
    connectCheck(m_singleInstanceCheck, QStringLiteral("behavior/singleInstance"));
    connectCheck(m_minimizeToTrayCheck, QStringLiteral("behavior/minimizeToTray"));
    connectCheck(m_explorerIntegrationCheck, QStringLiteral("integration/explorerIntegration"));
    connectCombo(m_explorerOpenModeCombo, QStringLiteral("integration/explorerOpenMode"));
    connectCheck(m_dialogTabBarCheck, QStringLiteral("integration/dialogTabBar"));
    connectCheck(m_vaultEnabledCheck, QStringLiteral("vault/enabled"));
    connectCombo(m_viewModeCombo, QStringLiteral("view/modeV2"));
    connectSpin(m_iconSizeSpin, QStringLiteral("view/iconSizePx"));
    connectCombo(m_orientationCombo, QStringLiteral("layout/orientation"));
    connectCombo(m_paneCountCombo, QStringLiteral("layout/paneCount"));
    connectCheck(m_highlightNewItemsCheck, QStringLiteral("view/highlightNewItems"));
    connectSpin(m_highlightNewMaxAgeSpin, QStringLiteral("view/highlightNewMaxAgeHours"));
    connectCheck(m_searchUseIndexCheck, QStringLiteral("search/useIndex"));
    connect(m_previewCommandEdit, &QLineEdit::editingFinished, this, [this] {
        previewSetValue(QLatin1String(settingsKey::previewCommand), m_previewCommandEdit->text().trimmed());
    });
    connect(m_editorCommandEdit, &QLineEdit::editingFinished, this, [this] {
        previewSetValue(QLatin1String(settingsKey::editorCommand), m_editorCommandEdit->text().trimmed());
    });
    connect(m_unrarPathEdit, &QLineEdit::editingFinished, this, [this] {
        previewSetValue(QStringLiteral("archives/unrarPath"), m_unrarPathEdit->text().trimmed());
    });
    connectSpin(m_viewerCacheSpin, QStringLiteral("viewer/cacheMb"));
    connectSpin(m_slideshowIntervalSpin, QStringLiteral("viewer/slideshowIntervalSec"));
    connectCheck(m_viewerWordWrapCheck, QStringLiteral("viewer/wordWrap"));
    connectCheck(m_viewerShrinkCheck, QStringLiteral("viewer/shrinkToFit"));
    connectCheck(m_viewerCenterCheck, QStringLiteral("viewer/centerImage"));
    connectSpin(m_viewerMarginSpin, QStringLiteral("viewer/marginsPx"));
    connectSpin(m_maxParallelSpin, QStringLiteral("operations/maxParallel"));
    connectSpin(m_retryCountSpin, QStringLiteral("operations/retryCount"));
    connectSpin(m_retryDelaySpin, QStringLiteral("operations/retryDelayMs"));
    connectCombo(m_conflictPolicyCombo, QStringLiteral("operations/defaultConflictPolicy"));
    connectCheck(m_verifyAfterCopyCheck, QStringLiteral("operations/verifyAfterCopy"));
    connect(m_speedLimitSpin, &QSpinBox::valueChanged, this, [this](int mibPerSecond) {
        previewSetValue(QStringLiteral("operations/speedLimitBytesPerSecond"),
                        static_cast<qlonglong>(mibPerSecond) * 1024 * 1024);
    });
    connectCheck(m_resumeCopiesCheck, QStringLiteral("operations/resumeCopies"));
    connectCheck(m_copyAclCheck, QStringLiteral("operations/copyAcl"));
    connectCheck(m_useRecycleBinCheck, QStringLiteral("operations/useRecycleBin"));
    connectCombo(m_hotPathsBarCombo, QStringLiteral("toolbars/hotPathsBar"));
    connectCheck(m_fKeyBarCheck, QStringLiteral("toolbars/fKeyBar"));
    connectCombo(m_monitorPositionCombo, QStringLiteral("monitor/position"));
    connectCheck(m_monitorCpuEnabledCheck, QStringLiteral("monitor/cpuEnabled"));
    connectCheck(m_monitorRamEnabledCheck, QStringLiteral("monitor/ramEnabled"));
    connectCheck(m_monitorGpuEnabledCheck, QStringLiteral("monitor/gpuEnabled"));
    connectCombo(m_monitorCpuModeCombo, QStringLiteral("monitor/cpuMode"));
    connectCombo(m_monitorRamModeCombo, QStringLiteral("monitor/ramMode"));
    connectCombo(m_monitorGpuModeCombo, QStringLiteral("monitor/gpuMode"));
    // External changes (e.g. hiding the bar from its own context menu while
    // this non-modal dialog is open) must be mirrored into the controls so
    // save() does not overwrite them with a stale value.
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key == QStringLiteral("toolbars/fKeyBar"))
        {
            const QSignalBlocker blocker(m_fKeyBarCheck);
            m_fKeyBarCheck->setChecked(
                Settings::instance().value(QStringLiteral("toolbars/fKeyBar"), true).toBool());
        }
        else if (key == QStringLiteral("toolbars/hotPathsBar"))
        {
            const QSignalBlocker blocker(m_hotPathsBarCombo);
            setComboBoxData(m_hotPathsBarCombo,
                            Settings::instance()
                                .value(QStringLiteral("toolbars/hotPathsBar"), QStringLiteral("off"))
                                .toString());
        }
        else if (key == QStringLiteral("monitor/position"))
        {
            const QSignalBlocker blocker(m_monitorPositionCombo);
            setComboBoxData(m_monitorPositionCombo,
                            normalizeMonitorPosition(
                                Settings::instance()
                                    .value(QStringLiteral("monitor/position"), QStringLiteral("bottom"))
                                    .toString()));
        }
        else if (key == QStringLiteral("monitor/order"))
        {
            refreshMonitorOrderList(normalizeMonitorMetricOrder(
                Settings::instance()
                    .value(QStringLiteral("monitor/order"), QStringLiteral("cpu,ram,gpu"))
                    .toString()));
        }
        else if (key.startsWith(QStringLiteral("monitor/")))
        {
            const auto syncMetric = [&key](const QString& metric, QCheckBox* check, QComboBox* mode) {
                if (key == QStringLiteral("monitor/%1Enabled").arg(metric))
                {
                    const QSignalBlocker blocker(check);
                    check->setChecked(
                        Settings::instance().value(key, true).toBool());
                }
                else if (key == QStringLiteral("monitor/%1Mode").arg(metric))
                {
                    const QSignalBlocker blocker(mode);
                    setComboBoxData(mode,
                                    normalizeMonitorMetricMode(
                                        Settings::instance()
                                            .value(key, QStringLiteral("combo"))
                                            .toString()));
                }
            };
            syncMetric(QStringLiteral("cpu"), m_monitorCpuEnabledCheck, m_monitorCpuModeCombo);
            syncMetric(QStringLiteral("ram"), m_monitorRamEnabledCheck, m_monitorRamModeCombo);
            syncMetric(QStringLiteral("gpu"), m_monitorGpuEnabledCheck, m_monitorGpuModeCombo);
        }
    });
    for (const ShortcutRow& row : m_shortcutRows)
    {
        if (row.edit != nullptr)
        {
            const QString id = row.id;
            QKeySequenceEdit* edit = row.edit;
            connect(edit, &QKeySequenceEdit::editingFinished, this,
                    [this, id, edit] { previewSetValue(QStringLiteral("shortcuts/%1").arg(id), edit->keySequence().toString()); });
        }
    }

    load();
    connect(m_tcSchemeCombo, &QComboBox::currentIndexChanged, this, &SettingsDialog::applyTcColorScheme);
    // Re-selecting the displayed scheme also switches back from a built-in theme.
    connect(m_tcSchemeCombo, &QComboBox::activated, this, [this] {
        if (m_themeCombo->currentData().toString() != QStringLiteral("custom")
            || Settings::instance().value(QStringLiteral("appearance/customPaletteV1")) != m_tcSchemeCombo->currentData())
        {
            applyTcColorScheme();
        }
    });
    connect(importNativeToolbarsButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Import Toolbar Definition"), QString(),
            tr("Toolbar definitions (*.json *.xml);;JSON files (*.json);;XML files (*.xml);;All files (*.*)"));
        if (path.isEmpty()) return;
        QString error;
        const QList<ToolbarDef> imported = ToolbarDefinitions::loadFromFile(path, &error);
        if (!error.isEmpty())
        {
            QMessageBox::warning(this, tr("Import Toolbar Definition"), tr("Could not read toolbar definition:\n%1").arg(error));
            return;
        }
        commitToolbarSettings();
        m_toolbars = imported;
        m_toolbarConfigValid = true;
        m_toolbarConfigError.clear();
        m_currentSettingsToolbar = m_toolbars.isEmpty() ? -1 : 0;
        refreshSettingsToolbarList();
    });
    connect(exportNativeToolbarsButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(
            this, tr("Export Toolbar Definition"), QStringLiteral("toolbars.json"),
            tr("Toolbar definitions (*.json *.xml);;JSON files (*.json);;XML files (*.xml)"));
        if (path.isEmpty()) return;
        QString destination = path;
        const QString suffix = QFileInfo(destination).suffix().toLower();
        if (suffix != QStringLiteral("json") && suffix != QStringLiteral("xml"))
        {
            QMessageBox::warning(this, tr("Export Toolbar Definition"), tr("Choose a .json or .xml file."));
            return;
        }
        QString error;
        if (!ToolbarDefinitions::saveToFile(destination, m_toolbars, &error))
            QMessageBox::warning(this, tr("Export Toolbar Definition"), tr("Could not write toolbar definition:\n%1").arg(error));
        else
            QMessageBox::information(this, tr("Export Toolbar Definition"), tr("Exported to:\n%1").arg(destination));
    });
    refreshPluginList();
    if (!restoreGeometry(Settings::instance().value(QStringLiteral("settingsDialog/geometry")).toByteArray()))
    {
        resize(880, 640);
    }
}

SettingsDialog::~SettingsDialog()
{
    // Parent destruction can bypass done(). Avoid callbacks into partially
    // destroyed windows, including those connected directly to Settings.
    if (m_previewEnabled && !m_configImported && !m_previewSnapshot.isEmpty())
    {
        const QSignalBlocker blocker(Settings::instance());
        restorePreviewSnapshot(false);
    }
}

void SettingsDialog::done(int result)
{
    if (result != QDialog::Accepted)
    {
        restorePreviewSnapshot(true);
    }
    m_previewEnabled = false;
    if (m_configImported)
    {
        QDialog::done(result);
        return;
    }
    Settings::instance().setValue(QStringLiteral("settingsDialog/geometry"), saveGeometry());
    if (m_pagesStack != nullptr)
    {
        Settings::instance().setValue(QStringLiteral("settingsDialog/lastPage"), m_pagesStack->currentIndex());
    }
    QDialog::done(result);
}

void SettingsDialog::setActionIconTargets(const QList<QPair<QString, QString>>& targets)
{
    m_actionIconTargets = targets;
    if (m_actionIconList != nullptr)
    {
        refreshActionIconList();
    }
}

void SettingsDialog::refreshActionIconList()
{
    if (m_actionIconList == nullptr)
    {
        return;
    }
    const int currentRow = m_actionIconList->currentRow();
    m_actionIconList->clear();
    for (const auto& [id, label] : m_actionIconTargets)
    {
        const auto overrideIt = m_actionIconOverrides.find(id);
        const bool hasOverride = overrideIt != m_actionIconOverrides.cend();
        auto* item = new QListWidgetItem(hasOverride ? QStringLiteral("%1  [%2]").arg(label, tr("custom"))
                                                     : label,
                                         m_actionIconList);
        const QIcon icon = hasOverride ? win::loadLibraryIcon(overrideIt.value().path, overrideIt.value().index, 32)
                                       : actionIcons::resolvedActionIcon(id);
        if (!icon.isNull())
        {
            item->setIcon(icon);
        }
    }
    const bool hasSelection = !m_actionIconTargets.isEmpty();
    const int row = hasSelection ? qBound(0, currentRow, m_actionIconTargets.size() - 1) : -1;
    m_actionIconList->setCurrentRow(row);
    m_pickActionIconButton->setEnabled(hasSelection);
    m_resetActionIconButton->setEnabled(
        hasSelection && m_actionIconOverrides.contains(m_actionIconTargets.at(row).first));
}

void SettingsDialog::pickActionIcon()
{
    const int row = m_actionIconList->currentRow();
    if (row < 0 || row >= m_actionIconTargets.size())
    {
        return;
    }
    const QString id = m_actionIconTargets.at(row).first;
    const auto it = m_actionIconOverrides.find(id);
    IconPickerDialog picker(this);
    picker.setSelection(it != m_actionIconOverrides.cend() ? it.value().path : QString(),
                        it != m_actionIconOverrides.cend() ? it.value().index : 0);
    if (picker.exec() != QDialog::Accepted)
    {
        return;
    }
    if (picker.iconPath().trimmed().isEmpty())
    {
        m_actionIconOverrides.remove(id);
    }
    else
    {
        m_actionIconOverrides.insert(id, actionIcons::IconOverride{picker.iconPath(), picker.iconIndex()});
    }
    previewActionIcons();
    refreshActionIconList();
    m_actionIconList->setCurrentRow(row);
}

void SettingsDialog::resetActionIcon()
{
    const int row = m_actionIconList->currentRow();
    if (row < 0 || row >= m_actionIconTargets.size())
    {
        return;
    }
    m_actionIconOverrides.remove(m_actionIconTargets.at(row).first);
    previewActionIcons();
    refreshActionIconList();
    m_actionIconList->setCurrentRow(row);
}

void SettingsDialog::previewActionIcons()
{
    if (m_previewEnabled && !m_configImported)
    {
        const QString key = QStringLiteral("actions/iconOverridesV1");
        const QVariant before = Settings::instance().value(key);
        actionIcons::saveIconOverrides(m_actionIconOverrides);
        recordPreview(key, before, Settings::instance().value(key));
        emit settingsApplied();
    }
}

void SettingsDialog::refreshContextMenuList()
{
    const int currentRow = m_contextMenuList->currentRow();
    m_contextMenuList->clear();
    for (const ContextMenuCustomItem& item : m_contextMenuItems)
    {
        QString suffix;
        if (item.appliesTo == QStringLiteral("files"))
        {
            suffix = tr(" (files only)");
        }
        else if (item.appliesTo == QStringLiteral("folders"))
        {
            suffix = tr(" (folders only)");
        }
        else if (item.appliesTo == QStringLiteral("background"))
        {
            suffix = tr(" (background only)");
        }
        auto* listItem = new QListWidgetItem(item.name + suffix, m_contextMenuList);
        listItem->setFlags(listItem->flags() | Qt::ItemIsUserCheckable);
        listItem->setCheckState(item.enabled ? Qt::Checked : Qt::Unchecked);
        if (!item.iconPath.isEmpty())
        {
            const QIcon icon = win::loadLibraryIcon(item.iconPath, item.iconIndex, 32);
            if (!icon.isNull())
            {
                listItem->setIcon(icon);
            }
        }
    }
    const int row = !m_contextMenuItems.isEmpty()
                        ? qBound(0, currentRow, m_contextMenuItems.size() - 1)
                        : -1;
    m_contextMenuList->setCurrentRow(row);
    const bool hasSelection = row >= 0;
    m_editContextMenuButton->setEnabled(hasSelection);
    m_deleteContextMenuButton->setEnabled(hasSelection);
    m_moveContextUpButton->setEnabled(hasSelection && row > 0);
    m_moveContextDownButton->setEnabled(hasSelection && row + 1 < m_contextMenuItems.size());
    if (m_previewEnabled && !m_configImported)
    {
        const QString key = QStringLiteral("contextMenu/customItemsV1");
        const QVariant before = Settings::instance().value(key);
        saveContextMenuCustomItems(m_contextMenuItems);
        recordPreview(key, before, Settings::instance().value(key));
    }
}

bool SettingsDialog::editContextMenuItem(ContextMenuCustomItem& item)
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Context Menu Item"));
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* nameEdit = new QLineEdit(item.name, &dialog);
    auto* commandEdit = new QLineEdit(item.command, &dialog);
    auto* browseCommandButton = new QPushButton(tr("Browse..."), &dialog);
    auto* commandRow = new QWidget(&dialog);
    auto* commandRowLayout = new QHBoxLayout(commandRow);
    commandRowLayout->setContentsMargins(0, 0, 0, 0);
    commandRowLayout->addWidget(commandEdit, 1);
    commandRowLayout->addWidget(browseCommandButton);
    connect(browseCommandButton, &QPushButton::clicked, &dialog, [this, commandEdit] {
        const QString path =
            QFileDialog::getOpenFileName(this, tr("Select Program"), QFileInfo(commandEdit->text()).absolutePath(),
                                         tr("Programs (*.exe *.bat *.cmd *.com);;All Files (*.*)"));
        if (!path.isEmpty())
        {
            commandEdit->setText(QDir::toNativeSeparators(path));
        }
    });

    auto* argumentsEdit = new QPlainTextEdit(&dialog);
    argumentsEdit->setPlaceholderText(
        tr("One argument per line. Placeholders: %p %t %d %f %n"));
    argumentsEdit->setPlainText(item.arguments.join(u'\n'));

    auto* appliesCombo = new QComboBox(&dialog);
    appliesCombo->addItem(tr("Anywhere"), QStringLiteral("any"));
    appliesCombo->addItem(tr("Files only"), QStringLiteral("files"));
    appliesCombo->addItem(tr("Folders only"), QStringLiteral("folders"));
    appliesCombo->addItem(tr("Background only"), QStringLiteral("background"));
    setComboBoxData(appliesCombo, item.appliesTo);

    auto* enabledCheck = new QCheckBox(tr("Enabled"), &dialog);
    enabledCheck->setChecked(item.enabled);
    auto* separatorCheck = new QCheckBox(tr("Separator before the item"), &dialog);
    separatorCheck->setChecked(item.separatorBefore);

    auto* iconEdit = new QLineEdit(item.iconPath, &dialog);
    iconEdit->setPlaceholderText(tr("Blank = no icon"));
    auto* iconIndexSpin = new QSpinBox(&dialog);
    iconIndexSpin->setRange(0, 100000);
    iconIndexSpin->setValue(item.iconIndex);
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
    auto* pickIconButton = new QPushButton(tr("Pick Icon..."), &dialog);
    auto* iconRow = new QWidget(&dialog);
    auto* iconRowLayout = new QHBoxLayout(iconRow);
    iconRowLayout->setContentsMargins(0, 0, 0, 0);
    iconRowLayout->addWidget(iconEdit, 1);
    iconRowLayout->addWidget(iconIndexSpin);
    iconRowLayout->addWidget(iconPreview);
    iconRowLayout->addWidget(pickIconButton);
    connect(pickIconButton, &QPushButton::clicked, &dialog, [this, iconEdit, iconIndexSpin] {
        IconPickerDialog picker(this);
        picker.setSelection(iconEdit->text().trimmed(), iconIndexSpin->value());
        if (picker.exec() == QDialog::Accepted)
        {
            iconEdit->setText(QDir::toNativeSeparators(picker.iconPath()));
            iconIndexSpin->setValue(picker.iconIndex());
        }
    });

    auto* workingDirEdit = new QLineEdit(item.workingDirectory, &dialog);
    workingDirEdit->setPlaceholderText(tr("Blank = clicked folder"));
    auto* runModeCombo = new QComboBox(&dialog);
    runModeCombo->addItem(tr("Normal"), 0);
    runModeCombo->addItem(tr("Terminal (stay open)"), 1);
    runModeCombo->addItem(tr("Terminal (close after)"), 2);
    runModeCombo->addItem(tr("Hidden"), 3);
    runModeCombo->addItem(tr("As administrator"), 4);
    runModeCombo->setCurrentIndex(qBound(0, item.runMode, 4));
    auto* throughShellCheck = new QCheckBox(tr("Through shell (.bat, one call per file)"), &dialog);
    throughShellCheck->setChecked(item.throughShell);
    auto* closeShellCheck = new QCheckBox(tr("Close shell window after the run"), &dialog);
    closeShellCheck->setChecked(item.closeShell);

    auto* form = new QFormLayout(&dialog);
    form->addRow(tr("Name:"), nameEdit);
    form->addRow(tr("Command:"), commandRow);
    form->addRow(tr("Arguments:"), argumentsEdit);
    form->addRow(tr("Working directory:"), workingDirEdit);
    form->addRow(tr("Run mode:"), runModeCombo);
    form->addRow(tr("Show for:"), appliesCombo);
    form->addRow(tr("Icon:"), iconRow);
    form->addRow(throughShellCheck);
    form->addRow(closeShellCheck);
    form->addRow(enabledCheck);
    form->addRow(separatorCheck);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&dialog, nameEdit, commandEdit] {
        if (nameEdit->text().trimmed().isEmpty())
        {
            QMessageBox::warning(&dialog, tr("Context Menu Item"), tr("A name is required."));
            return;
        }
        if (commandEdit->text().trimmed().isEmpty())
        {
            QMessageBox::warning(&dialog, tr("Context Menu Item"), tr("A command is required."));
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted)
    {
        return false;
    }
    item.name = nameEdit->text().trimmed();
    item.command = commandEdit->text().trimmed();
    item.arguments.clear();
    for (const QString& line : argumentsEdit->toPlainText().split(u'\n', Qt::SkipEmptyParts))
    {
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty())
        {
            item.arguments.append(trimmed);
        }
    }
    item.appliesTo = appliesCombo->currentData().toString();
    item.enabled = enabledCheck->isChecked();
    item.separatorBefore = separatorCheck->isChecked();
    item.iconPath = iconEdit->text().trimmed();
    item.iconIndex = iconIndexSpin->value();
    item.workingDirectory = workingDirEdit->text().trimmed();
    item.runMode = runModeCombo->currentData().toInt();
    item.throughShell = throughShellCheck->isChecked();
    item.closeShell = closeShellCheck->isChecked();
    return true;
}

void SettingsDialog::addContextMenuItem()
{
    ContextMenuCustomItem item;
    if (editContextMenuItem(item))
    {
        m_contextMenuItems.append(item);
        refreshContextMenuList();
        m_contextMenuList->setCurrentRow(m_contextMenuItems.size() - 1);
    }
}

void SettingsDialog::editSelectedContextMenuItem()
{
    const int row = m_contextMenuList->currentRow();
    if (row < 0 || row >= m_contextMenuItems.size())
    {
        return;
    }
    if (editContextMenuItem(m_contextMenuItems[row]))
    {
        refreshContextMenuList();
        m_contextMenuList->setCurrentRow(row);
    }
}

void SettingsDialog::deleteSelectedContextMenuItem()
{
    const int row = m_contextMenuList->currentRow();
    if (row < 0 || row >= m_contextMenuItems.size())
    {
        return;
    }
    m_contextMenuItems.removeAt(row);
    refreshContextMenuList();
    if (!m_contextMenuItems.isEmpty())
    {
        m_contextMenuList->setCurrentRow(qMin(row, m_contextMenuItems.size() - 1));
    }
}

void SettingsDialog::moveSelectedContextMenuItem(int direction)
{
    const int row = m_contextMenuList->currentRow();
    const int target = row + direction;
    if (row < 0 || row >= m_contextMenuItems.size() || target < 0 || target >= m_contextMenuItems.size())
    {
        return;
    }
    m_contextMenuItems.swapItemsAt(row, target);
    refreshContextMenuList();
    m_contextMenuList->setCurrentRow(target);
}

void SettingsDialog::load()
{
    const Settings& settings = Settings::instance();

    // Gray (dark) is the default for a fresh profile; "light" from older
    // profiles is no longer offered and maps to gray via ThemeManager.
    const QString theme =
        settings.value(QLatin1String(settingsKey::appearanceTheme), QStringLiteral("dark")).toString();
    m_themeCombo->setCurrentIndex(std::max(0, m_themeCombo->findData(theme)));
    {
        const QString paletteJson = settings.value(QStringLiteral("appearance/customPaletteV1")).toString();
        if (!paletteJson.isEmpty())
        {
            const int schemeIndex = m_tcSchemeCombo->findData(paletteJson);
            if (schemeIndex >= 0)
            {
                m_tcSchemeCombo->setCurrentIndex(schemeIndex);
            }
        }
    }

    const QFont currentFont = font();
    m_fontCombo->setCurrentFont(
        QFont(settings.value(QLatin1String(settingsKey::appearanceFontFamily), currentFont.family()).toString()));
    m_fontSizeSpin->setValue(
        settings.value(QLatin1String(settingsKey::appearanceFontSize), currentFont.pointSize()).toInt());
    m_fontZoomSpin->setValue(
        std::clamp(settings.value(QStringLiteral("view/fontZoom"), 100).toInt(), 50, 250));
    m_synchronizeZoomCheck->setChecked(settings.value(QStringLiteral("view/synchronizeZoom"), false).toBool());
    m_accentColor = settings.value(QStringLiteral("appearance/accentColor")).toString();
    updateAccentColorUi();

    m_showHiddenCheck->setChecked(settings.value(QLatin1String(settingsKey::behaviorShowHidden), false).toBool());
    m_confirmDeleteCheck->setChecked(
        settings.value(QLatin1String(settingsKey::behaviorConfirmPermanentDelete), true).toBool());
    m_indexFilesCheck->setChecked(settings.value(QLatin1String(settingsKey::behaviorIndexFiles), true).toBool());
    m_countFolderSizesCheck->setChecked(
        settings.value(QLatin1String(settingsKey::behaviorCountFolderSizes), false).toBool());
    m_exactFileSizesCheck->setChecked(
        settings.value(QLatin1String(settingsKey::behaviorExactFileSizes), true).toBool());
    m_showCenturyCheck->setChecked(settings.value(QStringLiteral("panels/showCentury"), true).toBool());
    m_dirBracketsCheck->setChecked(settings.value(QStringLiteral("panels/dirBrackets"), false).toBool());
    m_spaceMovesDownCheck->setChecked(settings.value(QStringLiteral("panels/spaceMovesDown"), true).toBool());
    m_historyLenSpin->setValue(std::clamp(settings.value(QStringLiteral("panels/historyLen"), 20).toInt(), 5, 500));
    m_statusBarCheck->setChecked(settings.value(QStringLiteral("layout/statusBar"), true).toBool());
    m_tabHeaderCheck->setChecked(settings.value(QStringLiteral("layout/tabHeader"), true).toBool());
    m_tabShapeCombo->setCurrentIndex(std::max(
        0, m_tabShapeCombo->findData(settings.value(QStringLiteral("layout/tabShape"), QStringLiteral("rounded"))
                                        .toString())));
    m_showNavButtonsCheck->setChecked(
        settings.value(QLatin1String(settingsKey::behaviorShowNavButtons), true).toBool());
    m_showRefreshButtonCheck->setChecked(
        settings.value(QLatin1String(settingsKey::behaviorShowRefreshButton), true).toBool());
    m_showTreeButtonCheck->setChecked(
        settings.value(QLatin1String(settingsKey::behaviorShowTreeButton), true).toBool());
    const QVariant savedViewMode = settings.value(QStringLiteral("view/modeV2"));
    const int viewMode =
        savedViewMode.isValid() ? savedViewMode.toInt() : settings.value(QStringLiteral("view/mode"), 0).toInt();
    m_viewModeCombo->setCurrentIndex(std::max(0, m_viewModeCombo->findData(std::clamp(viewMode, 0, 10))));

    m_smartWorkspaceCheck->setChecked(
        settings.value(QStringLiteral("behavior/smartWorkspaceRestore"), true).toBool());
    m_thumbnailsCheck->setChecked(settings.value(QStringLiteral("behavior/thumbnails"), true).toBool());
    m_showCommandLineCheck->setChecked(settings.value(QStringLiteral("behavior/showCommandLine"), true).toBool());
    m_verifySftpHostKeysCheck->setChecked(settings.value(QStringLiteral("sftp/verifyHostKeys"), true).toBool());
    m_singleInstanceCheck->setChecked(settings.value(QStringLiteral("behavior/singleInstance"), false).toBool());
    m_minimizeToTrayCheck->setChecked(settings.value(QStringLiteral("behavior/minimizeToTray"), false).toBool());
    m_explorerIntegrationCheck->setChecked(
        settings.value(QStringLiteral("integration/explorerIntegration"), false).toBool());
    setComboBoxData(m_explorerOpenModeCombo,
                    settings.value(QStringLiteral("integration/explorerOpenMode"), QStringLiteral("tab")).toString());
    m_explorerOpenModeCombo->setEnabled(m_explorerIntegrationCheck->isChecked());
    m_dialogTabBarCheck->setChecked(settings.value(QStringLiteral("integration/dialogTabBar"), false).toBool());
    m_iconSizeSpin->setValue(
        std::clamp(settings.value(QStringLiteral("view/iconSizePx"), 48).toInt(), 16, 256));
    setComboBoxData(m_orientationCombo,
                    settings.value(QStringLiteral("layout/orientation"), static_cast<int>(Qt::Horizontal)).toInt());
    setComboBoxData(m_paneCountCombo,
                    settings.value(QStringLiteral("layout/paneCount"), 2).toInt());
    m_highlightNewItemsCheck->setChecked(
        settings.value(QStringLiteral("view/highlightNewItems"), true).toBool());
    m_highlightNewMaxAgeSpin->setValue(
        std::clamp(settings.value(QStringLiteral("view/highlightNewMaxAgeHours"), 24).toInt(), 1, 8760));
    m_highlightNewMaxAgeSpin->setEnabled(m_highlightNewItemsCheck->isChecked());

    m_searchUseIndexCheck->setChecked(settings.value(QStringLiteral("search/useIndex"), false).toBool());

    m_contextMenuItems = loadContextMenuCustomItems();
    refreshContextMenuList();
    m_actionIconOverrides = actionIcons::loadIconOverrides();
    refreshActionIconList();
    setComboBoxData(m_contextMenuPositionCombo,
                    settings.value(QStringLiteral("contextMenu/customPosition"), QStringLiteral("top")).toString());

    m_previewCommandEdit->setText(settings.value(QLatin1String(settingsKey::previewCommand)).toString());
    m_editorCommandEdit->setText(
        settings.value(QLatin1String(settingsKey::editorCommand)).isValid()
            ? settings.value(QLatin1String(settingsKey::editorCommand)).toString()
            : QStringLiteral("notepad.exe %f"));
    m_unrarPathEdit->setText(settings.value(QStringLiteral("archives/unrarPath")).toString());
    m_viewerCacheSpin->setValue(
        std::clamp(settings.value(QStringLiteral("viewer/cacheMb"), 256).toInt(), 16, 2048));
    m_slideshowIntervalSpin->setValue(
        std::clamp(settings.value(QStringLiteral("viewer/slideshowIntervalSec"), 3).toInt(), 1, 3600));
    m_viewerWordWrapCheck->setChecked(settings.value(QStringLiteral("viewer/wordWrap"), false).toBool());
    m_viewerShrinkCheck->setChecked(settings.value(QStringLiteral("viewer/shrinkToFit"), true).toBool());
    m_viewerCenterCheck->setChecked(settings.value(QStringLiteral("viewer/centerImage"), true).toBool());
    m_viewerMarginSpin->setValue(
        std::clamp(settings.value(QStringLiteral("viewer/marginsPx"), 0).toInt(), 0, 200));
    setComboBoxData(m_hotPathsBarCombo,
                    settings.value(QStringLiteral("toolbars/hotPathsBar"), QStringLiteral("off")).toString());
    m_fKeyBarCheck->setChecked(settings.value(QStringLiteral("toolbars/fKeyBar"), true).toBool());
    setComboBoxData(m_monitorPositionCombo,
                    normalizeMonitorPosition(
                        settings.value(QStringLiteral("monitor/position"), QStringLiteral("bottom")).toString()));
    m_monitorCpuEnabledCheck->setChecked(settings.value(QStringLiteral("monitor/cpuEnabled"), true).toBool());
    m_monitorRamEnabledCheck->setChecked(settings.value(QStringLiteral("monitor/ramEnabled"), true).toBool());
    m_monitorGpuEnabledCheck->setChecked(settings.value(QStringLiteral("monitor/gpuEnabled"), true).toBool());
    setComboBoxData(m_monitorCpuModeCombo,
                    normalizeMonitorMetricMode(
                        settings.value(QStringLiteral("monitor/cpuMode"), QStringLiteral("combo")).toString()));
    setComboBoxData(m_monitorRamModeCombo,
                    normalizeMonitorMetricMode(
                        settings.value(QStringLiteral("monitor/ramMode"), QStringLiteral("combo")).toString()));
    setComboBoxData(m_monitorGpuModeCombo,
                    normalizeMonitorMetricMode(
                        settings.value(QStringLiteral("monitor/gpuMode"), QStringLiteral("combo")).toString()));
    refreshMonitorOrderList(normalizeMonitorMetricOrder(
        settings.value(QStringLiteral("monitor/order"), QStringLiteral("cpu,ram,gpu")).toString()));
    m_vaultEnabledCheck->setChecked(settings.value(QStringLiteral("vault/enabled"), false).toBool());
    refreshVaultUi();

    for (std::size_t i = 0; i < m_placeSectionChecks.size(); ++i)
    {
        static const char* const sectionIds[] = {"quickAccess", "custom", "pinned", "drives", "recent",
                                                 "system",      "remote", "smart",  "collections"};
        if (m_placeSectionChecks[i] != nullptr)
        {
            m_placeSectionChecks[i]->setChecked(
                settings.value(QStringLiteral("places/sections/%1").arg(QLatin1String(sectionIds[i])), true)
                    .toBool());
        }
    }
    setComboBoxData(m_placesDensityCombo,
                    settings.value(QStringLiteral("places/density"), QStringLiteral("comfortable")).toString());
    setComboBoxData(m_placesModeCombo,
                    settings.value(QStringLiteral("places/mode"), QStringLiteral("places")).toString());
    m_placesIndentationSpin->setValue(
        std::clamp(settings.value(QStringLiteral("places/indentation"), 0).toInt(), 0, 40));
    m_placesRecentSpin->setValue(
        std::clamp(settings.value(QStringLiteral("places/recentCount"), 10).toInt(), 0, 50));
    m_placesShowIconsCheck->setChecked(settings.value(QStringLiteral("places/showIcons"), true).toBool());
    {
        const QString customText = settings.value(QStringLiteral("places/customPlaces")).toString();
        const QJsonDocument customDoc = QJsonDocument::fromJson(customText.toUtf8());
        m_customPlaces.clear();
        if (customDoc.isArray())
        {
            for (const QJsonValue& value : customDoc.array())
            {
                const QJsonObject object = value.toObject();
                const QString path = object.value(QStringLiteral("path")).toString();
                if (!path.isEmpty())
                {
                    m_customPlaces.append({object.value(QStringLiteral("name")).toString(), path});
                }
            }
        }
        refreshCustomPlacesList();
    }
    const QString savedIconPack = settings.value(QStringLiteral("toolbar/iconPackPath")).toString();
    m_iconPackEdit->setText(iconPackResolvedPath(savedIconPack));
    if (m_iconPackRefreshTimer != nullptr)
    {
        m_iconPackRefreshTimer->stop();
    }
    refreshIconPackPreview();

    m_profileCombo->clear();
    const QStringList profiles = settings.availableProfiles();
    m_profileCombo->addItems(profiles);
    const int profileIndex = m_profileCombo->findText(settings.activeProfile());
    m_profileCombo->setCurrentIndex(profileIndex >= 0 ? profileIndex : 0);

    m_maxParallelSpin->setValue(std::clamp(settings.value(QStringLiteral("operations/maxParallel"), 2).toInt(), 1, 16));
    m_retryCountSpin->setValue(std::clamp(settings.value(QStringLiteral("operations/retryCount"), 2).toInt(), 0, 10));
    m_retryDelaySpin->setValue(
        std::clamp(settings.value(QStringLiteral("operations/retryDelayMs"), 500).toInt(), 0, 60000));
    const QString policy =
        settings.value(QStringLiteral("operations/defaultConflictPolicy"), QStringLiteral("ask")).toString();
    m_conflictPolicyCombo->setCurrentIndex(std::max(0, m_conflictPolicyCombo->findData(policy)));
    m_verifyAfterCopyCheck->setChecked(settings.value(QStringLiteral("operations/verifyAfterCopy"), false).toBool());
    {
        const qlonglong bytesPerSecond =
            settings.value(QStringLiteral("operations/speedLimitBytesPerSecond"), 0).toLongLong();
        const qlonglong mibPerSecond =
            std::clamp((bytesPerSecond + 512 * 1024) / (1024 * 1024), 0LL, 1024LL);
        m_speedLimitSpin->setValue(static_cast<int>(mibPerSecond));
    }
    m_resumeCopiesCheck->setChecked(settings.value(QStringLiteral("operations/resumeCopies"), false).toBool());
    m_copyAclCheck->setChecked(settings.value(QStringLiteral("operations/copyAcl"), false).toBool());
    m_useRecycleBinCheck->setChecked(settings.value(QStringLiteral("operations/useRecycleBin"), true).toBool());

    for (ShortcutRow& row : m_shortcutRows) {
        if (row.edit == nullptr) {
            continue;
        }
        const QVariant saved = settings.value(QStringLiteral("shortcuts/%1").arg(row.id));
        row.edit->setKeySequence(saved.isValid() ? QKeySequence(saved.toString()) : row.defaultSequence);
    }

    const ToolbarConfigLoadResult toolbarLoad = loadToolbarConfig();
    m_toolbars = toolbarLoad.definitions;
    m_toolbarConfigValid = toolbarLoad.valid;
    m_toolbarConfigError = toolbarLoad.error;
    if (!m_toolbarConfigValid)
    {
        QMessageBox::warning(this, tr("Toolbars"), m_toolbarConfigError);
    }
    m_currentSettingsToolbar = m_toolbars.isEmpty() ? -1 : 0;
    refreshSettingsToolbarList();
    m_snapshotToolbars = m_toolbars;
    m_previewEnabled = true;
}

void SettingsDialog::setToolbarActionIds(const QStringList& ids)
{
    m_toolbarActionIds = ids;
}

void SettingsDialog::setToolbarActionCategories(const QHash<QString, QString>& categories)
{
    m_toolbarActionCategories = categories;
}

void SettingsDialog::setContextProvider(std::function<placeholders::Context()> provider)
{
    m_contextProvider = std::move(provider);
}

void SettingsDialog::setMasterPasswordStore(win::MasterPasswordStore* store)
{
    m_masterPasswordStore = store;
    refreshVaultUi();
}

win::MasterPasswordStore& SettingsDialog::vaultStore() const
{
    return m_masterPasswordStore != nullptr ? *m_masterPasswordStore : sharedMasterPasswordStore();
}

void SettingsDialog::refreshVaultUi()
{
    if (m_vaultStatusLabel == nullptr || m_vaultSetChangeButton == nullptr)
    {
        return; // section widgets are built in the constructor before load()
    }
    win::MasterPasswordStore& store = vaultStore();
    const bool exists = QFileInfo::exists(store.vaultPath());
    const bool unlocked = store.isUnlocked();
    const QString path = QDir::toNativeSeparators(store.vaultPath());
    m_vaultStatusLabel->setText(!exists ? tr("No vault (locked): %1").arg(path)
                                       : unlocked ? tr("Unlocked: %1").arg(path)
                                                  : tr("Locked: %1").arg(path));
    m_vaultSetChangeButton->setText(exists ? tr("Change password") : tr("Set password"));
    m_vaultSetChangeButton->setEnabled(!exists || unlocked);
    m_vaultSetChangeButton->setToolTip(
        exists && unlocked ? tr("Re-encrypts the unlocked vault under the typed new password")
                           : exists ? tr("Unlock the vault first, then type the new password twice")
                                    : QString());
    m_vaultUnlockButton->setEnabled(exists && !unlocked);
    m_vaultLockButton->setEnabled(unlocked);
    m_vaultPasswordEdit->setEnabled(true);
    m_vaultConfirmEdit->setEnabled(!exists || unlocked);
    m_vaultHintLabel->setVisible(exists);
}

namespace {
win::PluginKind pluginKindOf(const QListWidgetItem* item)
{
    return item != nullptr ? static_cast<win::PluginKind>(item->data(Qt::UserRole + 1).toInt())
                           : win::PluginKind::Wdx;
}

std::optional<win::PluginKind> pluginKindFromExtension(const QString& path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QStringLiteral("wlx") || suffix == QStringLiteral("wlx64"))
    {
        return win::PluginKind::Wlx;
    }
    if (suffix == QStringLiteral("wdx") || suffix == QStringLiteral("wdx64"))
    {
        return win::PluginKind::Wdx;
    }
    if (suffix == QStringLiteral("wcx") || suffix == QStringLiteral("wcx64"))
    {
        return win::PluginKind::Wcx;
    }
    if (suffix == QStringLiteral("wfx") || suffix == QStringLiteral("wfx64"))
    {
        return win::PluginKind::Wfx;
    }
    return std::nullopt;
}

std::optional<win::PluginKind> pluginKindFromManifestType(const QString& type)
{
    const QString normalized = type.trimmed().toLower();
    if (normalized == QStringLiteral("wlx") || normalized == QStringLiteral("wlx64"))
    {
        return win::PluginKind::Wlx;
    }
    if (normalized == QStringLiteral("wdx") || normalized == QStringLiteral("wdx64"))
    {
        return win::PluginKind::Wdx;
    }
    if (normalized == QStringLiteral("wcx") || normalized == QStringLiteral("wcx64"))
    {
        return win::PluginKind::Wcx;
    }
    if (normalized == QStringLiteral("wfx") || normalized == QStringLiteral("wfx64"))
    {
        return win::PluginKind::Wfx;
    }
    return std::nullopt;
}

bool samePluginPath(const QString& left, const QString& right)
{
    return QDir::cleanPath(left).compare(QDir::cleanPath(right), Qt::CaseInsensitive) == 0;
}
} // namespace

void SettingsDialog::refreshPluginList()
{
    if (m_pluginList == nullptr || m_pluginKindCombo == nullptr)
    {
        return;
    }
    const auto kind = static_cast<win::PluginKind>(m_pluginKindCombo->currentData().toInt());
    QString previousPath;
    if (const QListWidgetItem* current = m_pluginList->currentItem(); current != nullptr)
    {
        previousPath = current->data(Qt::UserRole).toString();
    }
    m_pluginList->clear();
    win::PluginManager& manager = win::sharedPluginManager();
    // Lazy-load enabled plugins of this kind so the loaded state shown in
    // the page reflects the real hosts (WCX/WFX load on first access).
    (void)manager.ensurePluginsLoaded(kind);
    for (const win::PluginEntry& entry : manager.configuredPlugins(kind, true))
    {
        QString description = m_pluginDescriptions.value(entry.dllPath);
        if (description.isEmpty())
        {
            description = win::pluginDescription(entry.dllPath);
        }
        QString text = QStringLiteral("%1 (%2)").arg(entry.name, win::pluginKindName(entry.kind));
        if (!description.isEmpty())
        {
            text += QStringLiteral(" — ") + description;
        }
        text += entry.enabled ? tr(" — enabled") : tr(" — disabled");
        if (entry.loaded)
        {
            text += tr(" (loaded)");
        }
        if (!entry.error.isEmpty())
        {
            text += QStringLiteral(" — ") + entry.error;
        }
        auto* item = new QListWidgetItem(text, m_pluginList);
        item->setData(Qt::UserRole, entry.dllPath);
        item->setData(Qt::UserRole + 1, static_cast<int>(entry.kind));
        item->setData(Qt::UserRole + 2, entry.enabled);
        if (!previousPath.isEmpty() && samePluginPath(entry.dllPath, previousPath))
        {
            m_pluginList->setCurrentItem(item);
        }
    }
    updatePluginInfo();
}

void SettingsDialog::updatePluginInfo()
{
    if (m_pluginList == nullptr || m_pluginInfoLabel == nullptr)
    {
        return;
    }
    const QListWidgetItem* item = m_pluginList->currentItem();
    const bool hasSelection = item != nullptr;
    m_removePluginButton->setEnabled(hasSelection);
    m_togglePluginButton->setEnabled(hasSelection);
    if (!hasSelection)
    {
        m_pluginInfoLabel->setText(tr("No plugin selected."));
        m_togglePluginButton->setText(tr("Enable/Disable"));
        return;
    }
    const QString dllPath = item->data(Qt::UserRole).toString();
    const auto kind = pluginKindOf(item);
    const bool enabled = item->data(Qt::UserRole + 2).toBool();
    m_togglePluginButton->setText(enabled ? tr("Disable") : tr("Enable"));
    QString description = m_pluginDescriptions.value(dllPath);
    if (description.isEmpty())
    {
        description = win::pluginDescription(dllPath);
    }
    const win::PluginProbeResult probe = win::probePlugin(dllPath, kind);
    const bool loaded = win::sharedPluginManager().isLoaded(kind, dllPath);
    QStringList lines;
    if (!description.isEmpty())
    {
        lines.append(tr("Description: %1").arg(description));
    }
    lines.append(tr("Path: %1").arg(QDir::toNativeSeparators(dllPath)));
    lines.append(tr("Type: %1").arg(win::pluginKindName(kind)));
    lines.append(enabled ? tr("State: enabled") : tr("State: disabled"));
    lines.append(loaded ? tr("Loaded: yes") : tr("Loaded: no"));
    if (probe.pe.isPe)
    {
        lines.append(tr("Machine: %1%2")
                         .arg(probe.pe.machineName,
                              probe.pe.is64Bit ? tr(" (64-bit)") : tr(" (32-bit)")));
    }
    if (!probe.pe.error.isEmpty())
    {
        lines.append(tr("PE: %1").arg(probe.pe.error));
    }
    if (!probe.error.isEmpty())
    {
        lines.append(tr("Probe: %1").arg(probe.error));
    }
    else if (!probe.missingExports.isEmpty())
    {
        lines.append(tr("Missing exports: %1").arg(probe.missingExports.join(QStringLiteral(", "))));
    }
    else if (probe.hasRequiredExports)
    {
        lines.append(tr("Required exports: present"));
    }
    m_pluginInfoLabel->setText(lines.join(u'\n'));
}

void SettingsDialog::showPluginInList(int pluginKind, const QString& dllPath)
{
    if (m_pluginKindCombo != nullptr)
    {
        for (int index = 0; index < m_pluginKindCombo->count(); ++index)
        {
            if (m_pluginKindCombo->itemData(index).toInt() == pluginKind)
            {
                if (m_pluginKindCombo->currentIndex() != index)
                {
                    const QSignalBlocker blocker(m_pluginKindCombo);
                    m_pluginKindCombo->setCurrentIndex(index);
                }
                break;
            }
        }
    }
    refreshPluginList();
    if (m_pluginList == nullptr)
    {
        return;
    }
    for (int row = 0; row < m_pluginList->count(); ++row)
    {
        if (samePluginPath(m_pluginList->item(row)->data(Qt::UserRole).toString(), dllPath))
        {
            m_pluginList->setCurrentRow(row);
            break;
        }
    }
}

void SettingsDialog::addPluginFromFile()
{
    if (m_pluginKindCombo == nullptr)
    {
        return;
    }
    const auto pageKind = static_cast<win::PluginKind>(m_pluginKindCombo->currentData().toInt());
    QString typePatterns = QStringLiteral("*.dll");
    switch (pageKind)
    {
    case win::PluginKind::Wdx:
        typePatterns = QStringLiteral("*.wdx *.wdx64 *.dll");
        break;
    case win::PluginKind::Wlx:
        typePatterns = QStringLiteral("*.wlx *.wlx64 *.dll");
        break;
    case win::PluginKind::Wcx:
        typePatterns = QStringLiteral("*.wcx *.wcx64 *.dll");
        break;
    case win::PluginKind::Wfx:
        typePatterns = QStringLiteral("*.wfx *.wfx64 *.dll");
        break;
    }
    const QString filter =
        tr("Total Commander plugins (*.wlx *.wlx64 *.wdx *.wdx64 *.wcx *.wcx64 *.wfx *.wfx64 *.dll);;"
           "%1 plugins (%2);;pluginst.inf (pluginst.inf);;All files (*.*)")
            .arg(win::pluginKindName(pageKind), typePatterns);
    const QString path = QFileDialog::getOpenFileName(this, tr("Add plugin"), QString{}, filter);
    if (path.isEmpty())
    {
        return;
    }

    const QFileInfo info(path);
    if (info.fileName().compare(QStringLiteral("pluginst.inf"), Qt::CaseInsensitive) == 0
        || info.suffix().compare(QStringLiteral("inf"), Qt::CaseInsensitive) == 0)
    {
        installPluginFromPluginstInf(path);
        return;
    }

    // Reject a DLL built for another architecture before writing anything
    // to settings; when an x64/x86 sibling next to it fits this process,
    // offer that sibling instead.
    QString hostError;
    const QString usablePath = win::pluginFileForHost(path, &hostError);
    if (usablePath.isEmpty())
    {
        QMessageBox::warning(
            this, tr("Add plugin"),
            tr("This plugin cannot be loaded into this process:\n%1\n\n%2")
                .arg(QDir::toNativeSeparators(path),
                     hostError.isEmpty() ? tr("No compatible build was found.") : hostError));
        return;
    }
    QString effectivePath = usablePath;
    if (!samePluginPath(usablePath, path))
    {
        const auto answer = QMessageBox::question(
            this, tr("Add plugin"),
            tr("'%1' cannot be loaded into this process:\n%2\n\nUse the compatible version next to it "
               "instead?\n%3")
                .arg(info.fileName(), hostError, QDir::toNativeSeparators(usablePath)),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (answer != QMessageBox::Yes)
        {
            return;
        }
    }
    const QFileInfo effectiveInfo(effectivePath);

    std::optional<win::PluginKind> detected = win::detectPluginKindFromExports(effectivePath);
    if (!detected)
    {
        detected = pluginKindFromExtension(effectivePath);
    }
    if (!detected)
    {
        QMessageBox::warning(
            this, tr("Add plugin"),
            tr("Could not determine the plugin type of:\n%1\n\nThe file is not a recognised Total Commander "
               "plugin DLL (.wlx, .wdx, .wcx, .wfx or .dll) and no pluginst.inf manifest describes it.")
                .arg(QDir::toNativeSeparators(effectivePath)));
        return;
    }

    const win::PluginKind kind = *detected;
    if (kind != pageKind)
    {
        const auto answer = QMessageBox::question(
            this, tr("Plugin type"),
            tr("'%1' looks like a %2 plugin, not a %3 plugin.\nAdd it as a %2 plugin?")
                .arg(effectiveInfo.fileName(), win::pluginKindName(kind), win::pluginKindName(pageKind)),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (answer != QMessageBox::Yes)
        {
            return;
        }
    }

    win::PluginManager& manager = win::sharedPluginManager();
    manager.addPluginPath(kind, effectivePath, true);
    QString error;
    if (!manager.setPluginEnabledAndApply(kind, effectivePath, true, &error))
    {
        QMessageBox::warning(this, tr("Plugins"),
                             tr("Plugin added but could not be loaded:\n%1").arg(error));
    }
    const QString description = win::pluginDescription(effectivePath);
    if (!description.isEmpty())
    {
        m_pluginDescriptions.insert(effectivePath, description);
    }
    showPluginInList(static_cast<int>(kind), effectivePath);
}

void SettingsDialog::installPluginFromFolder()
{
    const QString directory = QFileDialog::getExistingDirectory(this, tr("Install plugin from folder"), QString{});
    if (directory.isEmpty())
    {
        return;
    }
    installPluginFromPluginstInf(directory);
}

void SettingsDialog::installPluginFromPluginstInf(const QString& path)
{
    const auto inf = win::readPluginstInf(path);
    if (!inf.has_value())
    {
        QMessageBox::warning(this, tr("Install plugin"),
                             tr("Cannot read pluginst.inf:\n%1").arg(inf.error()));
        return;
    }

    const QFileInfo manifestInfo(path);
    const QString directory = manifestInfo.isDir() ? manifestInfo.absoluteFilePath() : manifestInfo.absolutePath();
    const QDir dir(directory);

    QString dllPath;
    const bool manifestNamesFile = !inf->file.trimmed().isEmpty() || !inf->file64.trimmed().isEmpty()
                                   || !inf->file32.trimmed().isEmpty();
    if (manifestNamesFile)
    {
        // Choose the DLL for this process bitness: file64= wins on x64;
        // an x86 file=/file32= falls back to an x64 sibling next to it.
        QString selectionError;
        const auto chosen = win::chosenPluginFile(*inf, directory, &selectionError);
        if (!chosen.has_value())
        {
            QMessageBox::warning(
                this, tr("Install plugin"),
                selectionError.isEmpty()
                    ? tr("pluginst.inf names no plugin file and no 64-bit plugin DLL was found in:\n%1")
                          .arg(QDir::toNativeSeparators(directory))
                    : tr("Cannot install the plugin from:\n%1\n\n%2")
                          .arg(QDir::toNativeSeparators(directory), selectionError));
            return;
        }
        dllPath = *chosen;
    }
    else
    {
        // No file= listed: scan the folder but only accept a DLL whose PE
        // bitness matches this process (skips x86-only plugins).
        const QFileInfoList entries = dir.entryInfoList(QDir::Files, QDir::Name | QDir::IgnoreCase);
        QString firstCandidate;
        QString firstCandidateError;
        for (const QFileInfo& entry : entries)
        {
            const QString suffix = entry.suffix().toLower();
            if (suffix == QStringLiteral("wlx") || suffix == QStringLiteral("wlx64") || suffix == QStringLiteral("wdx")
                || suffix == QStringLiteral("wdx64") || suffix == QStringLiteral("wcx")
                || suffix == QStringLiteral("wcx64") || suffix == QStringLiteral("wfx")
                || suffix == QStringLiteral("wfx64") || suffix == QStringLiteral("dll")
                || suffix == QStringLiteral("dll64"))
            {
                if (firstCandidate.isEmpty())
                {
                    firstCandidate = entry.absoluteFilePath();
                    (void)win::checkPluginBitness(firstCandidate, &firstCandidateError);
                }
                if (win::checkPluginBitness(entry.absoluteFilePath(), nullptr))
                {
                    dllPath = entry.absoluteFilePath();
                    break;
                }
            }
        }
        if (dllPath.isEmpty())
        {
            if (!firstCandidate.isEmpty())
            {
                QMessageBox::warning(
                    this, tr("Install plugin"),
                    tr("No plugin DLL in:\n%1 can be loaded into this process:\n%2")
                        .arg(QDir::toNativeSeparators(directory),
                             firstCandidateError.isEmpty() ? firstCandidate : firstCandidateError));
            }
            else
            {
                QMessageBox::warning(
                    this, tr("Install plugin"),
                    tr("pluginst.inf does not name a plugin file and no plugin DLL was found in:\n%1")
                        .arg(QDir::toNativeSeparators(directory)));
            }
            return;
        }
    }

    std::optional<win::PluginKind> kind = pluginKindFromManifestType(inf->type);
    if (!kind)
    {
        kind = win::detectPluginKindFromExports(dllPath);
    }
    if (!kind)
    {
        kind = pluginKindFromExtension(dllPath);
    }
    if (!kind)
    {
        QMessageBox::warning(
            this, tr("Install plugin"),
            tr("Cannot determine the plugin type of '%1' (pluginst.inf type='%2').")
                .arg(QDir::toNativeSeparators(dllPath), inf->type));
        return;
    }

    win::PluginManager& manager = win::sharedPluginManager();
    manager.addPluginPath(*kind, dllPath, true);
    QString error;
    const bool loaded = manager.setPluginEnabledAndApply(*kind, dllPath, true, &error);
    if (!inf->description.isEmpty())
    {
        m_pluginDescriptions.insert(dllPath, inf->description);
    }
    if (!loaded)
    {
        QMessageBox::warning(this, tr("Plugins"),
                             tr("Plugin installed but could not be loaded:\n%1").arg(error));
    }
    showPluginInList(static_cast<int>(*kind), dllPath);
}

void SettingsDialog::removeSelectedPlugin()
{
    const QListWidgetItem* item = m_pluginList != nullptr ? m_pluginList->currentItem() : nullptr;
    if (item == nullptr)
    {
        return;
    }
    const QString dllPath = item->data(Qt::UserRole).toString();
    if (QMessageBox::question(this, tr("Remove plugin"),
                              tr("Remove plugin from the list?\n%1").arg(QDir::toNativeSeparators(dllPath)))
        != QMessageBox::Yes)
    {
        return;
    }
    win::sharedPluginManager().removePluginPath(pluginKindOf(item), dllPath);
    m_pluginDescriptions.remove(dllPath);
    refreshPluginList();
}

void SettingsDialog::toggleSelectedPlugin()
{
    const QListWidgetItem* item = m_pluginList != nullptr ? m_pluginList->currentItem() : nullptr;
    if (item == nullptr)
    {
        return;
    }
    const QString dllPath = item->data(Qt::UserRole).toString();
    const bool enable = !item->data(Qt::UserRole + 2).toBool();
    QString error;
    if (!win::sharedPluginManager().setPluginEnabledAndApply(pluginKindOf(item), dllPath, enable, &error))
    {
        QMessageBox::warning(this, tr("Plugins"), error);
    }
    refreshPluginList();
}

void SettingsDialog::recordPreview(const QString& key, const QVariant& before, const QVariant& after)
{
    if (before == after)
    {
        return;
    }
    auto it = m_previewSnapshot.find(key);
    if (it == m_previewSnapshot.end() || it->written != before)
    {
        // Another window may have changed this key since our last edit.
        m_previewSnapshot.insert(key, PreviewChange{before, after});
    }
    else if (it->original == after)
    {
        m_previewSnapshot.erase(it);
    }
    else
    {
        it->written = after;
    }
}

static bool isAppearancePreviewKey(const QString& key)
{
    return key.startsWith(QStringLiteral("appearance/")) || key.startsWith(QStringLiteral("view/fontZoom"))
        || key == QStringLiteral("view/synchronizeZoom") || key == QStringLiteral("view/iconSizePx");
}

// Places, the viewer and the system monitor bar observe Settings::changed
// for both edits and rollback.
static bool isDirectPreviewKey(const QString& key)
{
    return key == QStringLiteral("places/density") || key == QStringLiteral("places/indentation")
        || key == QStringLiteral("view/placesFontZoom") || key == QStringLiteral("viewer/marginsPx")
        || key == QStringLiteral("viewer/shrinkToFit") || key.startsWith(QStringLiteral("monitor/"));
}

void SettingsDialog::previewSetValue(const QString& key, const QVariant& value)
{
    if (!m_previewEnabled || m_configImported)
    {
        return;
    }
    Settings& settings = Settings::instance();
    const QVariant before = settings.value(key);
    if (before == value)
    {
        return;
    }
    recordPreview(key, before, value);
    if (value.isValid())
    {
        settings.setValue(key, value);
    }
    else
    {
        settings.remove(key);
    }
    if (isDirectPreviewKey(key))
    {
        return;
    }
    if (key.startsWith(QStringLiteral("appearance/")))
    {
        ThemeManager::applyFromSettings();
    }
    if (isAppearancePreviewKey(key))
    {
        emit appearancePreview();
        return;
    }
    emit settingsApplied();
}

void SettingsDialog::restorePreviewSnapshot(bool notifyUi)
{
    if (!m_previewEnabled || m_configImported)
    {
        return;
    }
    m_previewEnabled = false;
    Settings& settings = Settings::instance();
    bool appearanceRestored = false;
    bool otherRestored = false;
    bool directRestored = false;
    for (auto it = m_previewSnapshot.cbegin(); it != m_previewSnapshot.cend(); ++it)
    {
        if (settings.value(it.key()) != it->written)
        {
            continue;
        }
        if (isDirectPreviewKey(it.key()))
        {
            directRestored = true;
        }
        else if (isAppearancePreviewKey(it.key()))
        {
            appearanceRestored = true;
        }
        else
        {
            otherRestored = true;
        }
        if (it->original.isValid())
        {
            settings.setValue(it.key(), it->original);
        }
        else
        {
            settings.remove(it.key());
        }
    }
    if (!notifyUi)
    {
        if (appearanceRestored || otherRestored || directRestored)
        {
            settings.sync();
        }
        return;
    }
    if (appearanceRestored)
    {
        ThemeManager::applyFromSettings();
        emit appearancePreview();
    }
    if (otherRestored)
    {
        emit settingsApplied();
    }
    if (m_toolbarsPreviewed)
    {
        emit toolbarsPreview(m_snapshotToolbars);
    }
}

void SettingsDialog::emitToolbarsPreview()
{
    if (m_previewEnabled && !m_configImported && m_toolbarConfigValid)
    {
        m_toolbarsPreviewed = true;
        emit toolbarsPreview(m_toolbars);
    }
}

QString SettingsDialog::monitorOrderText() const
{
    QStringList ids;
    if (m_monitorOrderList != nullptr)
    {
        for (int row = 0; row < m_monitorOrderList->count(); ++row)
        {
            ids.append(m_monitorOrderList->item(row)->data(Qt::UserRole).toString());
        }
    }
    return ids.join(u',');
}

void SettingsDialog::updateMonitorOrderButtons()
{
    const int row = m_monitorOrderList != nullptr ? m_monitorOrderList->currentRow() : -1;
    const int count = m_monitorOrderList != nullptr ? m_monitorOrderList->count() : 0;
    if (m_monitorMoveUpButton != nullptr)
    {
        m_monitorMoveUpButton->setEnabled(row > 0);
    }
    if (m_monitorMoveDownButton != nullptr)
    {
        m_monitorMoveDownButton->setEnabled(row >= 0 && row + 1 < count);
    }
}

void SettingsDialog::refreshMonitorOrderList(const QStringList& order)
{
    if (m_monitorOrderList == nullptr)
    {
        return;
    }
    QStringList existing;
    for (int row = 0; row < m_monitorOrderList->count(); ++row)
    {
        existing.append(m_monitorOrderList->item(row)->data(Qt::UserRole).toString());
    }
    if (existing == order)
    {
        updateMonitorOrderButtons();
        return;
    }
    const QSignalBlocker blocker(m_monitorOrderList);
    const QListWidgetItem* current = m_monitorOrderList->currentItem();
    const QString currentId = current != nullptr ? current->data(Qt::UserRole).toString() : QString();
    m_monitorOrderList->clear();
    int selectedRow = 0;
    for (const QString& id : order)
    {
        auto* item = new QListWidgetItem(monitorMetricLabel(id), m_monitorOrderList);
        item->setData(Qt::UserRole, id);
        if (id == currentId)
        {
            selectedRow = m_monitorOrderList->count() - 1;
        }
    }
    if (m_monitorOrderList->count() > 0)
    {
        m_monitorOrderList->setCurrentRow(selectedRow);
    }
    updateMonitorOrderButtons();
}

void SettingsDialog::moveSelectedMonitorMetric(int direction)
{
    if (m_monitorOrderList == nullptr)
    {
        return;
    }
    const int row = m_monitorOrderList->currentRow();
    const int target = row + direction;
    if (row < 0 || row >= m_monitorOrderList->count() || target < 0 || target >= m_monitorOrderList->count())
    {
        return;
    }
    QListWidgetItem* item = m_monitorOrderList->takeItem(row);
    if (item == nullptr)
    {
        return;
    }
    m_monitorOrderList->insertItem(target, item);
    m_monitorOrderList->setCurrentRow(target);
    updateMonitorOrderButtons();
    previewSetValue(QStringLiteral("monitor/order"), monitorOrderText());
}

void SettingsDialog::refreshCustomPlacesList()
{
    const int currentRow = m_customPlacesList->currentRow();
    m_customPlacesList->clear();
    for (const auto& [name, path] : m_customPlaces)
    {
        m_customPlacesList->addItem(name.isEmpty() ? path : QStringLiteral("%1  —  %2").arg(name, path));
    }
    if (!m_customPlaces.isEmpty())
    {
        m_customPlacesList->setCurrentRow(qBound(0, currentRow, m_customPlaces.size() - 1));
    }
}

void SettingsDialog::saveCustomPlacesNow()
{
    QJsonArray array;
    for (const auto& [name, path] : m_customPlaces)
    {
        QJsonObject object;
        object.insert(QStringLiteral("name"), name);
        object.insert(QStringLiteral("path"), path);
        array.append(object);
    }
    previewSetValue(
        QStringLiteral("places/customPlaces"),
        QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

bool SettingsDialog::editCustomPlaceDialog(QString& name, QString& path)
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Place"));
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* nameEdit = new QLineEdit(name, &dialog);
    nameEdit->setPlaceholderText(tr("Blank = folder/file name"));
    auto* pathEdit = new QLineEdit(path, &dialog);
    auto* browseButton = new QPushButton(tr("Browse..."), &dialog);
    auto* pathRow = new QHBoxLayout();
    pathRow->addWidget(pathEdit, 1);
    pathRow->addWidget(browseButton);
    connect(browseButton, &QPushButton::clicked, &dialog, [this, pathEdit] {
        const QString selected = QFileDialog::getExistingDirectory(
            this, tr("Select Folder"), QFileInfo(pathEdit->text()).absolutePath());
        if (!selected.isEmpty())
        {
            pathEdit->setText(QDir::toNativeSeparators(selected));
        }
    });

    auto* form = new QFormLayout(&dialog);
    form->addRow(tr("Name:"), nameEdit);
    form->addRow(tr("Path:"), pathRow);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [pathEdit, &dialog] {
        if (pathEdit->text().trimmed().isEmpty())
        {
            QMessageBox::warning(&dialog, tr("Place"), tr("A path is required."));
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted)
    {
        return false;
    }
    name = nameEdit->text().trimmed();
    path = QDir::cleanPath(pathEdit->text().trimmed());
    return true;
}

void SettingsDialog::commitToolbarSettings()
{
    if (m_loadingSettingsToolbar)
    {
        return;
    }
    const int index = m_currentSettingsToolbar;
    if (index < 0 || index >= m_toolbars.size())
    {
        return;
    }
    ToolbarDef& def = m_toolbars[index];
    const QString position = m_toolbarPositionCombo->currentData().toString();
    if (!position.isEmpty())
    {
        def.position = position;
    }
    def.iconSize = m_toolbarIconSizeCombo->currentData().toInt();
    def.buttonSize = m_toolbarButtonSizeCombo->currentData().toInt();
    def.textMode = m_toolbarTextModeCombo->currentData().toInt();
    def.visible = m_toolbarVisibleCheck->isChecked();
    def.breakBefore = m_toolbarBreakBeforeCheck->isChecked();
    def.flat = m_toolbarFlatCheck->isChecked();
    def.reportErrors = m_toolbarReportErrorsCheck->isChecked();
    def.movable = m_toolbarMovableCheck->isChecked();
    def.floatable = m_toolbarFloatableCheck->isChecked();
    emitToolbarsPreview();
}

void SettingsDialog::loadToolbarSettingsForCurrent()
{
    m_loadingSettingsToolbar = true;
    const int index = m_currentSettingsToolbar;
    const bool hasToolbar = index >= 0 && index < m_toolbars.size();
    const bool dynamicDrives = hasToolbar && m_toolbars.at(index).dynamicDrives;
    m_toolbarPositionCombo->setEnabled(hasToolbar);
    m_toolbarIconSizeCombo->setEnabled(hasToolbar);
    m_toolbarButtonSizeCombo->setEnabled(hasToolbar);
    m_toolbarTextModeCombo->setEnabled(hasToolbar);
    m_toolbarVisibleCheck->setEnabled(hasToolbar);
    m_toolbarBreakBeforeCheck->setEnabled(hasToolbar);
    m_toolbarFlatCheck->setEnabled(hasToolbar);
    m_toolbarReportErrorsCheck->setEnabled(hasToolbar);
    m_toolbarMovableCheck->setEnabled(hasToolbar);
    m_toolbarFloatableCheck->setEnabled(hasToolbar);
    m_deleteToolbarButton->setEnabled(hasToolbar);
    m_renameToolbarButton->setEnabled(hasToolbar);
    // A duplicate of the drive bar would be a second drive generator.
    m_duplicateToolbarButton->setEnabled(hasToolbar && !dynamicDrives);
    if (hasToolbar)
    {
        const ToolbarDef& def = m_toolbars.at(index);
        setComboBoxData(m_toolbarPositionCombo, def.position);
        setComboBoxData(m_toolbarIconSizeCombo, def.iconSize);
        setComboBoxData(m_toolbarButtonSizeCombo, def.buttonSize);
        setComboBoxData(m_toolbarTextModeCombo, def.textMode);
        m_toolbarVisibleCheck->setChecked(def.visible);
        m_toolbarBreakBeforeCheck->setChecked(def.breakBefore);
        m_toolbarFlatCheck->setChecked(def.flat);
        m_toolbarReportErrorsCheck->setChecked(def.reportErrors);
        m_toolbarMovableCheck->setChecked(def.movable);
        m_toolbarFloatableCheck->setChecked(def.floatable);
    }
    m_loadingSettingsToolbar = false;
    refreshSettingsButtonList();
}

void SettingsDialog::refreshSettingsToolbarList()
{
    m_loadingSettingsToolbar = true;
    m_settingsToolbarList->clear();
    for (const ToolbarDef& def : m_toolbars)
    {
        m_settingsToolbarList->addItem(def.name.isEmpty() ? tr("(unnamed)") : def.name);
    }
    const int row = m_toolbars.isEmpty() ? -1 : qBound(0, m_currentSettingsToolbar, m_toolbars.size() - 1);
    m_settingsToolbarList->setCurrentRow(row);
    m_currentSettingsToolbar = row;
    m_loadingSettingsToolbar = false;
    loadToolbarSettingsForCurrent();
}

void SettingsDialog::refreshSettingsButtonList()
{
    m_settingsButtonList->clear();
    const int index = m_currentSettingsToolbar;
    const bool hasToolbar = index >= 0 && index < m_toolbars.size();
    const bool dynamicDrives = hasToolbar && m_toolbars.at(index).dynamicDrives;
    // The drive bar generates its buttons from the mounted drives: there
    // is nothing to edit here, only the toolbar-level settings apply.
    if (hasToolbar && !dynamicDrives)
    {
        const QList<ToolbarButtonDef>& buttons = m_toolbars.at(index).buttons;
        for (int buttonIndex = 0; buttonIndex < buttons.size(); ++buttonIndex)
        {
            const ToolbarButtonDef& def = buttons.at(buttonIndex);
            if (!settingsButtonMatches(def, m_settingsButtonFilter->text().trimmed())) continue;
            auto* item = new QListWidgetItem(settingsButtonText(def), m_settingsButtonList);
            item->setSizeHint(QSize(0, 48)); // ~2x default row height for easier editing
            item->setData(Qt::UserRole, buttonIndex);
            QIcon icon;
            if (!def.iconPath.isEmpty())
            {
                icon = win::loadLibraryIcon(iconPackResolvedPath(def.iconPath), def.iconIndex, 32);
            }
            if (icon.isNull() && def.type == ToolbarButtonType::Action)
            {
                icon = actionIcons::resolvedActionIcon(def.id);
            }
            if (!icon.isNull())
            {
                item->setIcon(icon);
            }
        }
    }
    emitToolbarsPreview();
    const bool canEditButtons = hasToolbar && !dynamicDrives;
    const bool filtered = !m_settingsButtonFilter->text().trimmed().isEmpty();
    m_settingsButtonList->setDragDropMode(canEditButtons && !filtered ? QAbstractItemView::InternalMove
                                                                     : QAbstractItemView::NoDragDrop);
    m_addActionButton->setEnabled(canEditButtons);
    m_addProgramButton->setEnabled(canEditButtons);
    m_addScriptButton->setEnabled(canEditButtons);
    m_addSeparatorButton->setEnabled(canEditButtons);
    m_addSubmenuButton->setEnabled(canEditButtons);
    m_searchReplaceButton->setEnabled(canEditButtons);
    m_applyIconPackButton->setEnabled(canEditButtons);
    m_clearToolbarIconsButton->setEnabled(canEditButtons);
    updateIconPackTargetLabel();
    updateSettingsButtonActions();
}

void SettingsDialog::updateIconPackTargetLabel()
{
    if (m_iconPackTargetLabel == nullptr)
    {
        return;
    }
    const int index = m_currentSettingsToolbar;
    const bool hasToolbar = index >= 0 && index < m_toolbars.size();
    if (!hasToolbar)
    {
        m_iconPackTargetLabel->setText(tr("Target toolbar: none (select a toolbar to apply)"));
        return;
    }
    const ToolbarDef& def = m_toolbars.at(index);
    const QString name = def.name.trimmed().isEmpty() ? tr("(unnamed)") : def.name;
    if (def.dynamicDrives)
    {
        m_iconPackTargetLabel->setText(
            tr("Target toolbar: %1 (drive bar - icon pack cannot be applied)").arg(name));
        return;
    }
    m_iconPackTargetLabel->setText(tr("Target toolbar: %1").arg(name));
}

void SettingsDialog::refreshIconPackPreview()
{
    if (m_iconPackCountLabel == nullptr || m_iconPackEdit == nullptr)
    {
        return;
    }
    constexpr int kMaxIconPackPreviewIcons = 64;
    const QString path = iconPackResolvedPath(m_iconPackEdit->text());
    const int count = path.isEmpty() ? 0 : win::iconLibraryCount(path);
    m_iconPackCountLabel->setText(count > 0 ? tr("%n icon(s)", nullptr, count) : tr("No icons"));
    if (m_iconPackGallery == nullptr)
    {
        return;
    }
    m_iconPackGallery->clear();
    if (count <= 0)
    {
        return;
    }
    const int previewCount = qMin(count, kMaxIconPackPreviewIcons);
    const QList<QIcon> icons = win::loadLibraryPreviewIcons(path, previewCount, 32);
    for (int i = 0; i < icons.size() && i < previewCount; ++i)
    {
        if (icons.at(i).isNull())
        {
            continue;
        }
        auto* item = new QListWidgetItem(m_iconPackGallery);
        item->setIcon(icons.at(i));
        item->setTextAlignment(Qt::AlignCenter);
        item->setToolTip(tr("Icon %1").arg(i));
        item->setSizeHint(QSize(40, 40));
    }
}

void SettingsDialog::updateSettingsButtonActions()
{
    const int index = m_currentSettingsToolbar;
    const bool hasToolbar = index >= 0 && index < m_toolbars.size();
    const bool dynamicDrives = hasToolbar && m_toolbars.at(index).dynamicDrives;
    const int row = selectedSettingsButtonIndex();
    const int count = (hasToolbar && !dynamicDrives) ? m_toolbars.at(index).buttons.size() : 0;
    const bool hasSelection = row >= 0 && row < count;
    const bool canEditIcon =
        hasSelection && m_toolbars.at(index).buttons.at(row).type != ToolbarButtonType::Separator;
    m_editSettingsButton->setEnabled(hasSelection);
    m_deleteSettingsButton->setEnabled(hasSelection);
    m_duplicateSettingsButton->setEnabled(hasSelection);
    const bool canReorder = m_settingsButtonFilter->text().trimmed().isEmpty();
    m_moveSettingsUpButton->setEnabled(hasSelection && canReorder && row > 0);
    m_moveSettingsDownButton->setEnabled(hasSelection && canReorder && row + 1 < count);
    m_pickSettingsIconButton->setEnabled(canEditIcon);
    m_clearSettingsIconButton->setEnabled(
        canEditIcon && !m_toolbars.at(index).buttons.at(row).iconPath.isEmpty());
}

int SettingsDialog::selectedSettingsButtonIndex() const
{
    const QListWidgetItem* item = m_settingsButtonList != nullptr ? m_settingsButtonList->currentItem() : nullptr;
    return item != nullptr ? item->data(Qt::UserRole).toInt() : -1;
}

QString SettingsDialog::uniqueSettingsToolbarName(const QString& wanted) const
{
    const QString base = wanted.trimmed().isEmpty() ? tr("New Toolbar") : wanted.trimmed();
    QString candidate = base;
    int suffix = 2;
    while (true)
    {
        bool taken = false;
        for (const ToolbarDef& def : m_toolbars)
        {
            if (def.name.compare(candidate, Qt::CaseInsensitive) == 0)
            {
                taken = true;
                break;
            }
        }
        if (!taken)
        {
            return candidate;
        }
        candidate = QStringLiteral("%1 (%2)").arg(base).arg(suffix++);
    }
}

void SettingsDialog::insertSettingsButton(const ToolbarButtonDef& def)
{
    const int index = m_currentSettingsToolbar;
    if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives)
    {
        return;
    }
    commitToolbarSettings();
    ToolbarDef& toolbar = m_toolbars[index];
    const int row = selectedSettingsButtonIndex();
    const int insertAt = row >= 0 && row < toolbar.buttons.size() ? row + 1 : toolbar.buttons.size();
    ToolbarButtonDef inserted = def;
    settingsEnsureUids(inserted);
    toolbar.buttons.insert(insertAt, inserted);
    refreshSettingsButtonList();
    for (int visibleRow = 0; visibleRow < m_settingsButtonList->count(); ++visibleRow)
        if (m_settingsButtonList->item(visibleRow)->data(Qt::UserRole).toInt() == insertAt) m_settingsButtonList->setCurrentRow(visibleRow);
}

void SettingsDialog::editSelectedSettingsButton()
{
    const int index = m_currentSettingsToolbar;
    if (index < 0 || index >= m_toolbars.size())
    {
        return;
    }
    const int row = selectedSettingsButtonIndex();
    ToolbarDef& toolbar = m_toolbars[index];
    if (row < 0 || row >= toolbar.buttons.size())
    {
        return;
    }
    const QString uid = toolbar.buttons.at(row).uid;
    ToolbarButtonDef def = toolbar.buttons.at(row);
    QPointer<SettingsDialog> self(this);
    bool changed = false;
    switch (def.type)
    {
    case ToolbarButtonType::Action: {
        const QStringList ids = m_toolbarActionIds.isEmpty() ? defaultToolbarActionIds() : m_toolbarActionIds;
        changed = ToolbarEditorDialog::editActionButton(this, def, ids, m_toolbarActionCategories);
        break;
    }
    case ToolbarButtonType::Program:
        changed = ToolbarEditorDialog::editProgramButton(this, def, m_contextProvider);
        break;
    case ToolbarButtonType::Script:
        changed = ToolbarEditorDialog::editScriptButton(this, def, m_contextProvider);
        break;
    case ToolbarButtonType::Submenu:
        changed = ToolbarEditorDialog::editSubmenuButton(
            this, def, m_toolbarActionIds.isEmpty() ? defaultToolbarActionIds() : m_toolbarActionIds,
            m_toolbarActionCategories, m_contextProvider);
        break;
    case ToolbarButtonType::Separator:
        changed = ToolbarEditorDialog::editSeparatorButton(this, def);
        break;
    }
    if (!self)
    {
        return;
    }
    if (changed)
    {
        for (ToolbarButtonDef& candidate : m_toolbars[index].buttons)
        {
            if (candidate.uid == uid)
            {
                candidate = def;
                break;
            }
        }
    }
    refreshSettingsButtonList();
    for (int visibleRow = 0; visibleRow < m_settingsButtonList->count(); ++visibleRow)
        if (m_settingsButtonList->item(visibleRow)->data(Qt::UserRole).toInt() == row) m_settingsButtonList->setCurrentRow(visibleRow);
}

void SettingsDialog::deleteSelectedSettingsButton()
{
    const int index = m_currentSettingsToolbar;
    if (index < 0 || index >= m_toolbars.size())
    {
        return;
    }
    const int row = selectedSettingsButtonIndex();
    ToolbarDef& toolbar = m_toolbars[index];
    if (row < 0 || row >= toolbar.buttons.size())
    {
        return;
    }
    toolbar.buttons.removeAt(row);
    refreshSettingsButtonList();
    if (!toolbar.buttons.isEmpty())
    {
        for (int visibleRow = 0; visibleRow < m_settingsButtonList->count(); ++visibleRow)
            if (m_settingsButtonList->item(visibleRow)->data(Qt::UserRole).toInt() == qMin(row, toolbar.buttons.size() - 1)) m_settingsButtonList->setCurrentRow(visibleRow);
    }
}

void SettingsDialog::duplicateSelectedSettingsButton()
{
    const int index = m_currentSettingsToolbar;
    if (index < 0 || index >= m_toolbars.size())
    {
        return;
    }
    const int row = selectedSettingsButtonIndex();
    ToolbarDef& toolbar = m_toolbars[index];
    if (row < 0 || row >= toolbar.buttons.size())
    {
        return;
    }
    ToolbarButtonDef copy = toolbar.buttons.at(row);
    settingsAssignFreshUids(copy);
    toolbar.buttons.insert(row + 1, copy);
    refreshSettingsButtonList();
    for (int visibleRow = 0; visibleRow < m_settingsButtonList->count(); ++visibleRow)
        if (m_settingsButtonList->item(visibleRow)->data(Qt::UserRole).toInt() == row + 1) m_settingsButtonList->setCurrentRow(visibleRow);
}

void SettingsDialog::reorderSettingsButtonsFromList(int destRow)
{
    if (!m_settingsButtonFilter->text().trimmed().isEmpty()) return;
    const int index = m_currentSettingsToolbar;
    if (index < 0 || index >= m_toolbars.size())
    {
        return;
    }
    ToolbarDef& toolbar = m_toolbars[index];
    QList<int> order;
    order.reserve(m_settingsButtonList->count());
    for (int row = 0; row < m_settingsButtonList->count(); ++row)
    {
        const QListWidgetItem* item = m_settingsButtonList->item(row);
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
    refreshSettingsButtonList();
    if (!toolbar.buttons.isEmpty())
    {
        m_settingsButtonList->setCurrentRow(qBound(0, destRow, toolbar.buttons.size() - 1));
    }
}

void SettingsDialog::moveSelectedSettingsButton(int direction)
{
    const int index = m_currentSettingsToolbar;
    if (index < 0 || index >= m_toolbars.size())
    {
        return;
    }
    const int row = selectedSettingsButtonIndex();
    ToolbarDef& toolbar = m_toolbars[index];
    const int target = row + direction;
    if (row < 0 || row >= toolbar.buttons.size() || target < 0 || target >= toolbar.buttons.size())
    {
        return;
    }
    toolbar.buttons.swapItemsAt(row, target);
    refreshSettingsButtonList();
    for (int visibleRow = 0; visibleRow < m_settingsButtonList->count(); ++visibleRow)
        if (m_settingsButtonList->item(visibleRow)->data(Qt::UserRole).toInt() == target) m_settingsButtonList->setCurrentRow(visibleRow);
}

void SettingsDialog::pickIconForSelectedSettingsButton()
{
    const int index = m_currentSettingsToolbar;
    if (index < 0 || index >= m_toolbars.size())
    {
        return;
    }
    const int row = selectedSettingsButtonIndex();
    ToolbarDef& toolbar = m_toolbars[index];
    if (row < 0 || row >= toolbar.buttons.size())
    {
        return;
    }
    ToolbarButtonDef& def = toolbar.buttons[row];
    if (def.type == ToolbarButtonType::Separator)
    {
        return;
    }
    IconPickerDialog picker(this);
    const QString targetPath = def.type == ToolbarButtonType::Script
                                   ? (def.scriptPath.isEmpty() ? def.command : def.scriptPath)
                                   : def.command;
    const QString initialPath = !def.iconPath.isEmpty() ? iconPackResolvedPath(def.iconPath)
                                                        : (!targetPath.isEmpty() ? targetPath : iconPackResolvedPath(m_iconPackEdit->text()));
    picker.setSelection(initialPath, def.iconIndex);
    if (picker.exec() == QDialog::Accepted)
    {
        def.iconPath = iconPackStoragePath(picker.iconPath());
        def.iconIndex = picker.iconIndex();
        refreshSettingsButtonList();
        for (int visibleRow = 0; visibleRow < m_settingsButtonList->count(); ++visibleRow)
            if (m_settingsButtonList->item(visibleRow)->data(Qt::UserRole).toInt() == row) m_settingsButtonList->setCurrentRow(visibleRow);
    }
}

void SettingsDialog::clearIconForSelectedSettingsButton()
{
    const int index = m_currentSettingsToolbar;
    if (index < 0 || index >= m_toolbars.size())
    {
        return;
    }
    const int row = selectedSettingsButtonIndex();
    ToolbarDef& toolbar = m_toolbars[index];
    if (row < 0 || row >= toolbar.buttons.size())
    {
        return;
    }
    toolbar.buttons[row].iconPath.clear();
    toolbar.buttons[row].iconIndex = 0;
    refreshSettingsButtonList();
    for (int visibleRow = 0; visibleRow < m_settingsButtonList->count(); ++visibleRow)
        if (m_settingsButtonList->item(visibleRow)->data(Qt::UserRole).toInt() == row) m_settingsButtonList->setCurrentRow(visibleRow);
}

namespace {

#ifdef Q_OS_WIN
constexpr Qt::CaseSensitivity kIconPackPathCase = Qt::CaseInsensitive;
#else
constexpr Qt::CaseSensitivity kIconPackPathCase = Qt::CaseSensitive;
#endif

QString normalizedIconPackBaseDirectory()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    if (appDir.isEmpty())
    {
        return {};
    }
    return QDir::cleanPath(QDir::fromNativeSeparators(appDir));
}

void applyIconPackRecursive(QList<ToolbarButtonDef>& buttons, const QString& packPath, int packCount, int& counter)
{
    for (ToolbarButtonDef& button : buttons)
    {
        if (button.type == ToolbarButtonType::Separator)
        {
            continue;
        }
        button.iconPath = packPath;
        button.iconIndex = counter % packCount;
        ++counter;
        if (button.type == ToolbarButtonType::Submenu)
        {
            applyIconPackRecursive(button.children, packPath, packCount, counter);
        }
    }
}

void clearIconOverridesRecursive(QList<ToolbarButtonDef>& buttons)
{
    for (ToolbarButtonDef& button : buttons)
    {
        button.iconPath.clear();
        button.iconIndex = 0;
        if (button.type == ToolbarButtonType::Submenu)
        {
            clearIconOverridesRecursive(button.children);
        }
    }
}

} // namespace

QString SettingsDialog::iconPackStoragePath(const QString& path)
{
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty())
    {
        return {};
    }
    if (trimmed.startsWith(QStringLiteral("builtin:"), Qt::CaseInsensitive))
    {
        return trimmed;
    }
    // Always resolve first so relative inputs are anchored to the executable
    // directory; only paths inside <exeDir>/icons become portable relative
    // paths, everything else is stored as an absolute clean path.
    const QString resolved = iconPackResolvedPath(trimmed);
    const QString base = normalizedIconPackBaseDirectory();
    if (base.isEmpty() || resolved.isEmpty())
    {
        return resolved;
    }
    const QString iconsDir = QDir::cleanPath(base + QStringLiteral("/icons"));
    const bool inIcons =
        resolved.compare(iconsDir, kIconPackPathCase) == 0
        || (resolved.size() > iconsDir.size() && resolved.startsWith(iconsDir, kIconPackPathCase)
            && resolved.at(iconsDir.size()) == u'/');
    if (!inIcons)
    {
        return resolved;
    }
    QString relative = resolved.mid(base.size());
    while (relative.startsWith(u'/'))
    {
        relative.remove(0, 1);
    }
    return relative;
}

QString SettingsDialog::iconPackResolvedPath(const QString& path)
{
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty())
    {
        return {};
    }
    if (trimmed.startsWith(QStringLiteral("builtin:"), Qt::CaseInsensitive))
    {
        return trimmed;
    }
    const QString native = QDir::fromNativeSeparators(trimmed);
    if (QFileInfo(native).isAbsolute())
    {
        return QDir::cleanPath(native);
    }
    const QString base = normalizedIconPackBaseDirectory();
    if (base.isEmpty())
    {
        return QDir::cleanPath(native);
    }
    return QDir::cleanPath(QDir(base).absoluteFilePath(native));
}

void SettingsDialog::applyIconPackToButtons(QList<ToolbarButtonDef>& buttons, const QString& packPath, int packCount)
{
    if (packPath.trimmed().isEmpty() || packCount <= 0)
    {
        return;
    }
    int counter = 0;
    applyIconPackRecursive(buttons, packPath, packCount, counter);
}

void SettingsDialog::clearIconOverridesInButtons(QList<ToolbarButtonDef>& buttons)
{
    clearIconOverridesRecursive(buttons);
}

void SettingsDialog::applyIconPackToSelectedToolbar()
{
    const QString resolvedPath = iconPackResolvedPath(m_iconPackEdit->text());
    const int packCount = resolvedPath.isEmpty() ? 0 : win::iconLibraryCount(resolvedPath);
    if (packCount <= 0)
    {
        QMessageBox::warning(this, tr("Icon Pack"),
                             tr("No icons found in:\n%1").arg(resolvedPath.isEmpty() ? tr("(no file selected)") : resolvedPath));
        return;
    }
    const int index = m_currentSettingsToolbar;
    if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives)
    {
        return;
    }
    const QString storagePath = iconPackStoragePath(m_iconPackEdit->text());
    applyIconPackToButtons(m_toolbars[index].buttons, storagePath, packCount);
    if (m_iconPackRefreshTimer != nullptr)
    {
        m_iconPackRefreshTimer->stop();
    }
    refreshIconPackPreview();
    refreshSettingsButtonList();
}

void SettingsDialog::clearIconsInSelectedToolbar()
{
    const int index = m_currentSettingsToolbar;
    if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives)
    {
        return;
    }
    clearIconOverridesInButtons(m_toolbars[index].buttons);
    refreshSettingsButtonList();
}

bool SettingsDialog::save()
{
    // After a config import the on-disk INI must not be overwritten with the
    // stale in-memory values; the imported settings apply after a restart.
    if (m_configImported) {
        return true;
    }
    if (!m_toolbarConfigValid)
    {
        QMessageBox::warning(this, tr("Settings"),
                             tr("The existing toolbar definition could not be loaded. Import a valid definition or reset toolbars explicitly before applying settings."));
        return false;
    }

    Settings& settings = Settings::instance();
    // Appearance and zoom edits are already in Settings. Replaying the
    // controls here would overwrite newer changes from another window.
    settings.setValue(QLatin1String(settingsKey::behaviorShowHidden), m_showHiddenCheck->isChecked());
    settings.setValue(QLatin1String(settingsKey::behaviorConfirmPermanentDelete), m_confirmDeleteCheck->isChecked());
    settings.setValue(QLatin1String(settingsKey::behaviorIndexFiles), m_indexFilesCheck->isChecked());
    settings.setValue(QLatin1String(settingsKey::behaviorCountFolderSizes), m_countFolderSizesCheck->isChecked());
    settings.setValue(QLatin1String(settingsKey::behaviorExactFileSizes), m_exactFileSizesCheck->isChecked());
    settings.setValue(QStringLiteral("panels/showCentury"), m_showCenturyCheck->isChecked());
    settings.setValue(QStringLiteral("panels/dirBrackets"), m_dirBracketsCheck->isChecked());
    settings.setValue(QStringLiteral("panels/spaceMovesDown"), m_spaceMovesDownCheck->isChecked());
    settings.setValue(QStringLiteral("panels/historyLen"), m_historyLenSpin->value());
    settings.setValue(QStringLiteral("layout/statusBar"), m_statusBarCheck->isChecked());
    settings.setValue(QStringLiteral("layout/tabHeader"), m_tabHeaderCheck->isChecked());
    settings.setValue(QStringLiteral("layout/tabShape"), m_tabShapeCombo->currentData());
    settings.setValue(QLatin1String(settingsKey::behaviorShowNavButtons), m_showNavButtonsCheck->isChecked());
    settings.setValue(QLatin1String(settingsKey::behaviorShowRefreshButton), m_showRefreshButtonCheck->isChecked());
    settings.setValue(QLatin1String(settingsKey::behaviorShowTreeButton), m_showTreeButtonCheck->isChecked());
    settings.setValue(QStringLiteral("view/modeV2"), m_viewModeCombo->currentData().toInt());
    settings.setValue(QStringLiteral("behavior/smartWorkspaceRestore"), m_smartWorkspaceCheck->isChecked());
    settings.setValue(QStringLiteral("behavior/thumbnails"), m_thumbnailsCheck->isChecked());
    settings.setValue(QStringLiteral("behavior/showCommandLine"), m_showCommandLineCheck->isChecked());
    settings.setValue(QStringLiteral("sftp/verifyHostKeys"), m_verifySftpHostKeysCheck->isChecked());
    settings.setValue(QStringLiteral("behavior/singleInstance"), m_singleInstanceCheck->isChecked());
    settings.setValue(QStringLiteral("behavior/minimizeToTray"), m_minimizeToTrayCheck->isChecked());
    settings.setValue(QStringLiteral("integration/explorerIntegration"), m_explorerIntegrationCheck->isChecked());
    settings.setValue(QStringLiteral("integration/explorerOpenMode"), m_explorerOpenModeCombo->currentData().toString());
    settings.setValue(QStringLiteral("integration/dialogTabBar"), m_dialogTabBarCheck->isChecked());
    settings.setValue(QStringLiteral("vault/enabled"), m_vaultEnabledCheck->isChecked());
    settings.setValue(QStringLiteral("layout/orientation"), m_orientationCombo->currentData().toInt());
    settings.setValue(QStringLiteral("layout/paneCount"), m_paneCountCombo->currentData().toInt());
    settings.setValue(QStringLiteral("view/highlightNewItems"), m_highlightNewItemsCheck->isChecked());
    settings.setValue(QStringLiteral("view/highlightNewMaxAgeHours"), m_highlightNewMaxAgeSpin->value());
    settings.setValue(QStringLiteral("archives/unrarPath"), m_unrarPathEdit->text().trimmed());
    settings.setValue(QStringLiteral("toolbar/iconPackPath"), iconPackStoragePath(m_iconPackEdit->text()));
    settings.setValue(QStringLiteral("toolbars/hotPathsBar"), m_hotPathsBarCombo->currentData().toString());
    settings.setValue(QStringLiteral("toolbars/fKeyBar"), m_fKeyBarCheck->isChecked());
    settings.setValue(QStringLiteral("monitor/position"), m_monitorPositionCombo->currentData().toString());
    settings.setValue(QStringLiteral("monitor/cpuEnabled"), m_monitorCpuEnabledCheck->isChecked());
    settings.setValue(QStringLiteral("monitor/ramEnabled"), m_monitorRamEnabledCheck->isChecked());
    settings.setValue(QStringLiteral("monitor/gpuEnabled"), m_monitorGpuEnabledCheck->isChecked());
    settings.setValue(QStringLiteral("monitor/cpuMode"), m_monitorCpuModeCombo->currentData().toString());
    settings.setValue(QStringLiteral("monitor/ramMode"), m_monitorRamModeCombo->currentData().toString());
    settings.setValue(QStringLiteral("monitor/gpuMode"), m_monitorGpuModeCombo->currentData().toString());
    settings.setValue(QStringLiteral("monitor/order"), monitorOrderText());
    saveContextMenuCustomItems(m_contextMenuItems);
    actionIcons::saveIconOverrides(m_actionIconOverrides);
    settings.setValue(QStringLiteral("contextMenu/customPosition"), m_contextMenuPositionCombo->currentData().toString());
    settings.setValue(QStringLiteral("search/useIndex"), m_searchUseIndexCheck->isChecked());
    settings.setValue(QLatin1String(settingsKey::previewCommand), m_previewCommandEdit->text().trimmed());
    settings.setValue(QLatin1String(settingsKey::editorCommand), m_editorCommandEdit->text().trimmed());
    settings.setValue(QStringLiteral("viewer/cacheMb"), m_viewerCacheSpin->value());
    settings.setValue(QStringLiteral("viewer/slideshowIntervalSec"), m_slideshowIntervalSpin->value());
    settings.setValue(QStringLiteral("viewer/wordWrap"), m_viewerWordWrapCheck->isChecked());
    settings.setValue(QStringLiteral("viewer/centerImage"), m_viewerCenterCheck->isChecked());
    settings.setValue(QStringLiteral("operations/maxParallel"), m_maxParallelSpin->value());
    settings.setValue(QStringLiteral("operations/retryCount"), m_retryCountSpin->value());
    settings.setValue(QStringLiteral("operations/retryDelayMs"), m_retryDelaySpin->value());
    settings.setValue(QStringLiteral("operations/defaultConflictPolicy"),
                      m_conflictPolicyCombo->currentData().toString());
    settings.setValue(QStringLiteral("operations/verifyAfterCopy"), m_verifyAfterCopyCheck->isChecked());
    settings.setValue(QStringLiteral("operations/speedLimitBytesPerSecond"),
                      static_cast<qlonglong>(m_speedLimitSpin->value()) * 1024 * 1024);
    settings.setValue(QStringLiteral("operations/resumeCopies"), m_resumeCopiesCheck->isChecked());
    settings.setValue(QStringLiteral("operations/copyAcl"), m_copyAclCheck->isChecked());
    settings.setValue(QStringLiteral("operations/useRecycleBin"), m_useRecycleBinCheck->isChecked());

    for (const ShortcutRow& row : m_shortcutRows) {
        if (row.edit != nullptr) {
            settings.setValue(QStringLiteral("shortcuts/%1").arg(row.id), row.edit->keySequence().toString());
        }
    }

    commitToolbarSettings();
    if (!ToolbarDefinitions::save(m_toolbars))
    {
        QMessageBox::warning(this, tr("Settings"),
                             tr("Could not save toolbars to \"%1\".").arg(ToolbarDefinitions::filePath()));
        return false;
    }

    const QString selectedProfile = m_profileCombo->currentText().trimmed();
    if (!selectedProfile.isEmpty() && selectedProfile != settings.activeProfile())
    {
        settings.setActiveProfile(selectedProfile);
    }

    settings.sync();

    ThemeManager::applyFromSettings();
    emit settingsApplied();
    return true;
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
    // The default name must not match the FileCommander*.ini profile scan
    // (Settings::availableProfiles()): "export-FileCommander.ini" does not
    // start with "FileCommander", so an exported copy sitting next to the
    // executable can never appear as a profile on the next start. The
    // dialog still lets the user choose any other destination/name.
    const QString suggestedPath = QFileInfo(sourcePath).absolutePath() + QStringLiteral("/export-FileCommander.ini");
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
    // Flush outstanding preview writes before replacing the profile file.
    Settings::instance().sync();
    QFile sourceIni(sourcePath);
    if (!sourceIni.open(QIODevice::ReadOnly)) {
        QMessageBox::critical(this, tr("Export Settings"),
                              tr("Cannot read settings from:\n%1").arg(sourcePath));
        return;
    }
    const QByteArray iniData = sourceIni.readAll();
    if (sourceIni.error() != QFileDevice::NoError)
    {
        QMessageBox::critical(this, tr("Export Settings"), tr("Cannot read settings from:\n%1").arg(sourcePath));
        return;
    }
    QSaveFile destinationIni(destinationPath);
    if (!destinationIni.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        destinationIni.write(iniData) != iniData.size() || !destinationIni.commit()) {
        QMessageBox::critical(this, tr("Export Settings"), tr("Cannot export settings to:\n%1").arg(destinationPath));
        return;
    }
    // Include the toolbar layout (it lives outside the INI profile).
    QString toolbarError;
    const ToolbarConfigLoadResult toolbarLoad = loadToolbarConfig();
    if (!toolbarLoad.valid)
    {
        QMessageBox::warning(this, tr("Export Settings"), tr("Could not export toolbar definitions:\n%1").arg(toolbarLoad.error));
        return;
    }
    const QString toolbarsDest = QFileInfo(destinationPath).absolutePath() + QStringLiteral("/toolbars.json");
    if (!sameFilePath(toolbarsDest, ToolbarDefinitions::filePath()) &&
        !ToolbarDefinitions::saveToFile(toolbarsDest, toolbarLoad.definitions, &toolbarError))
    {
        QMessageBox::warning(this, tr("Export Settings"), tr("Could not export toolbar definitions:\n%1").arg(toolbarError));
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
    const QString sourceFolder = QFileInfo(sourcePath).absolutePath();
    QString importedToolbarPath = sourceFolder + QStringLiteral("/toolbars.json");
    if (!QFileInfo::exists(importedToolbarPath)) importedToolbarPath = sourceFolder + QStringLiteral("/toolbars.xml");
    QList<ToolbarDef> importedToolbars;
    const bool hasImportedToolbars = QFileInfo::exists(importedToolbarPath);
    if (hasImportedToolbars)
    {
        QString validationError;
        importedToolbars = ToolbarDefinitions::loadFromFile(importedToolbarPath, &validationError);
        if (!validationError.isEmpty())
        {
            QMessageBox::warning(this, tr("Import Settings"),
                                 tr("The bundled toolbar definition is invalid:\n%1").arg(validationError));
            return;
        }
    }
    const QMessageBox::StandardButton answer = QMessageBox::question(
        this, tr("Import Settings"),
        tr("Replace the active profile's settings file with:\n%1\n\nUnsaved changes in this dialog will not be "
           "applied to the imported file.")
            .arg(sourcePath));
    if (answer != QMessageBox::Yes) {
        return;
    }
    const QString iniBackup = destinationPath + QStringLiteral(".import-backup-")
        + QUuid::createUuid().toString(QUuid::WithoutBraces);
    const bool hadIni = QFileInfo::exists(destinationPath);
    if (hadIni && !QFile::copy(destinationPath, iniBackup)) {
        QMessageBox::critical(this, tr("Import Settings"), tr("Cannot create a backup of the active settings file."));
        return;
    }
    if (QFile::exists(destinationPath) && !QFile::remove(destinationPath)) {
        QMessageBox::critical(this, tr("Import Settings"),
                              tr("Cannot overwrite the active settings file:\n%1\nRecovery copy preserved at:\n%2")
                                  .arg(destinationPath, iniBackup));
        return;
    }
    if (!QFile::copy(sourcePath, destinationPath)) {
        QString restoreError;
        const bool restored = restoreImportedFile(destinationPath, iniBackup, hadIni, &restoreError);
        QMessageBox::critical(this, tr("Import Settings"),
                              restored
                                  ? tr("Cannot import settings from:\n%1").arg(sourcePath)
                                  : tr("Cannot import settings from:\n%1\n%2\nRecovery copy was preserved where possible.")
                                        .arg(sourcePath, restoreError));
        return;
    }
    if (hasImportedToolbars)
    {
        QString toolbarError;
        const QString toolbarDestination = ToolbarDefinitions::filePath();
        const QString toolbarBackup = toolbarDestination + QStringLiteral(".import-backup-")
            + QUuid::createUuid().toString(QUuid::WithoutBraces);
        const bool hadToolbarFile = QFileInfo::exists(toolbarDestination);
        if (hadToolbarFile && !QFile::copy(toolbarDestination, toolbarBackup))
        {
            QString restoreError;
            const bool restored = restoreImportedFile(destinationPath, iniBackup, hadIni, &restoreError);
            QMessageBox::critical(this, tr("Import Settings"),
                                  restored
                                      ? tr("Cannot back up the active toolbar definition.")
                                      : tr("Cannot back up the active toolbar definition. %1 Recovery copy was preserved where possible.")
                                            .arg(restoreError));
            return;
        }
        if (!ToolbarDefinitions::saveToFile(toolbarDestination, importedToolbars, &toolbarError))
        {
            QString iniRestoreError;
            const bool iniRestored = restoreImportedFile(destinationPath, iniBackup, hadIni, &iniRestoreError);
            QString toolbarRestoreError;
            const bool toolbarRestored = restoreImportedFile(toolbarDestination, toolbarBackup, hadToolbarFile,
                                                              &toolbarRestoreError);
            QMessageBox::critical(this, tr("Import Settings"),
                                  (iniRestored && toolbarRestored)
                                      ? tr("Could not import toolbar definitions:\n%1").arg(toolbarError)
                                      : tr("Could not import toolbar definitions:\n%1\nSettings recovery: %2\nToolbar recovery: %3. Recovery copies were preserved where possible.")
                                            .arg(toolbarError, iniRestoreError, toolbarRestoreError));
            return;
        }
        // Import has committed. Retain recovery data even if cleanup fails,
        // and never let stale dialog values overwrite the imported profile.
        m_configImported = true;
        if (hadToolbarFile && !QFile::remove(toolbarBackup))
            QMessageBox::warning(this, tr("Import Settings"),
                                 tr("Imported successfully. Recovery copy retained at:\n%1").arg(toolbarBackup));
    }
    m_configImported = true;
    if (hadIni && !QFile::remove(iniBackup))
        QMessageBox::warning(this, tr("Import Settings"),
                             tr("Imported successfully. Recovery copy retained at:\n%1").arg(iniBackup));
    QMessageBox::information(this, tr("Import Settings"),
                             tr("Settings imported. Restart FileCommander for the imported settings to take "
                                "effect."));
}

void SettingsDialog::scanTcSettings()
{
    const QString path = m_tcIniPathEdit->text().trimmed();
    if (path.isEmpty() || !QFileInfo::exists(path))
    {
        QMessageBox::warning(this, tr("Total Commander Import"),
                             tr("The Wincmd.ini file was not found:\n%1").arg(path));
        return;
    }
    const TcImportScanResult result = TcSettingsImport::scan(path);
    m_tcChangesTree->clear();
    for (const TcSettingChange& change : result.changes)
    {
        auto* item = new QTreeWidgetItem(
            m_tcChangesTree, {QString(), change.tcSource, change.fcKey, change.newValue.toString()});
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        // Pre-tick only values that actually differ from the current ones.
        item->setCheckState(0, change.newValue == change.currentValue ? Qt::Unchecked : Qt::Checked);
        item->setData(0, Qt::UserRole, change.newValue);
        item->setData(0, Qt::UserRole + 1, change.currentValue);
        if (!change.note.isEmpty())
        {
            item->setToolTip(0, change.note);
            item->setToolTip(2, change.note);
        }
    }
    m_tcScanSummary->setText(
        tr("%n compatible setting(s) found; %1 Total Commander key(s) have no File Commander equivalent.",
           nullptr, result.changes.size())
            .arg(result.unmapped.size()));
    m_tcScanSummary->setToolTip(result.warnings.join(u'\n'));
}

void SettingsDialog::applyTcSettings()
{
    QList<TcSettingChange> selected;
    for (int row = 0; row < m_tcChangesTree->topLevelItemCount(); ++row)
    {
        QTreeWidgetItem* item = m_tcChangesTree->topLevelItem(row);
        if (item->checkState(0) != Qt::Checked)
        {
            continue;
        }
        TcSettingChange change;
        change.tcSource = item->text(1);
        change.fcKey = item->text(2);
        change.newValue = item->data(0, Qt::UserRole);
        change.currentValue = item->data(0, Qt::UserRole + 1);
        selected.append(change);
    }
    if (selected.isEmpty())
    {
        QMessageBox::information(this, tr("Total Commander Import"),
                                 tr("Nothing is selected. Scan first and tick the settings to import."));
        return;
    }
    if (QMessageBox::question(
            this, tr("Total Commander Import"),
            tr("Apply %n setting(s)? The current profile is backed up first.", nullptr, selected.size()))
        != QMessageBox::Yes)
    {
        return;
    }
    const QString backup = TcSettingsImport::backupActiveProfile();
    if (backup.isEmpty())
    {
        QMessageBox::critical(this, tr("Total Commander Import"),
                              tr("Could not back up the current settings file; nothing was imported."));
        return;
    }
    const int applied = TcSettingsImport::apply(selected);
    // The dialog widgets still hold the pre-import values: do not let OK
    // write them back over the imported file (same contract as Import
    // Settings above).
    m_configImported = true;
    ThemeManager::applyFromSettings();
    emit appearancePreview();
    QMessageBox::information(this, tr("Total Commander Import"),
                             tr("Imported %1 setting(s).\nBackup of the previous settings:\n%2\n\nRestart "
                                "FileCommander to apply everything.")
                                 .arg(applied)
                                 .arg(backup));
    emit settingsApplied();
}

void SettingsDialog::importTcUsercmd()
{
    const QString path = m_tcUsercmdPathEdit->text().trimmed();
    if (path.isEmpty() || !QFileInfo::exists(path))
    {
        QMessageBox::warning(this, tr("Import User Commands"),
                             tr("The Usercmd.ini file was not found:\n%1").arg(path));
        return;
    }
    const TcUsercmdImportResult result = importTcUsercmdFile(path);
    if (result.toolbars.isEmpty())
    {
        QMessageBox::warning(this, tr("Import User Commands"),
                             tr("No toolbar could be created from:\n%1\n\n%2")
                                 .arg(path, result.warnings.join(u'\n')));
        return;
    }
    commitToolbarSettings();
    const int firstImported = m_toolbars.size();
    // Chunk long command lists into compact bottom bars so the main
    // toolbar stays usable (the same split is used by --import-usercmd).
    int chunkIndex = 1;
    for (const ToolbarDef& imported : result.toolbars)
    {
        for (int start = 0; start < imported.buttons.size(); start += 30)
        {
            ToolbarDef chunk = imported;
            chunk.buttons = imported.buttons.mid(start, 30);
            chunk.name = uniqueSettingsToolbarName(QStringLiteral("%1 %2").arg(imported.name).arg(chunkIndex++));
            chunk.position = QStringLiteral("bottom");
            chunk.breakBefore = true;
            m_toolbars.append(chunk);
        }
    }
    m_currentSettingsToolbar = firstImported;
    refreshSettingsToolbarList();
    QString message = tr("Imported %1 command(s) and %2 action(s) into the toolbar.")
                          .arg(result.importedCommands)
                          .arg(result.importedActions);
    if (result.skipped > 0)
    {
        message += u'\n' + tr("%n command(s) skipped.", nullptr, result.skipped);
    }
    QMessageBox::information(this, tr("Import User Commands"), message);
}

void SettingsDialog::applyTcColorScheme()
{
    const QString json = m_tcSchemeCombo->currentData().toString();
    if (json.isEmpty())
    {
        QMessageBox::warning(this, tr("TC Color Scheme"), tr("Select a color scheme first."));
        return;
    }
    previewSetValue(QStringLiteral("appearance/customPaletteV1"), json);
    m_themeCombo->setCurrentIndex(std::max(0, m_themeCombo->findData(QStringLiteral("custom"))));
    previewSetValue(QStringLiteral("appearance/theme"), QStringLiteral("custom"));

    // TC color filters of the scheme become File Commander file colors
    // (patterns that already exist keep the user's current color).
    const QJsonArray schemeFilters = QJsonDocument::fromJson(json.toUtf8())
                                         .object()
                                         .value(QStringLiteral("fcFileColorsV1"))
                                         .toArray();
    if (schemeFilters.isEmpty())
    {
        return;
    }
    QJsonArray merged;
    const QJsonDocument existingDoc = QJsonDocument::fromJson(
        Settings::instance().value(QStringLiteral("view/fileColorsV1")).toString().toUtf8());
    if (existingDoc.isArray())
    {
        merged = existingDoc.array();
    }
    QSet<QString> patterns;
    for (const QJsonValue& value : merged)
    {
        patterns.insert(value.toObject().value(QStringLiteral("pattern")).toString());
    }
    for (const QJsonValue& value : schemeFilters)
    {
        const QString pattern = value.toObject().value(QStringLiteral("pattern")).toString();
        if (!pattern.isEmpty() && !patterns.contains(pattern))
        {
            merged.append(value);
        }
    }
    previewSetValue(QStringLiteral("view/fileColorsV1"),
                    QString::fromUtf8(QJsonDocument(merged).toJson(QJsonDocument::Compact)));
}

void SettingsDialog::loadTcColorSchemeFile()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Load TC Color Scheme"), QString(), tr("INI files (*.ini);;All files (*.*)"));
    if (path.isEmpty())
    {
        return;
    }
    QString error;
    const QJsonObject palette = TcColorScheme::fromTcSchemeFile(path, &error);
    if (palette.isEmpty())
    {
        QMessageBox::warning(this, tr("TC Color Scheme"),
                             error.isEmpty() ? tr("Could not read a color scheme from this file.") : error);
        return;
    }
    const QString name = palette.value(QStringLiteral("name")).toString(QFileInfo(path).completeBaseName());
    m_tcSchemeCombo->addItem(name, QString::fromUtf8(QJsonDocument(palette).toJson(QJsonDocument::Compact)));
    m_tcSchemeCombo->setCurrentIndex(m_tcSchemeCombo->count() - 1);
}

}  // namespace fc
