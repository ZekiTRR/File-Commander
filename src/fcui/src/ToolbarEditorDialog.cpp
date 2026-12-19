#include "fcui/ToolbarEditorDialog.h"

#include "fcui/ActionIcons.h"
#include "fcui/IconPickerDialog.h"
#include "fcui/SettingsDialog.h"
#include "fcui/UiStyle.h"
#include "fcui/ToolbarTcBar.h"
#include "fcui/ToolbarDcBar.h"
#include "fcwin/IconLibrary.h"
#include "fcui/PlaceholderExpander.h"

#include <QAbstractButton>
#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEventLoop>
#include <QFrame>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QStyledItemDelegate>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QShortcut>
#include <QStandardPaths>
#include <QStackedWidget>
#include <QSpinBox>
#include <QToolButton>
#include <QTextCursor>
#include <QTimer>
#include <QTemporaryFile>
#include <QUuid>
#include <QVBoxLayout>

#include <QtAlgorithms>

#include <functional>
#include <algorithm>

namespace fc {
namespace {

// Icon paths under the executable's icons/ folder are stored relative
// ("icons/...") for portable installs. Resolve them against the executable
// directory so previews and the icon picker work from any current directory.
QString resolvedIconPath(const QString& rawPath)
{
    return SettingsDialog::iconPackResolvedPath(rawPath);
}

// Runs a heap-allocated editor dialog without blocking the rest of the
// manager: the dialog stays non-modal while this stack frame waits on a local
// event loop, keeping the existing synchronous edit-and-return flow. Returns
// the dialog when accepted (caller deletes it), nullptr when rejected or when
// the dialog was destroyed together with its parent.
QDialog* runModelessEditor(QDialog* dialog)
{
    if (dialog->parentWidget() != nullptr)
    {
        const QString title = dialog->windowTitle();
        const QList<QDialog*> siblings =
            dialog->parentWidget()->findChildren<QDialog*>(QString(), Qt::FindDirectChildrenOnly);
        for (QDialog* existing : siblings)
        {
            if (existing != dialog && existing->isVisible() && existing->windowTitle() == title
                && existing->property("fcModelessEditor").toBool())
            {
                existing->raise();
                existing->activateWindow();
                delete dialog;
                return nullptr;
            }
        }
    }
    dialog->setProperty("fcModelessEditor", true);
    dialog->setAttribute(Qt::WA_ShowModal, false);
    dialog->setWindowModality(Qt::NonModal);
    QPointer<QDialog> guard(dialog);
    QEventLoop loop;
    QObject::connect(dialog, &QDialog::finished, &loop, &QEventLoop::quit);
    QObject::connect(dialog, &QObject::destroyed, &loop, &QEventLoop::quit);
    dialog->show();
    loop.exec();
    if (guard.isNull())
    {
        return nullptr;
    }
    if (dialog->result() != QDialog::Accepted)
    {
        delete dialog;
        return nullptr;
    }
    dialog->hide();
    return dialog;
}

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

QString quoteForPreview(const QString& value)
{
    QString escaped = value;
    escaped.replace(u'\\', QStringLiteral("\\\\"));
    escaped.replace(u'"', QStringLiteral("\\\""));
    return QStringLiteral("\"%1\"").arg(escaped);
}

QString previewInvocationText(const placeholders::PreviewInvocation& invocation)
{
    QStringList parts{quoteForPreview(invocation.command)};
    for (const QString& argument : invocation.arguments)
    {
        parts.append(quoteForPreview(argument));
    }
    return parts.join(u' ');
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
    const QString jsonBackupPath = jsonPath + QStringLiteral(".bak");
    const QString xmlBackupPath = xmlPath + QStringLiteral(".bak");
    const bool hasJson = QFileInfo::exists(jsonPath);
    const bool hasJsonBackup = QFileInfo::exists(jsonBackupPath);
    const bool hasXml = QFileInfo::exists(xmlPath);
    const bool hasXmlBackup = QFileInfo::exists(xmlBackupPath);

    if (!hasJson && !hasJsonBackup && !hasXml && !hasXmlBackup)
    {
        return {ToolbarDefinitions::defaultMainToolbar(), {}, true};
    }

    const bool useJson = hasJson || hasJsonBackup;
    const QString path = useJson ? jsonPath : xmlPath;
    ToolbarConfigLoadResult result;
    const bool hasPrimary = useJson ? hasJson : hasXml;
    QString primaryError;
    if (hasPrimary && !validateToolbarPrimaryFile(path, &primaryError))
    {
        QString fallbackError;
        result.definitions = ToolbarDefinitions::loadFromFile(path, &fallbackError);
        result.valid = false;
        result.error = QObject::tr("The toolbar definition %1 is invalid: %2. Import a valid toolbar definition or reset toolbars explicitly before saving.")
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
        // Preserve the model's normal XML-to-JSON migration after validating
        // the primary document, so a corrupt XML file can never be migrated.
        result.definitions = ToolbarDefinitions::load();
    }
    return result;
}

void assignFreshUids(ToolbarButtonDef& def)
{
    def.uid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    def.shortcut.clear();
    for (ToolbarButtonDef& child : def.children)
    {
        assignFreshUids(child);
    }
}

void normalizeTextDirectives(QString& text, QStringList& directives)
{
    static const QRegularExpression expression(
        QStringLiteral("^\\s*@(perfile|once|nodeselect|admin|hidden|keep)(?=\\s|$)\\s*"),
        QRegularExpression::CaseInsensitiveOption);
    while (true)
    {
        const QRegularExpressionMatch match = expression.match(text);
        if (!match.hasMatch()) break;
        const QString directive = match.captured(1).toLower();
        if (!directives.contains(directive)) directives.append(directive);
        text.remove(0, match.capturedLength());
    }
}

bool buttonMatchesFilter(const ToolbarButtonDef& def, const QString& filter)
{
    if (filter.isEmpty())
    {
        return true;
    }
    const QString haystack = QStringList{def.label, def.command, def.scriptPath, def.shortcut, def.id}.join(u'\n');
    if (haystack.contains(filter, Qt::CaseInsensitive))
    {
        return true;
    }
    for (const ToolbarButtonDef& child : def.children)
    {
        if (buttonMatchesFilter(child, filter))
        {
            return true;
        }
    }
    return false;
}

bool editLaunchButton(QWidget* parent, ToolbarButtonDef& def,
                      const ToolbarEditorDialog::ContextProvider& contextProvider, bool script)
{
    auto* dialogStorage = new QDialog(parent);
    QDialog& dialog = *dialogStorage;
    dialog.setWindowTitle(script ? QObject::tr("Script Button") : QObject::tr("Program Button"));
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.setMinimumWidth(620);
    dialog.resize(660, script ? 760 : 780);
    uistyle::applyStyle(&dialog);
    {
        const uistyle::Tokens tokens = uistyle::tokens();
        QString extra = QStringLiteral(
            "#pvBox { background-color: %RAISED%; border: 1px solid %LINESOFT%; border-radius: 5px; }"
            "#launchFooter { background-color: %CHROME%; border-top: 1px solid %LINESOFT%; }");
        extra.replace(QStringLiteral("%RAISED%"), tokens.raised.name());
        extra.replace(QStringLiteral("%LINESOFT%"), tokens.lineSoft.name());
        extra.replace(QStringLiteral("%CHROME%"), tokens.chrome.name());
        dialog.setStyleSheet(dialog.styleSheet() + extra);
    }

    QString initialCommand = def.command;
    QStringList initialArguments = def.arguments;
    QStringList initialDirectives = def.directives;
    QString initialDirectory = def.workingDirectory;
    if (!script) normalizeTextDirectives(initialCommand, initialDirectives);
    for (QString& argument : initialArguments) normalizeTextDirectives(argument, initialDirectives);
    normalizeTextDirectives(initialDirectory, initialDirectives);

    const auto monoFont = []() {
        QFont font = QApplication::font();
        font.setFamilies({QStringLiteral("Cascadia Mono"), QStringLiteral("Consolas"), QStringLiteral("Courier New")});
        font.setStyleHint(QFont::Monospace);
        return font;
    };

    auto* labelEdit = new QLineEdit(def.label, &dialog);
    auto* commandEdit = new QLineEdit(initialCommand, &dialog);
    auto* scriptPathEdit = new QLineEdit(def.scriptPath.isEmpty() ? def.command : def.scriptPath, &dialog);
    auto* inlineCodeEdit = new QPlainTextEdit(&dialog);
    inlineCodeEdit->setFont(monoFont());
    inlineCodeEdit->setPlainText(def.inlineCode);
    inlineCodeEdit->setMinimumHeight(150);
    inlineCodeEdit->setPlaceholderText(QObject::tr("Lua code..."));
    auto* scriptModeCombo = new uistyle::SegmentedControl(&dialog);
    scriptModeCombo->addOption(QObject::tr("Lua file"), static_cast<int>(ToolbarScriptMode::File));
    scriptModeCombo->addOption(QObject::tr("Inline Lua"), static_cast<int>(ToolbarScriptMode::Inline));
    scriptModeCombo->setCurrentData(static_cast<int>(def.scriptMode));
    scriptModeCombo->setAccessibleName(QObject::tr("Script mode"));
    auto* scriptStack = new QStackedWidget(&dialog);
    auto* scriptFilePage = new QWidget(&dialog);
    auto* scriptFileLayout = new QHBoxLayout(scriptFilePage);
    scriptFileLayout->setContentsMargins(0, 0, 0, 0);
    scriptFileLayout->setSpacing(8);
    scriptFileLayout->addWidget(scriptPathEdit, 1);
    auto* browseScriptButton = new QPushButton(QObject::tr("Browse..."), scriptFilePage);
    scriptFileLayout->addWidget(browseScriptButton);
    scriptStack->addWidget(scriptFilePage);
    scriptStack->addWidget(inlineCodeEdit);
    scriptStack->setCurrentIndex(scriptModeCombo->currentData().toInt() == static_cast<int>(ToolbarScriptMode::Inline) ? 1 : 0);
    QObject::connect(scriptModeCombo, &uistyle::SegmentedControl::currentIndexChanged, &dialog,
                     [scriptModeCombo, scriptStack](int) {
                         scriptStack->setCurrentIndex(scriptModeCombo->currentData().toInt()
                                                          == static_cast<int>(ToolbarScriptMode::Inline)
                                                      ? 1
                                                      : 0);
                     });
    QObject::connect(browseScriptButton, &QPushButton::clicked, &dialog, [scriptPathEdit, parent] {
        const QString path = QFileDialog::getOpenFileName(parent, QObject::tr("Select Lua Script"),
                                                           QFileInfo(scriptPathEdit->text()).absolutePath(),
                                                           QObject::tr("Lua scripts (*.lua);;All Files (*.*)"));
        if (!path.isEmpty()) scriptPathEdit->setText(QDir::toNativeSeparators(path));
    });

    auto* browseCommandButton = new QPushButton(QObject::tr("Browse..."), &dialog);
    auto* commandRow = new QWidget(&dialog);
    auto* commandRowLayout = new QHBoxLayout(commandRow);
    commandRowLayout->setContentsMargins(0, 0, 0, 0);
    commandRowLayout->setSpacing(8);
    commandRowLayout->addWidget(commandEdit, 1);
    commandRowLayout->addWidget(browseCommandButton);
    QObject::connect(browseCommandButton, &QPushButton::clicked, &dialog, [commandEdit, parent] {
        const QString path = QFileDialog::getOpenFileName(
            parent, QObject::tr("Select Program"), QFileInfo(commandEdit->text()).absolutePath(),
            QObject::tr("Programs (*.exe *.bat *.cmd *.com *.ps1);;All Files (*.*)"));
        if (!path.isEmpty()) commandEdit->setText(QDir::toNativeSeparators(path));
    });

    auto* argumentsEdit = new QPlainTextEdit(&dialog);
    argumentsEdit->setFont(monoFont());
    argumentsEdit->setMinimumHeight(68);
    argumentsEdit->setMaximumHeight(130);
    argumentsEdit->setPlaceholderText(script
        ? QObject::tr("One argument per line, passed to Lua as varargs (...). Use + Macro to insert placeholders.")
        : QObject::tr("One argument per line. Use + Macro to insert placeholders without shell quoting."));
    argumentsEdit->setPlainText(initialArguments.join(u'\n'));
    auto* macroButton = new QToolButton(&dialog);
    macroButton->setText(QObject::tr("+ Macro"));
    macroButton->setPopupMode(QToolButton::InstantPopup);
    auto* macroMenu = new QMenu(macroButton);
    auto* perFileMenu = macroMenu->addMenu(QObject::tr("Current file"));
    for (const auto& entry : {qMakePair(QObject::tr("Full path"), QStringLiteral("%f")),
                              qMakePair(QObject::tr("Name with extension"), QStringLiteral("{file}")),
                              qMakePair(QObject::tr("Name without extension"), QStringLiteral("{file|noext}")),
                              qMakePair(QObject::tr("Extension"), QStringLiteral("{ext}"))})
    {
        QAction* action = perFileMenu->addAction(entry.first);
        QObject::connect(action, &QAction::triggered, argumentsEdit, [argumentsEdit, value = entry.second] {
            QTextCursor cursor = argumentsEdit->textCursor();
            cursor.insertText(value);
            argumentsEdit->setTextCursor(cursor);
            argumentsEdit->setFocus();
        });
    }
    auto* allFilesMenu = macroMenu->addMenu(QObject::tr("All selected files"));
    for (const auto& entry : {qMakePair(QObject::tr("All paths"), QStringLiteral("%n")),
                              qMakePair(QObject::tr("UTF-8 file list"), QStringLiteral("%L")),
                              qMakePair(QObject::tr("Names list"), QStringLiteral("%F"))})
    {
        QAction* action = allFilesMenu->addAction(entry.first);
        QObject::connect(action, &QAction::triggered, argumentsEdit, [argumentsEdit, value = entry.second] {
            QTextCursor cursor = argumentsEdit->textCursor();
            cursor.insertText(value);
            argumentsEdit->setTextCursor(cursor);
            argumentsEdit->setFocus();
        });
    }
    macroMenu->addSeparator();
    for (const auto& entry : {qMakePair(QObject::tr("Active panel path"), QStringLiteral("%P")),
                              qMakePair(QObject::tr("Target panel path"), QStringLiteral("%T"))})
    {
        QAction* action = macroMenu->addAction(entry.first);
        QObject::connect(action, &QAction::triggered, argumentsEdit, [argumentsEdit, value = entry.second] {
            QTextCursor cursor = argumentsEdit->textCursor();
            cursor.insertText(value);
            argumentsEdit->setTextCursor(cursor);
            argumentsEdit->setFocus();
        });
    }
    macroButton->setMenu(macroMenu);
    auto* argsRow = new QWidget(&dialog);
    auto* argsLayout = new QHBoxLayout(argsRow);
    argsLayout->setContentsMargins(0, 0, 0, 0);
    argsLayout->setSpacing(8);
    argsLayout->addWidget(argumentsEdit, 1);
    argsLayout->addWidget(macroButton, 0, Qt::AlignTop);

    auto* previewLabel = new QLabel(&dialog);
    previewLabel->setWordWrap(true);
    previewLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto* previewBox = new QFrame(&dialog);
    previewBox->setObjectName(QStringLiteral("pvBox"));
    auto* previewBoxLayout = new QVBoxLayout(previewBox);
    previewBoxLayout->setContentsMargins(10, 7, 10, 7);
    previewBoxLayout->addWidget(previewLabel);

    auto* loopCombo = new uistyle::SegmentedControl(&dialog);
    loopCombo->addOption(QObject::tr("Auto"), static_cast<int>(ToolbarLoopMode::Auto));
    loopCombo->addOption(QObject::tr("Per file"), static_cast<int>(ToolbarLoopMode::PerFile));
    loopCombo->addOption(QObject::tr("All at once"), static_cast<int>(ToolbarLoopMode::Once));
    ToolbarLoopMode initialLoopMode = def.loopMode;
    for (const QString& directive : initialDirectives)
    {
        if (directive.compare(QStringLiteral("perfile"), Qt::CaseInsensitive) == 0
            || directive.compare(QStringLiteral("@perfile"), Qt::CaseInsensitive) == 0)
            initialLoopMode = ToolbarLoopMode::PerFile;
        else if (directive.compare(QStringLiteral("once"), Qt::CaseInsensitive) == 0
                 || directive.compare(QStringLiteral("@once"), Qt::CaseInsensitive) == 0)
            initialLoopMode = ToolbarLoopMode::Once;
    }
    loopCombo->setCurrentData(static_cast<int>(initialLoopMode));
    loopCombo->setAccessibleName(QObject::tr("Loop mode"));
    auto* noDeselect = new uistyle::ToggleSwitch(QObject::tr("Keep file selection"), &dialog);
    auto* asAdmin = new uistyle::ToggleSwitch(QObject::tr("Run as administrator"), &dialog);
    auto* hidden = new uistyle::ToggleSwitch(QObject::tr("Hide console window"), &dialog);
    auto* keep = new uistyle::ToggleSwitch(QObject::tr("Keep terminal open"), &dialog);
    const auto hasDirective = [&initialDirectives](const QString& name) {
        return std::any_of(initialDirectives.cbegin(), initialDirectives.cend(), [&name](const QString& value) {
            return value.compare(name, Qt::CaseInsensitive) == 0
                   || value.compare(QStringLiteral("@") + name, Qt::CaseInsensitive) == 0;
        });
    };
    noDeselect->setChecked(hasDirective(QStringLiteral("nodeselect")));
    asAdmin->setChecked(hasDirective(QStringLiteral("admin")));
    hidden->setChecked(hasDirective(QStringLiteral("hidden")));
    keep->setChecked(hasDirective(QStringLiteral("keep")));

    auto* workingDirEdit = new QLineEdit(initialDirectory, &dialog);
    workingDirEdit->setPlaceholderText(QObject::tr("Blank = active panel folder"));
    auto* browseWorkingDirButton = new QPushButton(QObject::tr("Browse..."), &dialog);
    auto* workingDirRow = new QWidget(&dialog);
    auto* workingDirLayout = new QHBoxLayout(workingDirRow);
    workingDirLayout->setContentsMargins(0, 0, 0, 0);
    workingDirLayout->setSpacing(8);
    workingDirLayout->addWidget(workingDirEdit, 1);
    workingDirLayout->addWidget(browseWorkingDirButton);
    QObject::connect(browseWorkingDirButton, &QPushButton::clicked, &dialog, [workingDirEdit, parent] {
        const QString dir = QFileDialog::getExistingDirectory(parent, QObject::tr("Select Working Directory"),
                                                               QFileInfo(workingDirEdit->text()).absolutePath());
        if (!dir.isEmpty()) workingDirEdit->setText(QDir::toNativeSeparators(dir));
    });

    auto* runModeCombo = new QComboBox(&dialog);
    runModeCombo->addItem(QObject::tr("Normal"), 0);
    runModeCombo->addItem(QObject::tr("Terminal (stay open)"), 1);
    runModeCombo->addItem(QObject::tr("Terminal (close after)"), 2);
    runModeCombo->addItem(QObject::tr("Hidden"), 3);
    runModeCombo->addItem(QObject::tr("As administrator"), 4);
    runModeCombo->setCurrentIndex(qBound(0, def.runMode, 4));
    auto* waitCheck = new uistyle::ToggleSwitch(QObject::tr("Wait for exit"), &dialog);
    waitCheck->setChecked(def.waitForExit);
    auto* throughShellCheck = new uistyle::ToggleSwitch(QObject::tr("Through shell (.bat, one call per file)"), &dialog);
    throughShellCheck->setChecked(def.throughShell);
    auto* closeShellCheck = new uistyle::ToggleSwitch(QObject::tr("Close shell window after the run"), &dialog);
    closeShellCheck->setChecked(def.closeShell);

    auto* iconEdit = new QLineEdit(def.iconPath, &dialog);
    const QString inferredIconPath = !def.iconPath.isEmpty() ? def.iconPath
        : (script ? (def.scriptPath.isEmpty() ? def.command : def.scriptPath) : def.command);
    auto* iconIndexSpin = new QSpinBox(&dialog);
    iconIndexSpin->setRange(0, 100000);
    iconIndexSpin->setValue(def.iconIndex);
    iconIndexSpin->setFixedWidth(64);
    iconIndexSpin->setToolTip(QObject::tr("Zero-based icon index for icon libraries (.icl/.dll/.exe/.ico)"));
    auto* iconPreview = new QLabel(&dialog);
    iconPreview->setFixedSize(32, 32);
    auto* pickIconButton = new QPushButton(QObject::tr("Pick Icon..."), &dialog);
    const auto refreshIconPreview = [iconEdit, iconIndexSpin, iconPreview] {
        const QString path = resolvedIconPath(iconEdit->text());
        const int count = win::iconLibraryCount(path);
        if (count > 0) iconIndexSpin->setMaximum(count - 1);
        const QIcon icon = win::loadLibraryIcon(path, iconIndexSpin->value(), 32);
        iconPreview->setPixmap(icon.isNull() ? QPixmap{} : icon.pixmap(32, 32));
    };
    QObject::connect(iconEdit, &QLineEdit::textChanged, &dialog, refreshIconPreview);
    QObject::connect(iconIndexSpin, &QSpinBox::valueChanged, &dialog, refreshIconPreview);
    QObject::connect(pickIconButton, &QPushButton::clicked, &dialog,
                     [iconEdit, iconIndexSpin, inferredIconPath, parent] {
                         IconPickerDialog picker(parent);
                         const QString selection =
                             iconEdit->text().trimmed().isEmpty() ? inferredIconPath : iconEdit->text().trimmed();
                         picker.setSelection(resolvedIconPath(selection), iconIndexSpin->value());
                         if (picker.exec() == QDialog::Accepted)
                         {
                             iconEdit->setText(SettingsDialog::iconPackStoragePath(picker.iconPath()));
                             iconIndexSpin->setValue(picker.iconIndex());
                         }
                     });
    if (iconEdit->text().isEmpty() && !inferredIconPath.isEmpty()) iconEdit->setText(inferredIconPath);
    refreshIconPreview();

    auto* tooltipEdit = new QLineEdit(def.tooltip, &dialog);
    tooltipEdit->setPlaceholderText(QObject::tr("Shown on hover"));
    auto* hotkeyEdit = new QKeySequenceEdit(&dialog);
    hotkeyEdit->setKeySequence(QKeySequence(def.shortcut));
    hotkeyEdit->setMaximumWidth(170);

    bool syncingTextDirectives = false;
    QObject::connect(argumentsEdit, &QPlainTextEdit::textChanged, &dialog,
                     [&, argumentsEdit, loopCombo, noDeselect, asAdmin, hidden, keep, commandEdit]() {
                         if (syncingTextDirectives) return;
                         const QString text = commandEdit->text() + u'\n' + argumentsEdit->toPlainText();
                         const QRegularExpression directivePattern(
                             QStringLiteral("(?:^|\\n)\\s*@(perfile|once|nodeselect|admin|hidden|keep)(?:\\s|$)"),
                             QRegularExpression::CaseInsensitiveOption);
                         QRegularExpressionMatchIterator matches = directivePattern.globalMatch(text);
                         QStringList found;
                         while (matches.hasNext()) found.append(matches.next().captured(1).toLower());
                         if (found.isEmpty()) return;
                         syncingTextDirectives = true;
                         if (found.contains(QStringLiteral("perfile")))
                             loopCombo->setCurrentData(static_cast<int>(ToolbarLoopMode::PerFile));
                         else if (found.contains(QStringLiteral("once")))
                             loopCombo->setCurrentData(static_cast<int>(ToolbarLoopMode::Once));
                         if (found.contains(QStringLiteral("nodeselect"))) noDeselect->setChecked(true);
                         if (found.contains(QStringLiteral("admin"))) asAdmin->setChecked(true);
                         if (found.contains(QStringLiteral("hidden"))) hidden->setChecked(true);
                         if (found.contains(QStringLiteral("keep"))) keep->setChecked(true);
                         syncingTextDirectives = false;
                     });

    auto* presetsButton = new QPushButton(QObject::tr("Presets"), &dialog);
    uistyle::setKind(presetsButton, "ghost");
    auto* presetsMenu = new QMenu(presetsButton);
    if (script)
    {
        const auto addPreset = [presetsMenu, inlineCodeEdit, scriptModeCombo](const QString& title,
                                                                               const QString& code) {
            QAction* action = presetsMenu->addAction(title);
            QObject::connect(action, &QAction::triggered, inlineCodeEdit,
                             [inlineCodeEdit, scriptModeCombo, code] {
                                 inlineCodeEdit->setPlainText(code);
                                 scriptModeCombo->setCurrentData(static_cast<int>(ToolbarScriptMode::Inline));
                             });
        };
        addPreset(QObject::tr("SHA256 to clipboard"),
                  QStringLiteral("local file = fc.focused()\nif file and not fc.fs.is_dir(file) then\n    local hash = fc.hash(file, \"sha256\")\n    fc.clipboard.set(hash)\n    fc.ui.notify(\"SHA256 copied\", hash)\nend"));
        addPreset(QObject::tr("SHA256 Markdown in target folder"),
                  QStringLiteral("local files = fc.selection()\nlocal prog = fc.ui.progress(\"Calculating SHA256...\", #files)\nlocal lines = { \"| File | Size | SHA256 |\", \"| :--- | ---: | :--- |\" }\nfor _, path in ipairs(files) do\n    if not fc.fs.is_dir(path) then\n        if prog:is_canceled() then break end\n        local name = fc.path.name(path)\n        local hash = fc.hash(path, \"sha256\")\n        table.insert(lines, string.format(\"| %s | %d | `%s` |\", name, fc.fs.size(path), hash))\n        prog:step(name)\n    end\nend\nprog:close()\nlocal out = fc.path.join(fc.dest_path(), \"hashes.md\")\nfc.fs.write_text(out, table.concat(lines, \"\\n\"))\nfc.refresh(\"dest\")"));
        addPreset(QObject::tr("Move files into same-named folders"),
                  QStringLiteral("for _, path in ipairs(fc.selection()) do\n    if not fc.fs.is_dir(path) then\n        local target = fc.path.join(fc.path.dir(path), fc.path.stem(path))\n        fc.fs.mkdir(target)\n        fc.fs.move(path, fc.path.join(target, fc.path.name(path)))\n    end\nend\nfc.refresh(\"source\")"));
    }
    else
    {
        QAction* powershell = presetsMenu->addAction(QObject::tr("Open PowerShell here"));
        QObject::connect(powershell, &QAction::triggered, &dialog, [commandEdit, argumentsEdit] {
            const QString pwsh = QStandardPaths::findExecutable(QStringLiteral("pwsh.exe"));
            const QString powershellPath = pwsh.isEmpty() ? QStringLiteral("powershell.exe") : pwsh;
            commandEdit->setText(powershellPath);
            argumentsEdit->setPlainText(QStringLiteral("-NoExit\n-Command\nSet-Location -LiteralPath '%P'"));
        });
        QAction* archive = presetsMenu->addAction(QObject::tr("Archive each selected file with 7-Zip"));
        QObject::connect(archive, &QAction::triggered, &dialog,
                         [commandEdit, argumentsEdit, loopCombo, &dialog] {
                             QString path = QStandardPaths::findExecutable(QStringLiteral("7z.exe"));
                             if (path.isEmpty()) path = QStandardPaths::findExecutable(QStringLiteral("7za.exe"));
                             if (path.isEmpty())
                                 path = QFileDialog::getOpenFileName(
                                     &dialog, QObject::tr("Select 7-Zip"), QString(),
                                     QObject::tr("7-Zip executable (7z.exe 7za.exe);;All Files (*.*)"));
                             if (path.isEmpty())
                             {
                                 QMessageBox::information(
                                     &dialog, QObject::tr("Archive preset"),
                                     QObject::tr("Select a 7-Zip executable to use this preset."));
                                 return;
                             }
                             commandEdit->setText(path);
                             argumentsEdit->setPlainText(QStringLiteral("a\n{filepath}.7z\n{filepath}"));
                             loopCombo->setCurrentData(static_cast<int>(ToolbarLoopMode::PerFile));
                         });
    }
    presetsButton->setMenu(presetsMenu);

    const auto refreshPreview = [&, previewLabel, commandEdit, scriptPathEdit, scriptModeCombo, argumentsEdit,
                                 loopCombo, noDeselect, asAdmin, hidden, keep, workingDirEdit] {
        placeholders::Context context;
        if (contextProvider) context = contextProvider();
        if (script)
        {
            const int effectiveCount = context.selectedPaths.isEmpty()
                                           ? (context.cursorPath.isEmpty() ? 0 : 1)
                                           : context.selectedPaths.size();
            const ToolbarLoopMode mode = static_cast<ToolbarLoopMode>(loopCombo->currentData().toInt());
            int count = 1;
            if (mode == ToolbarLoopMode::PerFile)
                count = qMax(1, effectiveCount);
            else if (mode == ToolbarLoopMode::Auto)
                count = 1;
            const QString target = scriptModeCombo->currentData().toInt()
                                           == static_cast<int>(ToolbarScriptMode::Inline)
                                       ? QObject::tr("Inline Lua")
                                       : scriptPathEdit->text().trimmed();
            previewLabel->setText(
                QObject::tr("Preview: %1 call(s)\nScript: %2\nLua arguments are passed as separate values.")
                    .arg(count)
                    .arg(target.isEmpty() ? QObject::tr("(no path selected)") : target));
            return;
        }
        placeholders::LaunchOptions options;
        options.workingDirectory = workingDirEdit->text();
        options.runMode = runModeCombo->currentData().toInt();
        options.waitForExit = waitCheck->isChecked();
        options.throughShell = throughShellCheck->isChecked();
        options.closeShell = closeShellCheck->isChecked();
        options.loopMode = static_cast<placeholders::LoopMode>(loopCombo->currentData().toInt());
        if (noDeselect->isChecked()) options.directives.append(QStringLiteral("nodeselect"));
        if (asAdmin->isChecked()) options.directives.append(QStringLiteral("admin"));
        if (hidden->isChecked()) options.directives.append(QStringLiteral("hidden"));
        if (keep->isChecked()) options.directives.append(QStringLiteral("keep"));
        const QStringList args = argumentsEdit->toPlainText().split(u'\n', Qt::SkipEmptyParts);
        const placeholders::PreviewResult preview =
            placeholders::previewLaunch(commandEdit->text(), args, options, context);
        if (!preview.error.isEmpty())
        {
            previewLabel->setText(QObject::tr("Preview unavailable: %1").arg(preview.error));
        }
        else if (preview.invocations.isEmpty())
        {
            previewLabel->setText(
                QObject::tr("Preview: %1 call(s); no command is available.").arg(preview.invocationCount));
        }
        else
        {
            previewLabel->setText(QObject::tr("Preview: %1 call(s)\nFirst call: %2")
                                      .arg(preview.invocationCount)
                                      .arg(previewInvocationText(preview.invocations.first())));
        }
    };
    QObject::connect(argumentsEdit, &QPlainTextEdit::textChanged, &dialog, refreshPreview);
    QObject::connect(commandEdit, &QLineEdit::textChanged, &dialog, refreshPreview);
    QObject::connect(scriptPathEdit, &QLineEdit::textChanged, &dialog, refreshPreview);
    QObject::connect(scriptModeCombo, &uistyle::SegmentedControl::currentIndexChanged, &dialog, refreshPreview);
    QObject::connect(loopCombo, &uistyle::SegmentedControl::currentIndexChanged, &dialog, refreshPreview);
    QObject::connect(workingDirEdit, &QLineEdit::textChanged, &dialog, refreshPreview);
    QObject::connect(runModeCombo, &QComboBox::currentIndexChanged, &dialog, refreshPreview);
    QObject::connect(waitCheck, &QAbstractButton::toggled, &dialog, refreshPreview);
    QObject::connect(throughShellCheck, &QAbstractButton::toggled, &dialog, refreshPreview);
    QObject::connect(closeShellCheck, &QAbstractButton::toggled, &dialog, refreshPreview);
    for (uistyle::ToggleSwitch* check : {noDeselect, asAdmin, hidden, keep})
        QObject::connect(check, &QAbstractButton::toggled, &dialog, refreshPreview);

    // ------------------------------------------------------------------
    // Layout: header, sections, footer.
    // ------------------------------------------------------------------
    auto* rootLayout = new QVBoxLayout(&dialog);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);
    auto* content = new QWidget(&dialog);
    auto* body = new QVBoxLayout(content);
    body->setContentsMargins(20, 16, 20, 14);
    body->setSpacing(14);
    rootLayout->addWidget(content, 1);

    auto* header = new QVBoxLayout();
    header->setSpacing(3);
    header->addWidget(
        uistyle::makeLabel(script ? QObject::tr("Script button") : QObject::tr("Program button"), "title", content));
    header->addWidget(uistyle::makeLabel(
        script ? QObject::tr("Toolbar button · runs a Lua file or inline code")
               : QObject::tr("Toolbar button · launches a program with arguments"),
        "sub", content));
    body->addLayout(header);

    const auto makeSection = [&](const QString& title) {
        auto* section = new QVBoxLayout();
        section->setSpacing(8);
        section->addWidget(uistyle::makeLabel(title, "section", content));
        body->addLayout(section);
        return section;
    };
    const auto addField = [&](QVBoxLayout* section, const QString& text, QWidget* widget) {
        auto* box = new QVBoxLayout();
        box->setSpacing(5);
        box->addWidget(uistyle::makeLabel(text, "field", content));
        box->addWidget(widget);
        section->addLayout(box);
    };

    // Button identity.
    auto* identitySection = makeSection(QObject::tr("BUTTON"));
    {
        auto* row = new QHBoxLayout();
        row->setSpacing(10);
        auto* labelBox = new QVBoxLayout();
        labelBox->setSpacing(5);
        labelBox->addWidget(uistyle::makeLabel(QObject::tr("Label"), "field", content));
        labelBox->addWidget(labelEdit);
        auto* hotkeyBox = new QVBoxLayout();
        hotkeyBox->setSpacing(5);
        hotkeyBox->addWidget(uistyle::makeLabel(QObject::tr("Hotkey"), "field", content));
        hotkeyBox->addWidget(hotkeyEdit);
        row->addLayout(labelBox, 1);
        row->addLayout(hotkeyBox);
        identitySection->addLayout(row);
    }
    addField(identitySection, QObject::tr("Tooltip"), tooltipEdit);

    if (script)
    {
        auto* sourceSection = makeSection(QObject::tr("SCRIPT SOURCE"));
        auto* sourceHeader = new QHBoxLayout();
        sourceHeader->setSpacing(8);
        sourceHeader->addWidget(scriptModeCombo);
        sourceHeader->addStretch(1);
        sourceHeader->addWidget(presetsButton);
        sourceSection->addLayout(sourceHeader);
        sourceSection->addWidget(scriptStack);
        sourceSection->addWidget(uistyle::makeLabel(
            QObject::tr("Path to a .lua file; %P = active panel, %T = target panel."), "hint", content));
    }
    else
    {
        auto* commandSection = makeSection(QObject::tr("COMMAND"));
        auto* commandHeader = new QHBoxLayout();
        commandHeader->setSpacing(8);
        auto* commandBox = new QVBoxLayout();
        commandBox->setSpacing(5);
        commandBox->addWidget(uistyle::makeLabel(QObject::tr("Program"), "field", content));
        commandBox->addWidget(commandRow);
        commandHeader->addLayout(commandBox, 1);
        commandHeader->addWidget(presetsButton, 0, Qt::AlignBottom);
        commandSection->addLayout(commandHeader);
    }

    // Arguments + resolved preview.
    auto* argsSection = makeSection(QObject::tr("ARGUMENTS"));
    argsSection->addWidget(argsRow);
    auto* argsHint = uistyle::makeLabel(
        QObject::tr("One argument per line. {file} — file name, %P — active panel path."), "hint", content);
    argsHint->setWordWrap(true);
    argsSection->addWidget(argsHint);
    argsSection->addWidget(previewBox);

    // Run options.
    auto* runSection = makeSection(QObject::tr("RUN"));
    if (!script)
    {
        addField(runSection, QObject::tr("Run mode"), runModeCombo);
    }
    addField(runSection, QObject::tr("Repeat"), loopCombo);
    {
        auto* switches = new QGridLayout();
        switches->setHorizontalSpacing(18);
        switches->setVerticalSpacing(7);
        int cell = 0;
        for (uistyle::ToggleSwitch* toggle : {noDeselect, asAdmin, hidden, keep})
        {
            switches->addWidget(toggle, cell / 2, cell % 2);
            ++cell;
        }
        if (!script)
        {
            for (uistyle::ToggleSwitch* toggle : {waitCheck, throughShellCheck, closeShellCheck})
            {
                switches->addWidget(toggle, cell / 2, cell % 2);
                ++cell;
            }
        }
        runSection->addLayout(switches);
    }
    addField(runSection, QObject::tr("Working directory"), workingDirRow);

    // Icon.
    auto* iconSection = makeSection(QObject::tr("ICON"));
    {
        auto* iconRowLayout = new QHBoxLayout();
        iconRowLayout->setSpacing(8);
        iconRowLayout->addWidget(iconPreview);
        iconRowLayout->addWidget(iconEdit, 1);
        iconRowLayout->addWidget(iconIndexSpin);
        iconRowLayout->addWidget(pickIconButton);
        iconSection->addLayout(iconRowLayout);
    }

    // Footer with the primary action on the right.
    auto* footer = new QFrame(&dialog);
    footer->setObjectName(QStringLiteral("launchFooter"));
    auto* footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(20, 10, 20, 10);
    footerLayout->setSpacing(8);
    footerLayout->addWidget(uistyle::makeLabel(
        script ? QObject::tr("Lua runs inside FileCommander.") : QObject::tr("Arguments are passed without extra quoting."),
        "hint", footer));
    footerLayout->addStretch(1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, footer);
    if (QPushButton* okButton = buttons->button(QDialogButtonBox::Ok))
    {
        okButton->setText(QObject::tr("Save"));
        uistyle::setKind(okButton, "primary");
        okButton->setDefault(true);
    }
    if (QPushButton* cancelButton = buttons->button(QDialogButtonBox::Cancel))
    {
        uistyle::setKind(cancelButton, "ghost");
    }
    footerLayout->addWidget(buttons);
    rootLayout->addWidget(footer);

    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&dialog, commandEdit, script, scriptModeCombo] {
        if (!script && commandEdit->text().trimmed().isEmpty())
        {
            QMessageBox::warning(&dialog, QObject::tr("Program Button"), QObject::tr("A command is required."));
            return;
        }
        Q_UNUSED(scriptModeCombo);
        dialog.accept();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    // Widgets of the inactive branch are parented to the dialog but never added
    // to the layout; hide them so they do not float at (0, 0) over the dialog.
    if (script)
    {
        commandRow->hide();
        runModeCombo->hide();
        waitCheck->hide();
        throughShellCheck->hide();
        closeShellCheck->hide();
    }
    else
    {
        scriptModeCombo->hide();
        scriptStack->hide();
    }
    refreshPreview();
    auto* previewTimer = new QTimer(&dialog);
    previewTimer->setInterval(250);
    QObject::connect(previewTimer, &QTimer::timeout, &dialog, [&dialog, refreshPreview, previewTimer] {
        if (dialog.isVisible()) refreshPreview();
        else previewTimer->stop();
    });
    previewTimer->start();

    if (runModelessEditor(dialogStorage) == nullptr) return false;
    QStringList textualDirectives;
    QString commandValue = commandEdit->text().trimmed();
    if (!script) normalizeTextDirectives(commandValue, textualDirectives);
    QStringList argumentValues = argumentsEdit->toPlainText().split(u'\n', Qt::SkipEmptyParts);
    for (QString& argument : argumentValues) normalizeTextDirectives(argument, textualDirectives);
    QString directoryValue = workingDirEdit->text().trimmed();
    normalizeTextDirectives(directoryValue, textualDirectives);
    for (const QString& directive : textualDirectives)
    {
        if (directive == QStringLiteral("perfile"))
            loopCombo->setCurrentData(static_cast<int>(ToolbarLoopMode::PerFile));
        else if (directive == QStringLiteral("once"))
            loopCombo->setCurrentData(static_cast<int>(ToolbarLoopMode::Once));
        else if (directive == QStringLiteral("nodeselect")) noDeselect->setChecked(true);
        else if (directive == QStringLiteral("admin")) asAdmin->setChecked(true);
        else if (directive == QStringLiteral("hidden")) hidden->setChecked(true);
        else if (directive == QStringLiteral("keep")) keep->setChecked(true);
    }
    def.type = script ? ToolbarButtonType::Script : ToolbarButtonType::Program;
    def.label = labelEdit->text().trimmed();
    if (script)
    {
        def.scriptMode = static_cast<ToolbarScriptMode>(scriptModeCombo->currentData().toInt());
        def.scriptPath = scriptPathEdit->text().trimmed();
        def.inlineCode = inlineCodeEdit->toPlainText();
        def.command = def.scriptPath;
    }
    else
    {
        def.command = commandValue;
        def.runMode = runModeCombo->currentData().toInt();
        def.waitForExit = waitCheck->isChecked();
        def.throughShell = throughShellCheck->isChecked();
        def.closeShell = closeShellCheck->isChecked();
    }
    def.arguments = argumentValues;
    def.workingDirectory = directoryValue;
    def.loopMode = static_cast<ToolbarLoopMode>(loopCombo->currentData().toInt());
    def.directives.clear();
    if (def.loopMode == ToolbarLoopMode::PerFile) def.directives.append(QStringLiteral("perfile"));
    else if (def.loopMode == ToolbarLoopMode::Once) def.directives.append(QStringLiteral("once"));
    if (noDeselect->isChecked()) def.directives.append(QStringLiteral("nodeselect"));
    if (asAdmin->isChecked()) def.directives.append(QStringLiteral("admin"));
    if (hidden->isChecked()) def.directives.append(QStringLiteral("hidden"));
    if (keep->isChecked()) def.directives.append(QStringLiteral("keep"));
    def.iconPath = iconEdit->text().trimmed();
    def.iconIndex = iconIndexSpin->value();
    def.shortcut = hotkeyEdit->keySequence().toString();
    def.tooltip = tooltipEdit->text().trimmed();
    delete dialogStorage;
    return true;
}

constexpr int toolbarPosRole = Qt::UserRole + 10;
constexpr int toolbarDynamicRole = Qt::UserRole + 11;
constexpr int toolbarVisibleRole = Qt::UserRole + 12;
constexpr int buttonTypeRole = Qt::UserRole + 21;
constexpr int buttonSubRole = Qt::UserRole + 22;
constexpr int buttonShortcutRole = Qt::UserRole + 23;
constexpr int buttonLabelRole = Qt::UserRole + 24;
constexpr int buttonIconRole = Qt::UserRole + 25;

QString toolbarPositionLabel(const ToolbarDef& def)
{
    if (def.dynamicDrives)
    {
        return ToolbarEditorDialog::tr("Dynamic");
    }
    const QString pos = def.position;
    if (pos == QStringLiteral("bottom"))
    {
        return ToolbarEditorDialog::tr("Bottom");
    }
    if (pos == QStringLiteral("left"))
    {
        return ToolbarEditorDialog::tr("Left");
    }
    if (pos == QStringLiteral("right"))
    {
        return ToolbarEditorDialog::tr("Right");
    }
    if (pos == QStringLiteral("middle"))
    {
        return ToolbarEditorDialog::tr("Between panels");
    }
    return ToolbarEditorDialog::tr("Top");
}

QString buttonMainLabel(const ToolbarButtonDef& def)
{
    switch (def.type)
    {
    case ToolbarButtonType::Action:
        return !def.label.isEmpty() ? def.label
                                    : (!def.id.isEmpty() ? def.id : ToolbarEditorDialog::tr("(no id)"));
    case ToolbarButtonType::Program:
        return !def.label.isEmpty()
                   ? def.label
                   : (!def.command.isEmpty() ? QFileInfo(def.command).fileName()
                                             : ToolbarEditorDialog::tr("(no command)"));
    case ToolbarButtonType::Script:
        return !def.label.isEmpty()
                   ? def.label
                   : (!def.command.isEmpty() ? QFileInfo(def.command).fileName()
                                             : ToolbarEditorDialog::tr("(no script)"));
    case ToolbarButtonType::Submenu:
        return !def.label.isEmpty() ? def.label : ToolbarEditorDialog::tr("Submenu");
    case ToolbarButtonType::Separator:
        break;
    }
    return {};
}

QString buttonSubtitle(const ToolbarButtonDef& def)
{
    switch (def.type)
    {
    case ToolbarButtonType::Action:
    {
        QString sub = def.id;
        if (!def.parameters.isEmpty())
        {
            sub += QStringLiteral(" · ") + def.parameters.join(u' ');
        }
        return sub;
    }
    case ToolbarButtonType::Program:
    {
        QString sub = def.command;
        if (!def.arguments.isEmpty())
        {
            if (!sub.isEmpty())
            {
                sub += u' ';
            }
            sub += def.arguments.join(u' ');
        }
        return sub;
    }
    case ToolbarButtonType::Script:
        if (def.scriptMode == ToolbarScriptMode::Inline)
        {
            const int lines =
                def.inlineCode.isEmpty() ? 0 : static_cast<int>(def.inlineCode.count(u'\n')) + 1;
            return ToolbarEditorDialog::tr("inline Lua · %n line(s)", nullptr, lines);
        }
        return !def.scriptPath.isEmpty() ? def.scriptPath : def.command;
    case ToolbarButtonType::Submenu:
        return ToolbarEditorDialog::tr("%n button(s)", nullptr, static_cast<int>(def.children.size()));
    case ToolbarButtonType::Separator:
        break;
    }
    return {};
}

QIcon toolbarButtonIcon(const ToolbarButtonDef& def)
{
    if (!def.iconPath.isEmpty())
    {
        const QIcon icon = win::loadLibraryIcon(resolvedIconPath(def.iconPath), def.iconIndex, 24);
        if (!icon.isNull())
        {
            return icon;
        }
    }
    if (def.type == ToolbarButtonType::Action)
    {
        return actionIcons::resolvedActionIcon(def.id);
    }
    return {};
}

class ToolbarListDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        Q_UNUSED(option);
        Q_UNUSED(index);
        return {160, 46};
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        painter->save();
        const uistyle::Tokens t = uistyle::tokens();
        const QRect r = option.rect.adjusted(0, 1, 0, -1);
        const bool selected = (option.state & QStyle::State_Selected) != 0;
        const bool hovered = (option.state & QStyle::State_MouseOver) != 0;
        if (selected)
        {
            painter->setPen(Qt::NoPen);
            painter->setBrush(t.accentSoft);
            painter->drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 5.0, 5.0);
            painter->fillRect(QRect(r.left() + 1, r.top() + 6, 2, r.height() - 12), t.accent);
        }
        else if (hovered)
        {
            painter->setPen(Qt::NoPen);
            painter->setBrush(t.raised);
            painter->drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 5.0, 5.0);
        }
        const bool visible = index.data(toolbarVisibleRole).toBool();
        const QRectF tile(r.left() + 10, r.center().y() - 11.0, 26.0, 22.0);
        painter->setPen(QPen(t.lineSoft, 1.0));
        painter->setBrush(t.sunken);
        painter->drawRoundedRect(tile, 4.0, 4.0);
        painter->setPen(Qt::NoPen);
        for (int bar = 0; bar < 3; ++bar)
        {
            const QRectF segment(tile.left() + 6.0 + bar * 5.0, tile.center().y() - 4.0, 3.0, 8.0);
            painter->setBrush((selected && visible) ? t.accent : t.text3);
            painter->drawRoundedRect(segment, 1.0, 1.0);
        }
        QFont mainFont = option.font;
        QFont smallFont = option.font;
        smallFont.setPointSizeF(std::max(7.0, smallFont.pointSizeF() - 1.0));
        const QFontMetrics fm(mainFont);
        const QFontMetrics sfm(smallFont);
        const int tx = static_cast<int>(tile.right()) + 9;
        const int tw = std::max(0, r.right() - tx - 6);
        QString sub = index.data(toolbarPosRole).toString();
        if (!visible)
        {
            sub += QStringLiteral(" · ") + ToolbarEditorDialog::tr("hidden");
        }
        const int total = fm.height() + sfm.height() + 1;
        const int top = r.top() + std::max(0, (r.height() - total) / 2);
        painter->setFont(mainFont);
        painter->setPen(t.text);
        painter->drawText(QRect(tx, top, tw, fm.height()), Qt::AlignVCenter | Qt::AlignLeft,
                          fm.elidedText(index.data(Qt::DisplayRole).toString(), Qt::ElideRight, tw));
        painter->setFont(smallFont);
        painter->setPen(t.text3);
        painter->drawText(QRect(tx, top + fm.height() + 1, tw, sfm.height()), Qt::AlignVCenter | Qt::AlignLeft,
                          sfm.elidedText(sub, Qt::ElideRight, tw));
        painter->restore();
    }
};

class ButtonListDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        Q_UNUSED(option);
        const int type = index.data(buttonTypeRole).toInt();
        return {220, type == static_cast<int>(ToolbarButtonType::Separator) ? 26 : 46};
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        const uistyle::Tokens t = uistyle::tokens();
        const QRect r = option.rect.adjusted(0, 1, 0, -1);
        const bool selected = (option.state & QStyle::State_Selected) != 0;
        const bool hovered = (option.state & QStyle::State_MouseOver) != 0;
        if (selected)
        {
            painter->setPen(Qt::NoPen);
            painter->setBrush(t.accentSoft);
            painter->drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 5.0, 5.0);
            painter->fillRect(QRect(r.left() + 1, r.top() + 6, 2, r.height() - 12), t.accent);
        }
        else if (hovered)
        {
            painter->setPen(Qt::NoPen);
            painter->setBrush(t.raised);
            painter->drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 5.0, 5.0);
        }
        const auto type = static_cast<ToolbarButtonType>(index.data(buttonTypeRole).toInt());
        QFont mainFont = option.font;
        QFont smallFont = option.font;
        smallFont.setPointSizeF(std::max(7.0, smallFont.pointSizeF() - 1.0));
        QFont monoFont = smallFont;
        monoFont.setFamilies({QStringLiteral("Cascadia Mono"), QStringLiteral("Consolas"),
                              QStringLiteral("Courier New")});
        monoFont.setStyleHint(QFont::Monospace);
        const QFontMetrics fm(mainFont);
        const QFontMetrics sfm(smallFont);
        if (type == ToolbarButtonType::Separator)
        {
            const QString text = index.data(Qt::DisplayRole).toString();
            const int tw = sfm.horizontalAdvance(text) + 14;
            const int cy = r.center().y();
            const int mid = r.center().x();
            painter->setPen(Qt::NoPen);
            painter->setBrush(t.lineSoft);
            painter->fillRect(QRect(r.left() + 12, cy, std::max(0, mid - tw / 2 - r.left() - 12), 1), t.lineSoft);
            painter->fillRect(QRect(mid + tw / 2, cy, std::max(0, r.right() - 12 - mid - tw / 2), 1), t.lineSoft);
            painter->setFont(smallFont);
            painter->setPen(t.text3);
            painter->drawText(QRect(mid - tw / 2, r.top(), tw, r.height()), Qt::AlignCenter, text);
            painter->restore();
            return;
        }
        const int cy = r.center().y();
        // Drag grip (6 dots).
        painter->setPen(Qt::NoPen);
        painter->setBrush(uistyle::withAlpha(t.text3, 140));
        for (int row = -1; row <= 1; ++row)
        {
            for (int col = 0; col < 2; ++col)
            {
                painter->drawEllipse(QPointF(r.left() + 8.0 + col * 4.0, cy + row * 4.0), 1.1, 1.1);
            }
        }
        // Icon tile with a per-type fallback glyph.
        const QRect tile(r.left() + 22, cy - 13, 26, 26);
        painter->setPen(QPen(t.lineSoft, 1.0));
        painter->setBrush(t.raised);
        painter->drawRoundedRect(QRectF(tile).adjusted(0.5, 0.5, -0.5, -0.5), 5.0, 5.0);
        const QIcon icon = index.data(buttonIconRole).value<QIcon>();
        if (!icon.isNull())
        {
            icon.paint(painter, QRect(tile.left() + 5, tile.top() + 5, 16, 16));
        }
        else if (type == ToolbarButtonType::Script)
        {
            QPainterPath play;
            const qreal tx = tile.left() + 10.5;
            const qreal ty = tile.top();
            play.moveTo(tx, ty + 8.0);
            play.lineTo(tx, ty + 18.0);
            play.lineTo(tx + 7.5, ty + 13.0);
            play.closeSubpath();
            painter->setPen(Qt::NoPen);
            painter->setBrush(t.warn);
            painter->drawPath(play);
        }
        else if (type == ToolbarButtonType::Program)
        {
            painter->setPen(QPen(t.text2, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->setBrush(Qt::NoBrush);
            painter->drawPolyline(QPolygonF({QPointF(tile.left() + 8.0, tile.top() + 9.0),
                                             QPointF(tile.left() + 12.0, tile.top() + 13.0),
                                             QPointF(tile.left() + 8.0, tile.top() + 17.0)}));
            painter->drawLine(QPointF(tile.left() + 13.5, tile.top() + 17.0),
                              QPointF(tile.left() + 18.0, tile.top() + 17.0));
        }
        else if (type == ToolbarButtonType::Submenu)
        {
            painter->setPen(QPen(t.text2, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->setBrush(Qt::NoBrush);
            painter->drawPolyline(QPolygonF({QPointF(tile.left() + 10.5, tile.top() + 10.0),
                                             QPointF(tile.left() + 15.0, tile.top() + 13.5),
                                             QPointF(tile.left() + 10.5, tile.top() + 17.0)}));
        }
        else
        {
            painter->setPen(QPen(t.text2, 1.4));
            painter->setBrush(Qt::NoBrush);
            painter->drawEllipse(QRectF(tile.left() + 8.5, tile.top() + 8.5, 9.0, 9.0));
        }
        // Chips right-aligned: shortcut, then type.
        int right = r.right() - 6;
        const QString shortcut = index.data(buttonShortcutRole).toString();
        if (!shortcut.isEmpty())
        {
            const int w = sfm.horizontalAdvance(shortcut) + 12;
            const QRect chip(right - w, cy - 8, w, 17);
            painter->setPen(QPen(t.lineSoft, 1.0));
            painter->setBrush(t.raised);
            painter->drawRoundedRect(QRectF(chip).adjusted(0.5, 0.5, -0.5, -0.5), 3.0, 3.0);
            painter->setFont(smallFont);
            painter->setPen(t.text2);
            painter->drawText(chip, Qt::AlignCenter, shortcut);
            right = chip.left() - 6;
        }
        QString typeText;
        QColor typeColor;
        QColor typeBg;
        bool typeBorder = false;
        switch (type)
        {
        case ToolbarButtonType::Action:
            typeText = ToolbarEditorDialog::tr("Action");
            typeColor = t.accent;
            typeBg = t.accentSoft;
            break;
        case ToolbarButtonType::Program:
            typeText = ToolbarEditorDialog::tr("Program");
            typeColor = t.ok;
            typeBg = uistyle::withAlpha(t.ok, 36);
            break;
        case ToolbarButtonType::Script:
            typeText = ToolbarEditorDialog::tr("Script");
            typeColor = t.warn;
            typeBg = uistyle::withAlpha(t.warn, 40);
            break;
        case ToolbarButtonType::Submenu:
            typeText = ToolbarEditorDialog::tr("Submenu");
            typeColor = t.text2;
            typeBg = t.raised;
            typeBorder = true;
            break;
        case ToolbarButtonType::Separator:
            break;
        }
        if (!typeText.isEmpty())
        {
            const int w = sfm.horizontalAdvance(typeText) + 12;
            const QRect chip(right - w, cy - 8, w, 17);
            painter->setPen(typeBorder ? QPen(t.lineSoft, 1.0) : QPen(Qt::NoPen));
            painter->setBrush(typeBg);
            painter->drawRoundedRect(
                QRectF(chip).adjusted(typeBorder ? 0.5 : 0.0, typeBorder ? 0.5 : 0.0, -0.5, -0.5), 3.0, 3.0);
            painter->setFont(smallFont);
            painter->setPen(typeColor);
            painter->drawText(chip, Qt::AlignCenter, typeText);
            right = chip.left() - 8;
        }
        // Main + sub lines.
        const int tx = tile.right() + 9;
        const int tw = std::max(0, right - tx);
        const QString main = index.data(buttonLabelRole).toString();
        const QString sub = index.data(buttonSubRole).toString();
        if (sub.isEmpty())
        {
            painter->setFont(mainFont);
            painter->setPen(t.text);
            painter->drawText(QRect(tx, r.top(), tw, r.height()), Qt::AlignVCenter | Qt::AlignLeft,
                              fm.elidedText(main, Qt::ElideRight, tw));
        }
        else
        {
            const int total = fm.height() + sfm.height() + 1;
            const int top = r.top() + std::max(0, (r.height() - total) / 2);
            painter->setFont(mainFont);
            painter->setPen(t.text);
            painter->drawText(QRect(tx, top, tw, fm.height()), Qt::AlignVCenter | Qt::AlignLeft,
                              fm.elidedText(main, Qt::ElideRight, tw));
            painter->setFont(monoFont);
            painter->setPen(t.text3);
            painter->drawText(QRect(tx, top + fm.height() + 1, tw, sfm.height()), Qt::AlignVCenter | Qt::AlignLeft,
                              sfm.elidedText(sub, Qt::ElideRight, tw));
        }
        painter->restore();
    }
};

}  // namespace

ToolbarEditorDialog::ToolbarEditorDialog(const QStringList& knownActionIds, QWidget* parent,
                                         const QHash<QString, QString>& actionCategories)
    : QDialog(parent), m_knownActionIds(knownActionIds), m_knownActionCategories(actionCategories)
{
    setWindowTitle(tr("Toolbar Editor"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    buildUi();

    const ToolbarConfigLoadResult loaded = loadToolbarConfig();
    m_toolbars = loaded.definitions;
    m_toolbarConfigValid = loaded.valid;
    m_currentIndex = m_toolbars.isEmpty() ? -1 : 0;
    if (!m_toolbarConfigValid)
    {
        QMessageBox::warning(this, tr("Toolbar Editor"), loaded.error);
    }
    refreshToolbarList();
    m_previewEnabled = m_toolbarConfigValid;
    resize(1080, 660);
}

void ToolbarEditorDialog::setContextProvider(ContextProvider provider)
{
    m_contextProvider = std::move(provider);
}

void ToolbarEditorDialog::buildUi()
{
    uistyle::applyStyle(this);
    const uistyle::Tokens t = uistyle::tokens();
    QString extra = QStringLiteral(
        "#edToolbarList, #edButtonList { background-color: transparent; border: none; border-radius: 0; }"
        "#edToolbarList::item, #edButtonList::item { padding: 0; border-radius: 0; }"
        "#edPreview { background-color: %SUNKEN%; border: 1px solid %LINESOFT%; border-radius: 7px; }"
        "#edPreview QLabel { color: %TEXT3%; }"
        "#edPreview QToolButton { background-color: transparent; border-color: transparent; padding: 0; }"
        "#edPreview QToolButton:hover { background-color: %RAISED%; border-color: %LINESOFT%; }"
        "#edFooter { background-color: %CHROME%; border-top: 1px solid %LINESOFT%; }"
        "#edCount { color: %TEXT2%; background-color: %RAISED%; border-radius: 4px; padding: 1px 6px; }"
        "QPushButton[kind=\"ghost\"] { padding: 4px 7px; }"
        "QComboBox#edButtonSize { min-height: 20px; }");
    extra.replace(QStringLiteral("%SUNKEN%"), t.sunken.name());
    extra.replace(QStringLiteral("%LINESOFT%"), t.lineSoft.name());
    extra.replace(QStringLiteral("%TEXT3%"), t.text3.name());
    extra.replace(QStringLiteral("%TEXT2%"), t.text2.name());
    extra.replace(QStringLiteral("%CHROME%"), t.chrome.name());
    extra.replace(QStringLiteral("%RAISED%"), t.raised.name());
    setStyleSheet(styleSheet() + extra);

    auto* outerLayout = new QVBoxLayout(this);
    outerLayout->setContentsMargins(0, 0, 0, 0);
    outerLayout->setSpacing(0);

    auto* content = new QWidget(this);
    auto* columns = new QHBoxLayout(content);
    columns->setContentsMargins(0, 0, 0, 0);
    columns->setSpacing(0);
    outerLayout->addWidget(content, 1);

    const auto makeDivider = [content, &t]() {
        auto* divider = new QFrame(content);
        divider->setFixedWidth(1);
        divider->setStyleSheet(
            QStringLiteral("background-color: %1; border: none;").arg(t.lineSoft.name()));
        return divider;
    };

    // ------------------------------------------------------------------
    // Left column: toolbar list.
    // ------------------------------------------------------------------
    auto* left = new QWidget(content);
    left->setFixedWidth(236);
    auto* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(14, 14, 14, 14);
    leftLayout->setSpacing(8);

    auto* toolsHeader = new QHBoxLayout();
    toolsHeader->setSpacing(6);
    toolsHeader->addWidget(uistyle::makeLabel(tr("TOOLBARS"), "section", left));
    toolsHeader->addStretch(1);
    auto* toolbarCountLabel = uistyle::makeLabel(QString::number(m_toolbars.size()), "hint", left);
    toolbarCountLabel->setObjectName(QStringLiteral("edToolbarCount"));
    toolsHeader->addWidget(toolbarCountLabel);
    leftLayout->addLayout(toolsHeader);

    m_toolbarList = new QListWidget(left);
    m_toolbarList->setObjectName(QStringLiteral("edToolbarList"));
    m_toolbarList->setItemDelegate(new ToolbarListDelegate(m_toolbarList));
    m_toolbarList->setMouseTracking(true);
    m_toolbarList->viewport()->setAttribute(Qt::WA_Hover, true);
    m_toolbarList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_toolbarList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_toolbarList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_toolbarList->setAccessibleName(tr("Toolbars"));
    leftLayout->addWidget(m_toolbarList, 1);

    m_renameToolbarButton = uistyle::makeButton(tr("Rename"), "ghost", left);
    m_renameToolbarButton->setToolTip(tr("Rename the selected toolbar"));
    m_duplicateToolbarButton = uistyle::makeButton(tr("Copy"), "ghost", left);
    m_duplicateToolbarButton->setToolTip(tr("Duplicate the selected toolbar"));
    m_deleteToolbarButton = uistyle::makeButton(tr("Delete"), "ghost", left);
    m_deleteToolbarButton->setToolTip(tr("Delete the selected toolbar"));
    auto* toolbarActions = new QHBoxLayout();
    toolbarActions->setSpacing(2);
    toolbarActions->addWidget(m_renameToolbarButton);
    toolbarActions->addWidget(m_duplicateToolbarButton);
    toolbarActions->addWidget(m_deleteToolbarButton);
    toolbarActions->addStretch(1);
    leftLayout->addLayout(toolbarActions);

    auto* addToolbarButton = uistyle::makeButton(tr("New toolbar"), "soft", left);
    auto* addDriveBarButton = uistyle::makeButton(tr("Drive bar"), "", left);
    auto* addToolbarRow = new QHBoxLayout();
    addToolbarRow->setSpacing(6);
    addToolbarRow->addWidget(addToolbarButton, 1);
    addToolbarRow->addWidget(addDriveBarButton, 1);
    leftLayout->addLayout(addToolbarRow);

    auto* leftHint = uistyle::makeLabel(tr("Changes are written to toolbar.json after Save."), "hint", left);
    leftHint->setWordWrap(true);
    leftLayout->addWidget(leftHint);
    columns->addWidget(left);
    columns->addWidget(makeDivider());

    // ------------------------------------------------------------------
    // Center column: live preview + buttons of the selected toolbar.
    // ------------------------------------------------------------------
    auto* center = new QWidget(content);
    auto* centerLayout = new QVBoxLayout(center);
    centerLayout->setContentsMargins(16, 14, 16, 14);
    centerLayout->setSpacing(10);
    columns->addWidget(center, 1);

    auto* previewHeader = new QHBoxLayout();
    previewHeader->addWidget(uistyle::makeLabel(tr("PREVIEW"), "section", center));
    previewHeader->addStretch(1);
    previewHeader->addWidget(uistyle::makeLabel(tr("updates as you edit"), "hint", center));
    centerLayout->addLayout(previewHeader);

    m_previewFrame = new QFrame(center);
    m_previewFrame->setObjectName(QStringLiteral("edPreview"));
    m_previewFrame->setMinimumHeight(44);
    m_previewLayout = new QHBoxLayout(m_previewFrame);
    m_previewLayout->setContentsMargins(8, 6, 8, 6);
    m_previewLayout->setSpacing(2);
    centerLayout->addWidget(m_previewFrame);

    auto* buttonsHeader = new QHBoxLayout();
    buttonsHeader->setSpacing(8);
    buttonsHeader->addWidget(uistyle::makeLabel(tr("BUTTONS"), "section", center));
    auto* buttonCountLabel = uistyle::makeLabel(QStringLiteral("0"), "hint", center);
    buttonCountLabel->setObjectName(QStringLiteral("edButtonCount"));
    buttonsHeader->addWidget(buttonCountLabel);
    buttonsHeader->addStretch(1);
    m_buttonFilter = new QLineEdit(center);
    m_buttonFilter->setPlaceholderText(tr("Filter…"));
    m_buttonFilter->setToolTip(tr("Filter buttons by name, command, script or hotkey..."));
    m_buttonFilter->setAccessibleName(tr("Filter buttons"));
    m_buttonFilter->setClearButtonEnabled(true);
    m_buttonFilter->setMinimumWidth(120);
    m_buttonFilter->setMaximumWidth(200);
    m_buttonFilter->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    buttonsHeader->addWidget(m_buttonFilter, 1);
    m_addButton = uistyle::makeButton(tr("Add"), "soft", center);
    m_addButton->setToolTip(tr("Add a button to the selected toolbar"));
    m_addMenu = new QMenu(m_addButton);
    QAction* addActionItem = m_addMenu->addAction(tr("Action…"));
    QAction* addProgramItem = m_addMenu->addAction(tr("Program…"));
    QAction* addScriptItem = m_addMenu->addAction(tr("Script…"));
    QAction* addSeparatorItem = m_addMenu->addAction(tr("Separator"));
    QAction* addSubmenuItem = m_addMenu->addAction(tr("Submenu…"));
    connect(addActionItem, &QAction::triggered, this, [this] { addActionButton(); });
    connect(addProgramItem, &QAction::triggered, this, [this] { addProgramButton(); });
    connect(addScriptItem, &QAction::triggered, this, [this] { addScriptButton(); });
    connect(addSeparatorItem, &QAction::triggered, this, [this] {
        ToolbarButtonDef def;
        def.type = ToolbarButtonType::Separator;
        insertButton(def);
    });
    connect(addSubmenuItem, &QAction::triggered, this, [this] { addSubmenuButton(); });
    m_addButton->setMenu(m_addMenu);
    buttonsHeader->addWidget(m_addButton);
    centerLayout->addLayout(buttonsHeader);
    connect(m_buttonFilter, &QLineEdit::textChanged, this, [this](const QString&) { refreshButtonList(); });

    m_buttonList = new QListWidget(center);
    m_buttonList->setObjectName(QStringLiteral("edButtonList"));
    m_buttonList->setItemDelegate(new ButtonListDelegate(m_buttonList));
    m_buttonList->setMouseTracking(true);
    m_buttonList->viewport()->setAttribute(Qt::WA_Hover, true);
    m_buttonList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_buttonList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_buttonList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_buttonList->setDragDropMode(QAbstractItemView::InternalMove);
    m_buttonList->setDefaultDropAction(Qt::MoveAction);
    m_buttonList->setAccessibleName(tr("Buttons"));
    centerLayout->addWidget(m_buttonList, 1);
    connect(m_buttonList->model(), &QAbstractItemModel::rowsMoved, this,
            [this](const QModelIndex&, int, int, const QModelIndex&, int destRow) {
                reorderButtonsFromList(destRow);
            });

    m_editButtonButton = uistyle::makeButton(tr("Edit"), "ghost", center);
    m_editButtonButton->setToolTip(tr("Edit the selected button"));
    m_duplicateButtonButton = uistyle::makeButton(tr("Duplicate"), "ghost", center);
    m_duplicateButtonButton->setToolTip(tr("Duplicate the selected button"));
    m_deleteButtonButton = uistyle::makeButton(tr("Delete"), "ghost", center);
    m_deleteButtonButton->setToolTip(tr("Delete the selected button"));
    m_moveUpButton = uistyle::makeButton(tr("Move Up"), "ghost", center);
    m_moveDownButton = uistyle::makeButton(tr("Move Down"), "ghost", center);
    m_searchReplaceButton = uistyle::makeButton(tr("Search & Replace…"), "ghost", center);
    auto* actionBar = new QHBoxLayout();
    actionBar->setSpacing(2);
    actionBar->addWidget(m_editButtonButton);
    actionBar->addWidget(m_duplicateButtonButton);
    actionBar->addWidget(m_deleteButtonButton);
    actionBar->addSpacing(8);
    actionBar->addWidget(m_moveUpButton);
    actionBar->addWidget(m_moveDownButton);
    actionBar->addStretch(1);
    actionBar->addWidget(m_searchReplaceButton);
    centerLayout->addLayout(actionBar);

    auto* centerHint =
        uistyle::makeLabel(tr("Drag rows to reorder; double-click a row to edit it."), "hint", center);
    centerLayout->addWidget(centerHint);
    columns->addWidget(makeDivider());

    // ------------------------------------------------------------------
    // Right column: inspector for the selected toolbar.
    // ------------------------------------------------------------------
    auto* right = new QWidget(content);
    right->setFixedWidth(282);
    auto* rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(14, 14, 14, 14);
    rightLayout->setSpacing(10);
    columns->addWidget(right);

    rightLayout->addWidget(uistyle::makeLabel(tr("TOOLBAR SETTINGS"), "section", right));

    const auto addField = [right, rightLayout](const QString& text, QWidget* widget) {
        auto* box = new QVBoxLayout();
        box->setSpacing(5);
        box->addWidget(uistyle::makeLabel(text, "field", right));
        box->addWidget(widget);
        rightLayout->addLayout(box);
    };

    m_positionCombo = new uistyle::SegmentedControl(right);
    m_positionCombo->addOption(tr("Top"), QStringLiteral("top"));
    m_positionCombo->addOption(tr("Bottom"), QStringLiteral("bottom"));
    m_positionCombo->addOption(tr("Left"), QStringLiteral("left"));
    m_positionCombo->addOption(tr("Right"), QStringLiteral("right"));
    m_positionCombo->addOption(tr("Between"), QStringLiteral("middle"));
    m_positionCombo->setAccessibleName(tr("Position"));
    addField(tr("Position"), m_positionCombo);

    m_iconSizeCombo = new uistyle::SegmentedControl(right);
    m_iconSizeCombo->addOption(tr("Auto"), 0);
    m_iconSizeCombo->addOption(QStringLiteral("16"), 16);
    m_iconSizeCombo->addOption(QStringLiteral("24"), 24);
    m_iconSizeCombo->addOption(QStringLiteral("32"), 32);
    m_iconSizeCombo->addOption(QStringLiteral("48"), 48);
    m_iconSizeCombo->setAccessibleName(tr("Icon size"));
    addField(tr("Icon size"), m_iconSizeCombo);

    m_buttonSizeCombo = new QComboBox(right);
    m_buttonSizeCombo->setObjectName(QStringLiteral("edButtonSize"));
    m_buttonSizeCombo->addItem(tr("Auto"), 0);
    for (int size : {20, 24, 28, 32, 40, 48, 64})
    {
        m_buttonSizeCombo->addItem(QString::number(size), size);
    }
    m_buttonSizeCombo->setAccessibleName(tr("Button size"));
    addField(tr("Button size"), m_buttonSizeCombo);

    m_textModeCombo = new uistyle::SegmentedControl(right);
    m_textModeCombo->addOption(tr("Icon"), 0);
    m_textModeCombo->addOption(tr("Beside"), 1);
    m_textModeCombo->addOption(tr("Under"), 2);
    m_textModeCombo->setAccessibleName(tr("Labels"));
    addField(tr("Labels"), m_textModeCombo);

    rightLayout->addWidget(uistyle::makeLabel(tr("BEHAVIOR"), "section", right));
    m_visibleCheck = new uistyle::ToggleSwitch(tr("Show toolbar"), right);
    m_breakBeforeCheck = new uistyle::ToggleSwitch(tr("New row below previous bar"), right);
    m_flatCheck = new uistyle::ToggleSwitch(tr("Flat buttons"), right);
    m_reportErrorsCheck = new uistyle::ToggleSwitch(tr("Report launch failures"), right);
    m_movableCheck = new uistyle::ToggleSwitch(tr("Draggable"), right);
    m_floatableCheck = new uistyle::ToggleSwitch(tr("Detachable palette"), right);
    rightLayout->addWidget(m_visibleCheck);
    rightLayout->addWidget(m_breakBeforeCheck);
    rightLayout->addWidget(m_flatCheck);
    rightLayout->addWidget(m_reportErrorsCheck);
    rightLayout->addWidget(m_movableCheck);
    rightLayout->addWidget(m_floatableCheck);
    rightLayout->addStretch(1);

    rightLayout->addWidget(uistyle::makeLabel(tr("EXCHANGE"), "section", right));
    auto* importMenu = new QMenu(this);
    QAction* importTcAction = importMenu->addAction(tr("Total Commander .bar…"));
    QAction* importDcAction = importMenu->addAction(tr("Double Commander .toolbar…"));
    auto* importButton = uistyle::makeButton(tr("Import"), "ghost", right);
    importButton->setMenu(importMenu);
    auto* exportMenu = new QMenu(this);
    QAction* exportTcAction = exportMenu->addAction(tr("Total Commander .bar…"));
    QAction* exportDcAction = exportMenu->addAction(tr("Double Commander .toolbar…"));
    auto* exportButton = uistyle::makeButton(tr("Export"), "ghost", right);
    exportButton->setMenu(exportMenu);
    auto* exchangeRow = new QHBoxLayout();
    exchangeRow->setSpacing(4);
    exchangeRow->addWidget(importButton);
    exchangeRow->addWidget(exportButton);
    exchangeRow->addStretch(1);
    rightLayout->addLayout(exchangeRow);

    // ------------------------------------------------------------------
    // Footer.
    // ------------------------------------------------------------------
    auto* footer = new QFrame(this);
    footer->setObjectName(QStringLiteral("edFooter"));
    auto* footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(16, 10, 16, 10);
    footerLayout->setSpacing(8);
    footerLayout->addWidget(uistyle::makeLabel(tr("Toolbar preview updates while you edit."), "hint", footer));
    footerLayout->addStretch(1);
    auto* cancelButton = uistyle::makeButton(tr("Cancel"), "ghost", footer);
    auto* saveButton = uistyle::makeButton(tr("Save"), "primary", footer);
    saveButton->setDefault(true);
    footerLayout->addWidget(cancelButton);
    footerLayout->addWidget(saveButton);
    outerLayout->addWidget(footer);

    // ------------------------------------------------------------------
    // Connections.
    // ------------------------------------------------------------------
    connect(m_toolbarList, &QListWidget::currentRowChanged, this, [this](int row) {
        if (m_loading)
        {
            return;
        }
        commitSettings();
        m_currentIndex = row;
        loadSettingsForCurrent();
    });
    connect(m_positionCombo, &uistyle::SegmentedControl::currentIndexChanged, this, [this](int) { commitSettings(); });
    connect(m_iconSizeCombo, &uistyle::SegmentedControl::currentIndexChanged, this, [this](int) { commitSettings(); });
    connect(m_buttonSizeCombo, &QComboBox::currentIndexChanged, this, [this](int) { commitSettings(); });
    connect(m_textModeCombo, &uistyle::SegmentedControl::currentIndexChanged, this, [this](int) { commitSettings(); });
    connect(m_visibleCheck, &QAbstractButton::toggled, this, [this](bool) { commitSettings(); });
    connect(m_breakBeforeCheck, &QAbstractButton::toggled, this, [this](bool) { commitSettings(); });
    connect(m_flatCheck, &QAbstractButton::toggled, this, [this](bool) { commitSettings(); });
    connect(m_reportErrorsCheck, &QAbstractButton::toggled, this, [this](bool) { commitSettings(); });
    connect(m_movableCheck, &QAbstractButton::toggled, this, [this](bool) { commitSettings(); });
    connect(m_floatableCheck, &QAbstractButton::toggled, this, [this](bool) { commitSettings(); });

    connect(m_buttonList, &QListWidget::currentRowChanged, this, [this](int row) {
        const int toolbarIndex = currentToolbarIndex();
        const int count = toolbarIndex >= 0 ? m_toolbars.at(toolbarIndex).buttons.size() : 0;
        const int index = row >= 0 && m_buttonList->item(row) != nullptr
                              ? m_buttonList->item(row)->data(Qt::UserRole).toInt()
                              : -1;
        const bool hasSelection = index >= 0 && index < count;
        m_editButtonButton->setEnabled(hasSelection);
        m_deleteButtonButton->setEnabled(hasSelection);
        m_duplicateButtonButton->setEnabled(hasSelection);
        const bool canReorder = m_buttonFilter == nullptr || m_buttonFilter->text().trimmed().isEmpty();
        m_moveUpButton->setEnabled(hasSelection && canReorder && index > 0);
        m_moveDownButton->setEnabled(hasSelection && canReorder && index + 1 < count);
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
                QMessageBox::information(this, tr("Add Drive Bar"), tr("A drive bar toolbar already exists."));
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
        if (index < 0)
        {
            return;
        }
        const QString name = m_toolbars.at(index).name;
        const auto answer = QMessageBox::question(this, tr("Delete Toolbar"), tr("Delete toolbar \"%1\"?").arg(name));
        if (answer != QMessageBox::Yes)
        {
            return;
        }
        m_toolbars.removeAt(index);
        m_currentIndex = m_toolbars.isEmpty() ? -1 : qMin(index, m_toolbars.size() - 1);
        refreshToolbarList();
    });
    connect(m_renameToolbarButton, &QPushButton::clicked, this, [this] {
        const int index = currentToolbarIndex();
        if (index < 0)
        {
            return;
        }
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Rename Toolbar"), tr("Name:"), QLineEdit::Normal,
                                                   m_toolbars.at(index).name, &ok);
        if (!ok || name.trimmed().isEmpty())
        {
            return;
        }
        for (int i = 0; i < m_toolbars.size(); ++i)
        {
            if (i != index && m_toolbars.at(i).name.compare(name.trimmed(), Qt::CaseInsensitive) == 0)
            {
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
        if (index < 0)
        {
            return;
        }
        if (m_toolbars.at(index).dynamicDrives)
        {
            return; // a drive bar is unique; do not duplicate it
        }
        commitSettings();
        ToolbarDef copy = m_toolbars.at(index);
        for (ToolbarButtonDef& button : copy.buttons)
        {
            assignFreshUids(button);
        }
        copy.name = uniqueToolbarName(QStringLiteral("%1 %2").arg(copy.name, tr("Copy")));
        copy.breakBefore = true;
        m_toolbars.insert(index + 1, copy);
        m_currentIndex = index + 1;
        refreshToolbarList();
    });

    connect(m_editButtonButton, &QPushButton::clicked, this, [this] { editSelectedButton(); });
    connect(m_deleteButtonButton, &QPushButton::clicked, this, [this] { deleteSelectedButton(); });
    connect(m_duplicateButtonButton, &QPushButton::clicked, this, [this] { duplicateSelectedButton(); });
    connect(m_moveUpButton, &QPushButton::clicked, this, [this] { moveSelectedButton(-1); });
    connect(m_moveDownButton, &QPushButton::clicked, this, [this] { moveSelectedButton(1); });
    connect(m_searchReplaceButton, &QPushButton::clicked, this, [this] {
        const int index = currentToolbarIndex();
        if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives)
        {
            return;
        }
        commitSettings();
        QPointer<ToolbarEditorDialog> self(this);
        ToolbarDef working = m_toolbars.at(index);
        const int count = searchReplaceInToolbar(this, working);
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
            refreshButtonList();
            QMessageBox::information(this, tr("Search & Replace"), tr("%n replacement(s) made.", nullptr, count));
        }
    });
    auto* copyShortcut = new QShortcut(QKeySequence::Copy, m_buttonList);
    copyShortcut->setContext(Qt::WidgetShortcut);
    connect(copyShortcut, &QShortcut::activated, this, [this] {
        const int toolbarIndex = currentToolbarIndex();
        const int buttonIndex = selectedButtonIndex();
        if (toolbarIndex >= 0 && toolbarIndex < m_toolbars.size() && buttonIndex >= 0
            && buttonIndex < m_toolbars.at(toolbarIndex).buttons.size())
        {
            QApplication::clipboard()->setText(
                QString::fromUtf8(serializeToolbarButton(m_toolbars.at(toolbarIndex).buttons.at(buttonIndex))));
        }
    });
    auto* pasteShortcut = new QShortcut(QKeySequence::Paste, m_buttonList);
    pasteShortcut->setContext(Qt::WidgetShortcut);
    connect(pasteShortcut, &QShortcut::activated, this, [this] {
        ToolbarButtonDef pasted;
        QString error;
        if (!deserializeToolbarButton(QApplication::clipboard()->text().toUtf8(), &pasted, &error))
        {
            QMessageBox::warning(this, tr("Paste Button"),
                                 tr("The clipboard does not contain a valid toolbar button."));
            return;
        }
        assignFreshUids(pasted);
        insertButton(pasted);
    });

    // Exchange actions (kept as full menus instead of four loose buttons).
    connect(importTcAction, &QAction::triggered, this, [this] {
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
    connect(importDcAction, &QAction::triggered, this, [this] {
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
    connect(exportTcAction, &QAction::triggered, this, [this] {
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
    connect(exportDcAction, &QAction::triggered, this, [this] {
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

    // Save through the button itself rather than accepted(): whether a
    // Save-role button emits accepted() has varied, clicked() has not.
    connect(saveButton, &QPushButton::clicked, this, [this] {
        if (saveToFile())
        {
            accept();
        }
    });
    connect(cancelButton, &QPushButton::clicked, this, &QDialog::reject);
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
    if (QListWidgetItem* item = m_toolbarList != nullptr ? m_toolbarList->item(index) : nullptr)
    {
        item->setData(toolbarPosRole, toolbarPositionLabel(def));
        item->setData(toolbarDynamicRole, def.dynamicDrives);
        item->setData(toolbarVisibleRole, def.visible);
        if (m_toolbarList->viewport() != nullptr)
        {
            m_toolbarList->viewport()->update();
        }
    }
    rebuildPreview();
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
        m_positionCombo->setCurrentData(def.position.isEmpty() ? QStringLiteral("top") : def.position);
        m_iconSizeCombo->setCurrentData(def.iconSize);
        setComboData(m_buttonSizeCombo, def.buttonSize);
        m_textModeCombo->setCurrentData(def.textMode);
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
        auto* item = new QListWidgetItem(def.name.isEmpty() ? tr("(unnamed)") : def.name, m_toolbarList);
        item->setData(toolbarPosRole, toolbarPositionLabel(def));
        item->setData(toolbarDynamicRole, def.dynamicDrives);
        item->setData(toolbarVisibleRole, def.visible);
    }
    int row = m_currentIndex;
    if (!m_toolbars.isEmpty()) {
        row = qBound(0, row, static_cast<int>(m_toolbars.size()) - 1);
    } else {
        row = -1;
    }
    m_toolbarList->setCurrentRow(row);
    m_currentIndex = row;
    if (auto* countLabel = findChild<QLabel*>(QStringLiteral("edToolbarCount")))
    {
        countLabel->setText(QString::number(m_toolbars.size()));
    }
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
    int visibleCount = 0;
    if (hasToolbar && !isDynamic) {
        const QList<ToolbarButtonDef>& buttons = m_toolbars.at(index).buttons;
        for (int buttonIndex = 0; buttonIndex < buttons.size(); ++buttonIndex) {
            const ToolbarButtonDef& def = buttons.at(buttonIndex);
            if (m_buttonFilter != nullptr && !buttonMatchesFilter(def, m_buttonFilter->text().trimmed()))
            {
                continue;
            }
            auto* item = new QListWidgetItem(buttonDisplayText(def), m_buttonList);
            item->setData(Qt::UserRole, buttonIndex);
            item->setData(buttonTypeRole, static_cast<int>(def.type));
            item->setData(buttonLabelRole, buttonMainLabel(def));
            item->setData(buttonSubRole, buttonSubtitle(def));
            item->setData(buttonShortcutRole, def.shortcut);
            item->setData(buttonIconRole, QVariant::fromValue(toolbarButtonIcon(def)));
            ++visibleCount;
        }
    }
    if (auto* countLabel = findChild<QLabel*>(QStringLiteral("edButtonCount")))
    {
        countLabel->setText(QString::number(visibleCount));
    }
    const bool canEditButtons = hasToolbar && !isDynamic;
    if (m_addButton != nullptr)
    {
        m_addButton->setEnabled(canEditButtons);
    }
    if (m_addMenu != nullptr)
    {
        m_addMenu->setEnabled(canEditButtons);
    }
    m_searchReplaceButton->setEnabled(canEditButtons);
    const bool filtered = m_buttonFilter != nullptr && !m_buttonFilter->text().trimmed().isEmpty();
    m_buttonList->setDragDropMode(canEditButtons && !filtered ? QAbstractItemView::InternalMove
                                                             : QAbstractItemView::NoDragDrop);
    m_editButtonButton->setEnabled(false);
    m_deleteButtonButton->setEnabled(false);
    m_duplicateButtonButton->setEnabled(false);
    m_moveUpButton->setEnabled(false);
    m_moveDownButton->setEnabled(false);
    rebuildPreview();
    if (m_previewEnabled && !m_loading)
    {
        emit previewChanged(m_toolbars);
    }
}

void ToolbarEditorDialog::rebuildPreview()
{
    if (m_previewLayout == nullptr || m_previewFrame == nullptr)
    {
        return;
    }
    while (QLayoutItem* item = m_previewLayout->takeAt(0))
    {
        if (QWidget* widget = item->widget())
        {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    const int index = currentToolbarIndex();
    const auto emptyHint = [this](const QString& text) {
        m_previewLayout->addWidget(uistyle::makeLabel(text, "hint", m_previewFrame));
        m_previewLayout->addStretch(1);
    };
    if (index < 0 || index >= m_toolbars.size())
    {
        emptyHint(tr("Select a toolbar to preview it."));
        return;
    }
    const ToolbarDef& def = m_toolbars.at(index);
    if (def.dynamicDrives)
    {
        emptyHint(tr("Drive buttons are generated automatically."));
        return;
    }
    if (def.buttons.isEmpty())
    {
        emptyHint(tr("No buttons yet — use Add to insert one."));
        return;
    }
    const uistyle::Tokens t = uistyle::tokens();
    for (const ToolbarButtonDef& button : def.buttons)
    {
        if (button.type == ToolbarButtonType::Separator)
        {
            auto* line = new QFrame(m_previewFrame);
            line->setFixedSize(1, 18);
            line->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(t.line.name()));
            m_previewLayout->addSpacing(3);
            m_previewLayout->addWidget(line);
            m_previewLayout->addSpacing(3);
            if (button.separatorStyle == 2)
            {
                m_previewLayout->addSpacing(6);
            }
            continue;
        }
        auto* previewButton = new QToolButton(m_previewFrame);
        previewButton->setFixedSize(30, 30);
        previewButton->setIconSize(QSize(18, 18));
        previewButton->setFocusPolicy(Qt::NoFocus);
        previewButton->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        const QIcon icon = toolbarButtonIcon(button);
        if (!icon.isNull())
        {
            previewButton->setIcon(icon);
        }
        else if (button.type == ToolbarButtonType::Script)
        {
            previewButton->setText(QStringLiteral("{ }"));
        }
        else if (button.type == ToolbarButtonType::Program)
        {
            previewButton->setText(QStringLiteral(">_"));
        }
        else if (button.type == ToolbarButtonType::Submenu)
        {
            previewButton->setText(QString(QChar(0x25BE)));
        }
        else
        {
            previewButton->setText(QString(QChar(0x2022)));
        }
        const QString tip = !button.tooltip.isEmpty() ? button.tooltip
                            : !button.label.isEmpty() ? button.label
                            : button.type == ToolbarButtonType::Action ? button.id : button.command;
        previewButton->setToolTip(tip);
        m_previewLayout->addWidget(previewButton);
    }
    m_previewLayout->addStretch(1);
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
    const int row = selectedButtonIndex();
    const int insertAt = row >= 0 && row < toolbar.buttons.size() ? row + 1 : toolbar.buttons.size();
    ToolbarButtonDef inserted = def;
    if (inserted.uid.isEmpty()) inserted.uid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    toolbar.buttons.insert(insertAt, inserted);
    refreshButtonList();
    for (int visibleRow = 0; visibleRow < m_buttonList->count(); ++visibleRow)
        if (m_buttonList->item(visibleRow)->data(Qt::UserRole).toInt() == insertAt) m_buttonList->setCurrentRow(visibleRow);
}

int ToolbarEditorDialog::selectedButtonIndex() const
{
    const QListWidgetItem* item = m_buttonList != nullptr ? m_buttonList->currentItem() : nullptr;
    return item != nullptr ? item->data(Qt::UserRole).toInt() : -1;
}

bool ToolbarEditorDialog::editActionDef(ToolbarButtonDef& def)
{
    return editActionButton(this, def, m_knownActionIds, m_knownActionCategories);
}

bool ToolbarEditorDialog::editActionButton(QWidget* parent, ToolbarButtonDef& def,
                                           const QStringList& knownActionIds,
                                           const QHash<QString, QString>& actionCategories)
{
    auto* dialogStorage = new QDialog(parent);
    QDialog& dialog = *dialogStorage;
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
        const QString path = resolvedIconPath(iconEdit->text());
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
        picker.setSelection(resolvedIconPath(iconEdit->text()), iconIndexSpin->value());
        if (picker.exec() == QDialog::Accepted)
        {
            iconEdit->setText(SettingsDialog::iconPackStoragePath(picker.iconPath()));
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

    if (runModelessEditor(dialogStorage) == nullptr) {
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
    delete dialogStorage;
    return true;
}

#if 0 // Superseded by editLaunchButton; retained as a migration reference only.
bool legacyEditProgramButton(QWidget* parent, ToolbarButtonDef& def)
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
        const QString path = resolvedIconPath(iconEdit->text());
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
        picker.setSelection(resolvedIconPath(iconEdit->text()), iconIndexSpin->value());
        if (picker.exec() == QDialog::Accepted)
        {
            iconEdit->setText(SettingsDialog::iconPackStoragePath(picker.iconPath()));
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
#endif

bool ToolbarEditorDialog::editProgramButton(QWidget* parent, ToolbarButtonDef& def)
{
    return editProgramButton(parent, def, {});
}

bool ToolbarEditorDialog::editProgramButton(QWidget* parent, ToolbarButtonDef& def,
                                            const ContextProvider& contextProvider)
{
    return editLaunchButton(parent, def, contextProvider, false);
}

bool ToolbarEditorDialog::editSubmenuButton(QWidget* parent, ToolbarButtonDef& def,
                                            const QStringList& knownActionIds,
                                            const QHash<QString, QString>& actionCategories,
                                            const ContextProvider& contextProvider)
{
    auto* dialogStorage = new QDialog(parent);
    QDialog& dialog = *dialogStorage;
    dialog.setWindowTitle(tr("Submenu Button"));
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    auto* labelEdit = new QLineEdit(def.label, &dialog);
    auto* tooltipEdit = new QLineEdit(def.tooltip, &dialog);
    auto* hotkeyEdit = new QKeySequenceEdit(&dialog);
    hotkeyEdit->setKeySequence(QKeySequence(def.shortcut));
    auto* submenuModeCombo = new QComboBox(&dialog);
    submenuModeCombo->addItem(tr("Dropdown menu"), static_cast<int>(ToolbarSubmenuMode::Flyout));
    submenuModeCombo->addItem(tr("Nested toolbar"), static_cast<int>(ToolbarSubmenuMode::Subbar));
    submenuModeCombo->setCurrentIndex(submenuModeCombo->findData(static_cast<int>(def.submenuMode)));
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
        const QString path = resolvedIconPath(iconEdit->text());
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
        picker.setSelection(resolvedIconPath(iconEdit->text()), iconIndexSpin->value());
        if (picker.exec() == QDialog::Accepted)
        {
            iconEdit->setText(SettingsDialog::iconPackStoragePath(picker.iconPath()));
            iconIndexSpin->setValue(picker.iconIndex());
        }
    });

    // Nested buttons editor (recursive).
    QList<ToolbarButtonDef> children = def.children;
    auto* childrenFilter = new QLineEdit(&dialog);
    childrenFilter->setPlaceholderText(tr("Filter nested buttons..."));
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
    const auto refreshChildren = [&children, childrenList, childrenFilter, &childText](int selectIndex) {
        childrenList->clear();
        const QString filter = childrenFilter->text().trimmed();
        for (int i = 0; i < children.size(); ++i)
        {
            auto* listItem = new QListWidgetItem(childText(children.at(i)), childrenList);
            listItem->setData(Qt::UserRole, i);
            listItem->setHidden(!buttonMatchesFilter(children.at(i), filter));
        }
        for (int row = 0; row < childrenList->count(); ++row)
        {
            if (childrenList->item(row)->data(Qt::UserRole).toInt() == selectIndex && !childrenList->item(row)->isHidden())
            {
                childrenList->setCurrentRow(row);
                break;
            }
        }
    };
    connect(childrenFilter, &QLineEdit::textChanged, &dialog, [&refreshChildren, childrenList](const QString&) {
        const int selected = childrenList->currentItem() ? childrenList->currentItem()->data(Qt::UserRole).toInt() : -1;
        refreshChildren(selected);
    });
    refreshChildren(0);

    const auto editChildAt = [&dialog, &children, &refreshChildren, childrenList, &knownActionIds,
                              &actionCategories, &contextProvider](int row) {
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
            editProgramButton(&dialog, child, contextProvider);
            break;
        case ToolbarButtonType::Script:
            editScriptButton(&dialog, child, contextProvider);
            break;
        case ToolbarButtonType::Separator:
            editSeparatorButton(&dialog, child);
            break;
        case ToolbarButtonType::Submenu:
            editSubmenuButton(&dialog, child, knownActionIds, actionCategories, contextProvider);
            break;
        }
        refreshChildren(row);
    };
    const auto insertChild = [&children, &refreshChildren, childrenList](const ToolbarButtonDef& child) {
        const int row = childrenList->currentItem() ? childrenList->currentItem()->data(Qt::UserRole).toInt() : -1;
        const int insertAt = row >= 0 && row < children.size() ? row + 1 : children.size();
        ToolbarButtonDef inserted = child;
        if (inserted.uid.isEmpty()) inserted.uid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        children.insert(insertAt, inserted);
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
    auto* childrenWidget = new QWidget(&dialog);
    auto* childrenLayout = new QVBoxLayout(childrenWidget);
    childrenLayout->setContentsMargins(0, 0, 0, 0);
    childrenLayout->addWidget(childrenFilter);
    childrenLayout->addLayout(childrenRow);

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
    connect(addProgramChild, &QPushButton::clicked, &dialog, [insertChild, &dialog, &contextProvider] {
        ToolbarButtonDef child;
        child.type = ToolbarButtonType::Program;
        if (editProgramButton(&dialog, child, contextProvider))
        {
            insertChild(child);
        }
    });
    connect(addScriptChild, &QPushButton::clicked, &dialog, [insertChild, &dialog, &contextProvider] {
        ToolbarButtonDef child;
        child.type = ToolbarButtonType::Script;
        if (editScriptButton(&dialog, child, contextProvider))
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
    connect(addSubmenuChild, &QPushButton::clicked, &dialog, [insertChild, &dialog, &knownActionIds, &actionCategories, &contextProvider] {
        ToolbarButtonDef child;
        child.type = ToolbarButtonType::Submenu;
        if (editSubmenuButton(&dialog, child, knownActionIds, actionCategories, contextProvider))
        {
            insertChild(child);
        }
    });
    connect(editChildButton, &QPushButton::clicked, &dialog,
            [editChildAt, childrenList] { editChildAt(childrenList->currentItem() ? childrenList->currentItem()->data(Qt::UserRole).toInt() : -1); });
    connect(childrenList, &QListWidget::itemDoubleClicked, &dialog,
            [editChildAt](QListWidgetItem* item) { editChildAt(item->data(Qt::UserRole).toInt()); });
    connect(deleteChildButton, &QPushButton::clicked, &dialog, [&children, &refreshChildren, childrenList] {
        const int row = childrenList->currentItem() ? childrenList->currentItem()->data(Qt::UserRole).toInt() : -1;
        if (row < 0 || row >= children.size())
        {
            return;
        }
        children.removeAt(row);
        refreshChildren(row);
    });
    connect(moveChildUp, &QPushButton::clicked, &dialog, [&children, &refreshChildren, childrenList, childrenFilter] {
        if (!childrenFilter->text().trimmed().isEmpty()) return;
        const int row = childrenList->currentItem() ? childrenList->currentItem()->data(Qt::UserRole).toInt() : -1;
        if (row > 0 && row < children.size())
        {
            children.swapItemsAt(row, row - 1);
            refreshChildren(row - 1);
        }
    });
    connect(moveChildDown, &QPushButton::clicked, &dialog, [&children, &refreshChildren, childrenList, childrenFilter] {
        if (!childrenFilter->text().trimmed().isEmpty()) return;
        const int row = childrenList->currentItem() ? childrenList->currentItem()->data(Qt::UserRole).toInt() : -1;
        if (row >= 0 && row + 1 < children.size())
        {
            children.swapItemsAt(row, row + 1);
            refreshChildren(row + 1);
        }
    });

    auto* form = new QFormLayout(&dialog);
    form->addRow(tr("Label:"), labelEdit);
    form->addRow(tr("Icon:"), iconRow);
    form->addRow(tr("Display mode:"), submenuModeCombo);
    form->addRow(tr("Hotkey:"), hotkeyEdit);
    form->addRow(tr("Tooltip:"), tooltipEdit);
    form->addRow(tr("Buttons in submenu:"), childrenWidget);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (runModelessEditor(dialogStorage) == nullptr)
    {
        return false;
    }
    def.type = ToolbarButtonType::Submenu;
    def.label = labelEdit->text().trimmed();
    def.iconPath = iconEdit->text().trimmed();
    def.iconIndex = iconIndexSpin->value();
    def.submenuMode = static_cast<ToolbarSubmenuMode>(submenuModeCombo->currentData().toInt());
    def.shortcut = hotkeyEdit->keySequence().toString();
    def.tooltip = tooltipEdit->text().trimmed();
    def.children = children;
    delete dialogStorage;
    return true;
}

bool ToolbarEditorDialog::editSeparatorButton(QWidget* parent, ToolbarButtonDef& def)
{
    auto* dialogStorage = new QDialog(parent);
    QDialog& dialog = *dialogStorage;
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

    if (runModelessEditor(dialogStorage) == nullptr)
    {
        return false;
    }
    def.type = ToolbarButtonType::Separator;
    def.separatorStyle = styleCombo->currentData().toInt();
    delete dialogStorage;
    return true;
}

#if 0 // Superseded by editLaunchButton; retained as a migration reference only.
bool legacyEditScriptButton(QWidget* parent, ToolbarButtonDef& def)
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
        const QString path = resolvedIconPath(iconEdit->text());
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
        picker.setSelection(resolvedIconPath(iconEdit->text()), iconIndexSpin->value());
        if (picker.exec() == QDialog::Accepted)
        {
            iconEdit->setText(SettingsDialog::iconPackStoragePath(picker.iconPath()));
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
#endif

bool ToolbarEditorDialog::editScriptButton(QWidget* parent, ToolbarButtonDef& def)
{
    return editScriptButton(parent, def, {});
}

bool ToolbarEditorDialog::editScriptButton(QWidget* parent, ToolbarButtonDef& def,
                                            const ContextProvider& contextProvider)
{
    return editLaunchButton(parent, def, contextProvider, true);
}

int ToolbarEditorDialog::searchReplaceInToolbar(QWidget* parent, ToolbarDef& bar)
{
    auto* dialogStorage = new QDialog(parent);
    QDialog& dialog = *dialogStorage;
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

    if (runModelessEditor(dialogStorage) == nullptr)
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
    delete dialogStorage;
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
    if (editProgramButton(this, def, m_contextProvider)) {
        insertButton(def);
    }
}

void ToolbarEditorDialog::addScriptButton()
{
    ToolbarButtonDef def;
    def.type = ToolbarButtonType::Script;
    if (editScriptButton(this, def, m_contextProvider))
    {
        insertButton(def);
    }
}

void ToolbarEditorDialog::addSubmenuButton()
{
    ToolbarButtonDef def;
    def.type = ToolbarButtonType::Submenu;
    if (editSubmenuButton(this, def, m_knownActionIds, m_knownActionCategories, m_contextProvider)) {
        insertButton(def);
    }
}

void ToolbarEditorDialog::editSelectedButton()
{
    const int index = currentToolbarIndex();
    if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives) {
        return;
    }
    const int row = selectedButtonIndex();
    ToolbarDef& toolbar = m_toolbars[index];
    if (row < 0 || row >= toolbar.buttons.size()) {
        return;
    }
    const QString uid = toolbar.buttons.at(row).uid;
    ToolbarButtonDef def = toolbar.buttons.at(row);
    QPointer<ToolbarEditorDialog> self(this);
    bool changed = false;
    switch (def.type) {
    case ToolbarButtonType::Action:
        changed = editActionDef(def);
        break;
    case ToolbarButtonType::Program:
        changed = editProgramButton(this, def, m_contextProvider);
        break;
    case ToolbarButtonType::Script:
        changed = editScriptButton(this, def, m_contextProvider);
        break;
    case ToolbarButtonType::Submenu:
        changed = editSubmenuButton(this, def, m_knownActionIds, m_knownActionCategories, m_contextProvider);
        break;
    case ToolbarButtonType::Separator:
        changed = editSeparatorButton(this, def);
        break;
    }
    if (!self)
    {
        return;
    }
    if (changed)
    {
        for (ToolbarDef& bar : m_toolbars)
        {
            for (ToolbarButtonDef& candidate : bar.buttons)
            {
                if (candidate.uid == uid)
                {
                    candidate = def;
                }
            }
        }
    }
    refreshButtonList();
    for (int visibleRow = 0; visibleRow < m_buttonList->count(); ++visibleRow)
        if (m_buttonList->item(visibleRow)->data(Qt::UserRole).toInt() == row) m_buttonList->setCurrentRow(visibleRow);
}

void ToolbarEditorDialog::deleteSelectedButton()
{
    const int index = currentToolbarIndex();
    if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives) {
        return;
    }
    const int row = selectedButtonIndex();
    ToolbarDef& toolbar = m_toolbars[index];
    if (row < 0 || row >= toolbar.buttons.size()) {
        return;
    }
    toolbar.buttons.removeAt(row);
    refreshButtonList();
    if (!toolbar.buttons.isEmpty()) {
        for (int visibleRow = 0; visibleRow < m_buttonList->count(); ++visibleRow)
            if (m_buttonList->item(visibleRow)->data(Qt::UserRole).toInt() == qMin(row, toolbar.buttons.size() - 1)) m_buttonList->setCurrentRow(visibleRow);
    }
}

void ToolbarEditorDialog::duplicateSelectedButton()
{
    const int index = currentToolbarIndex();
    if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives)
    {
        return;
    }
    const int row = selectedButtonIndex();
    ToolbarDef& toolbar = m_toolbars[index];
    if (row < 0 || row >= toolbar.buttons.size())
    {
        return;
    }
    ToolbarButtonDef copy = toolbar.buttons.at(row);
    assignFreshUids(copy);
    toolbar.buttons.insert(row + 1, copy);
    refreshButtonList();
    for (int visibleRow = 0; visibleRow < m_buttonList->count(); ++visibleRow)
        if (m_buttonList->item(visibleRow)->data(Qt::UserRole).toInt() == row + 1) m_buttonList->setCurrentRow(visibleRow);
}

void ToolbarEditorDialog::reorderButtonsFromList(int destRow)
{
    if (m_buttonFilter != nullptr && !m_buttonFilter->text().trimmed().isEmpty()) return;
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
        const int original = qBound(0, destRow, toolbar.buttons.size() - 1);
        for (int visibleRow = 0; visibleRow < m_buttonList->count(); ++visibleRow)
            if (m_buttonList->item(visibleRow)->data(Qt::UserRole).toInt() == original) m_buttonList->setCurrentRow(visibleRow);
    }
}

void ToolbarEditorDialog::moveSelectedButton(int direction)
{
    const int index = currentToolbarIndex();
    if (index < 0 || index >= m_toolbars.size() || m_toolbars.at(index).dynamicDrives) {
        return;
    }
    const int row = selectedButtonIndex();
    ToolbarDef& toolbar = m_toolbars[index];
    const int target = row + direction;
    if (row < 0 || row >= toolbar.buttons.size() || target < 0 || target >= toolbar.buttons.size()) {
        return;
    }
    toolbar.buttons.swapItemsAt(row, target);
    refreshButtonList();
    for (int visibleRow = 0; visibleRow < m_buttonList->count(); ++visibleRow)
        if (m_buttonList->item(visibleRow)->data(Qt::UserRole).toInt() == target) m_buttonList->setCurrentRow(visibleRow);
}

bool ToolbarEditorDialog::saveToFile()
{
    if (!m_toolbarConfigValid)
    {
        QMessageBox::warning(this, tr("Toolbar Editor"),
                             tr("The existing toolbar definition is invalid. Import a valid definition or reset it explicitly before saving."));
        return false;
    }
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
