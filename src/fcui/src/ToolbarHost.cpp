#include "fcui/ToolbarHost.h"

#include "AppearanceRoles.h"
#include "fccore/Settings.h"
#include "fcui/ActionIcons.h"
#include "fcui/ToolbarEditorDialog.h"
#include "fcwin/IconLibrary.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QMainWindow>
#include <QKeySequence>
#include <QBoxLayout>
#include <QSizePolicy>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileIconProvider>
#include <QGuiApplication>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QStorageInfo>
#include <QTimer>
#include <QProcess>
#include <QSet>
#include <QStatusBar>
#include <QStyle>
#include <QToolBar>
#include <QWidget>

#include <QtCore/qdebug.h>

#include <algorithm>
#include <utility>

namespace fc {
namespace {

// Fixed thickness of the between-panels strip along the panels axis.
// Mirrors MainWindow::kMiddleBarThickness (the splitter gutter size);
// keep the two in sync.
constexpr int kMiddleBarThickness = 32; // TC vertical bar width

void installFlatButtonStyle(QToolBar* toolbar)
{
    const auto refresh = [toolbar] {
        const auto& settings = Settings::instance();
        // The application palette also supplies Button and Highlight for stock themes.
        // Only explicit colors in the toolbar's inheritance chain opt into a fill.
        const auto configured = [&](const QString& role) {
            const auto hasColor = [&](const QString& region) {
                return QColor(settings.value(fcappearance::colorKey(region, role)).toString()).isValid();
            };
            return (toolbar->objectName().startsWith(QStringLiteral("userToolbar_fkeys"))
                    && hasColor(QStringLiteral("functionKeys")))
                || hasColor(QStringLiteral("toolbar")) || hasColor(QStringLiteral("interface"))
                || hasColor(QStringLiteral("global"));
        };
        const bool button = configured(QStringLiteral("Button"));
        const bool highlight = configured(QStringLiteral("Highlight"))
            || QColor(settings.value(QStringLiteral("appearance/accentColor")).toString()).isValid();
        toolbar->setStyleSheet(
            QStringLiteral("QToolButton { border: none; background: %1; }"
                           "QToolButton:pressed { background: %2; }")
                .arg(button ? QStringLiteral("palette(button); color: palette(button-text)")
                            : QStringLiteral("transparent"),
                     highlight ? QStringLiteral("palette(highlight); color: palette(highlighted-text)")
                               : QStringLiteral("rgba(128,128,128,55)")));
    };
    refresh();
    // Coalesce preview/reset changes and let AppearanceRuntime apply the palette first.
    auto* timer = new QTimer(toolbar);
    timer->setSingleShot(true);
    QObject::connect(timer, &QTimer::timeout, toolbar, refresh);
    QObject::connect(&Settings::instance(), &Settings::changed, timer, [timer](const QString& key) {
        if (key.startsWith(QStringLiteral("appearance/")))
            timer->start(0);
    });
}

// Host-layout direction for the between-panels strip: stacked panels
// get a horizontal strip (LeftToRight), side-by-side panels a vertical
// strip (TopToBottom) — matching the middle toolbar's orientation.
QBoxLayout::Direction middleLayoutDirection(bool horizontal)
{
    return horizontal ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom;
}

Qt::ToolBarArea dockAreaFor(const QString& position)
{
    if (position == QStringLiteral("bottom")) {
        return Qt::BottomToolBarArea;
    }
    if (position == QStringLiteral("left")) {
        return Qt::LeftToolBarArea;
    }
    if (position == QStringLiteral("right")) {
        return Qt::RightToolBarArea;
    }
    return Qt::TopToolBarArea;
}

Qt::ToolButtonStyle toolButtonStyleFor(int textMode)
{
    switch (textMode) {
    case 1:
        return Qt::ToolButtonTextBesideIcon;
    case 2:
        return Qt::ToolButtonTextUnderIcon;
    default:
        return Qt::ToolButtonIconOnly;
    }
}

QString sanitizedObjectNameBase(const QString& name, int fallbackIndex)
{
    QString base;
    for (const QChar ch : name) {
        base += (ch.isLetterOrNumber() || ch == u'_') ? ch : u'_';
    }
    while (base.startsWith(u'_')) {
        base.remove(0, 1);
    }
    while (base.endsWith(u'_')) {
        base.chop(1);
    }
    if (base.isEmpty()) {
        base = QStringLiteral("toolbar_%1").arg(fallbackIndex);
    }
    return base;
}

QIcon iconFromPath(const QString& iconPath, int iconIndex = 0)
{
    const QString resolved = ToolbarHost::resolvedToolbarPath(iconPath);
    if (!resolved.isEmpty() && QFileInfo::exists(resolved)) {
        return win::loadLibraryIcon(resolved, iconIndex);
    }
    return {};
}

QIcon fallbackIcon(QObject* parent, QStyle::StandardPixmap kind)
{
    QWidget* widget = qobject_cast<QWidget*>(parent);
    QStyle* style = widget != nullptr ? widget->style() : QApplication::style();
    return style != nullptr ? style->standardIcon(kind) : QIcon();
}

} // namespace

ToolbarHost::ToolbarHost(QObject* parent) : QObject(parent) {}

QString ToolbarHost::resolvedToolbarPath(const QString& path)
{
    if (path.isEmpty() || path.contains(u'%') || QFileInfo(path).isAbsolute())
    {
        return path;
    }
    const QString base = QFileInfo(ToolbarDefinitions::filePath()).absolutePath();
    const QString candidate = QDir(base).filePath(path);
    return QFileInfo::exists(candidate) ? QDir::cleanPath(candidate) : path;
}

void ToolbarHost::setActions(const QHash<QString, QAction*>& actions)
{
    m_actions = actions;
}

void ToolbarHost::setContextProvider(ContextProvider provider)
{
    m_contextProvider = std::move(provider);
}

void ToolbarHost::setCommandDispatcher(CommandDispatcher dispatcher)
{
    m_commandDispatcher = std::move(dispatcher);
}

void ToolbarHost::setScriptRunner(ScriptRunner runner)
{
    m_scriptRunner = std::move(runner);
}

void ToolbarHost::setDriveNavigator(DriveNavigator navigator)
{
    m_driveNavigator = std::move(navigator);
}

void ToolbarHost::setDriveDropHandler(DriveDropHandler handler)
{
    m_driveDropHandler = std::move(handler);
}

void ToolbarHost::applyMiddleThickness()
{
    if (m_middleHost == nullptr)
    {
        return;
    }
    // The strip's thickness along the panels axis is fixed (never
    // resizable): 32px of gutter while a middle bar is built, 0 while
    // none is. Enforcing it via min==max makes QSplitter clamp the
    // host on drags, window resizes and restoreState() alike, so the
    // strip cannot balloon into a wide empty column beside the panels.
    const int thickness = m_middleShown ? kMiddleBarThickness : 0;
    if (m_middleHorizontal)
    {
        // Stacked panels: horizontal strip, thickness is its height.
        m_middleHost->setFixedHeight(thickness);
        m_middleHost->setMaximumWidth(QWIDGETSIZE_MAX);
        m_middleHost->setMinimumWidth(kMiddleBarThickness);
    }
    else
    {
        // Side-by-side panels: vertical strip, thickness is its width.
        m_middleHost->setFixedWidth(thickness);
        m_middleHost->setMaximumHeight(QWIDGETSIZE_MAX);
        m_middleHost->setMinimumHeight(kMiddleBarThickness);
    }
}

void ToolbarHost::setMiddleBarHost(QWidget* host, QBoxLayout* layout)
{
    m_middleHost = host;
    m_middleLayout = layout;
    if (m_middleLayout != nullptr)
    {
        m_middleLayout->setDirection(middleLayoutDirection(m_middleHorizontal));
    }
    applyMiddleThickness();
}

void ToolbarHost::setMiddleBarHorizontal(bool horizontal)
{
    m_middleHorizontal = horizontal;
    if (m_middleLayout != nullptr)
    {
        m_middleLayout->setDirection(middleLayoutDirection(horizontal));
    }
    applyMiddleThickness();
}

void ToolbarHost::applyMiddleBarOrientation(bool horizontal)
{
    m_middleHorizontal = horizontal;
    if (m_middleLayout != nullptr)
    {
        m_middleLayout->setDirection(middleLayoutDirection(horizontal));
    }
    for (const QPointer<QToolBar>& toolbarPtr : std::as_const(m_toolbars))
    {
        QToolBar* toolbar = toolbarPtr.data();
        if (toolbar == nullptr || toolbar->parentWidget() != m_middleHost)
        {
            continue;
        }
        toolbar->setOrientation(horizontal ? Qt::Horizontal : Qt::Vertical);
        // Preferred (not Expanding) across the strip: an expanded
        // toolbar stretches its buttons and centers their icons in the
        // empty space instead of hugging the start edge.
        toolbar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    }
    applyMiddleThickness();
}

bool ToolbarHost::eventFilter(QObject* watched, QEvent* event)
{
    if (m_driveDropHandler && watched != nullptr && watched->property("driveRoot").isValid())
    {
        if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove)
        {
            if (auto* drag = static_cast<QDragEnterEvent*>(event); drag->mimeData()->hasUrls())
            {
                drag->acceptProposedAction();
                return true;
            }
        }
        else if (event->type() == QEvent::Drop)
        {
            auto* drop = static_cast<QDropEvent*>(event);
            const QString root = watched->property("driveRoot").toString();
            QStringList paths;
            for (const QUrl& url : drop->mimeData()->urls())
            {
                if (url.isLocalFile())
                {
                    paths.append(QDir::toNativeSeparators(url.toLocalFile()));
                }
            }
            if (!paths.isEmpty())
            {
                const bool move = (drop->modifiers() & Qt::ControlModifier) != 0
                                  || drop->dropAction() == Qt::MoveAction;
                m_driveDropHandler(paths, root, move);
            }
            drop->acceptProposedAction();
            return true;
        }
    }
    return QObject::eventFilter(watched, event);
}

void ToolbarHost::populateDriveButtons(QToolBar* toolbar)
{
    const QString activeDirectory = placeholderContext().activeDirectory;
    const QString currentRoot = QStorageInfo(activeDirectory).rootPath();
    const QFileIconProvider iconProvider;
    for (const QStorageInfo& storage : QStorageInfo::mountedVolumes())
    {
        if (!storage.isValid() || storage.rootPath().isEmpty())
        {
            continue;
        }
        const QString root = QDir::toNativeSeparators(storage.rootPath());
        auto* action = new QAction(toolbar);
        action->setCheckable(true);
        action->setChecked(root.compare(currentRoot, Qt::CaseInsensitive) == 0);
        QString label = storage.name().isEmpty() ? root.left(2) : storage.name();
        if (label.size() > 3)
        {
            label = root.left(2);
        }
        action->setText(label);
        action->setToolTip(tr("%1 (%2)").arg(root, storage.displayName()));
        QIcon icon = iconProvider.icon(QFileInfo(root));
        if (icon.isNull())
        {
            icon = fallbackIcon(toolbar, QStyle::SP_DriveHDIcon);
        }
        action->setIcon(icon);
        connect(action, &QAction::triggered, this, [this, root] {
            if (m_driveNavigator)
            {
                m_driveNavigator(root);
            }
        });
        toolbar->addAction(action);
        if (QWidget* widget = toolbar->widgetForAction(action))
        {
            widget->setProperty("driveRoot", root);
            widget->setAcceptDrops(true);
            widget->installEventFilter(this);
        }
    }
}

void ToolbarHost::setBaseIconSize(int pixels)
{
    if (pixels > 0) {
        m_baseIconSize = pixels;
    }
}

int ToolbarHost::baseIconSize() const
{
    return m_baseIconSize;
}

placeholders::Context ToolbarHost::placeholderContext() const
{
    const auto& provider = m_contextProvider;
    placeholders::Context ctx;
    ctx.activeDirectory = provider.activeDirectory ? provider.activeDirectory() : QString{};
    ctx.selectedPaths = provider.selectedPaths ? provider.selectedPaths() : QStringList{};
    ctx.cursorPath = provider.cursorPath ? provider.cursorPath() : QString{};
    ctx.otherDirectory = provider.otherDirectory ? provider.otherDirectory() : QString{};
    ctx.otherSelectedPaths = provider.otherSelectedPaths ? provider.otherSelectedPaths() : QStringList{};
    ctx.otherCursorPath = provider.otherCursorPath ? provider.otherCursorPath() : QString{};
    ctx.leftDirectory = provider.leftDirectory ? provider.leftDirectory() : QString{};
    ctx.rightDirectory = provider.rightDirectory ? provider.rightDirectory() : QString{};
    ctx.leftSelectedPaths = provider.leftSelectedPaths ? provider.leftSelectedPaths() : QStringList{};
    ctx.rightSelectedPaths = provider.rightSelectedPaths ? provider.rightSelectedPaths() : QStringList{};
    ctx.leftCursorPath = provider.leftCursorPath ? provider.leftCursorPath() : QString{};
    ctx.rightCursorPath = provider.rightCursorPath ? provider.rightCursorPath() : QString{};
    return ctx;
}

QString ToolbarHost::expandPlaceholders(const QString& text) const
{
    return placeholders::expand(text, placeholderContext()).text;
}

int ToolbarHost::effectiveIconSize(const ToolbarDef& def) const
{
    if (def.iconSize > 0) {
        return def.iconSize;
    }
    return m_baseIconSize > 0 ? m_baseIconSize : 24;
}

void ToolbarHost::launchProgram(const ToolbarButtonDef& def, bool reportErrors)
{
    placeholders::LaunchOptions options;
    options.workingDirectory = resolvedToolbarPath(def.workingDirectory);
    options.runMode = def.runMode;
    options.waitForExit = def.waitForExit;
    options.throughShell = def.throughShell;
    options.closeShell = def.closeShell;
    options.parent = m_window.data();

    QString error;
    if (!placeholders::launch(resolvedToolbarPath(def.command), def.arguments, options, placeholderContext(), &error)) {
        qWarning() << "ToolbarHost: failed to launch" << def.command << error;
        const QString message =
            error.isEmpty() ? tr("Failed to start \"%1\"").arg(def.command) : error;
        if (m_window != nullptr && m_window->statusBar() != nullptr) {
            m_window->statusBar()->showMessage(message, 5000);
        }
        if (reportErrors && m_window != nullptr) {
            QMessageBox::warning(m_window, tr("Toolbar"), message);
        }
    }
}

void ToolbarHost::runScript(const ToolbarButtonDef& def, bool reportErrors)
{
    const placeholders::Context ctx = placeholderContext();
    const QString scriptPath = resolvedToolbarPath(placeholders::expand(def.command, ctx).text.trimmed());
    if (scriptPath.isEmpty())
    {
        qWarning() << "ToolbarHost: script button with an empty path";
        return;
    }
    QStringList arguments;
    arguments.reserve(def.arguments.size());
    for (const QString& argument : def.arguments)
    {
        arguments.append(placeholders::expand(argument, ctx).text);
    }
    QString error;
    const bool ok = m_scriptRunner && m_scriptRunner(scriptPath, arguments, &error);
    if (!ok)
    {
        const QString message =
            error.isEmpty() ? tr("Failed to run script \"%1\"").arg(scriptPath) : error;
        qWarning() << "ToolbarHost: script failed" << scriptPath << message;
        if (m_window != nullptr && m_window->statusBar() != nullptr)
        {
            m_window->statusBar()->showMessage(message, 8000);
        }
        if (reportErrors && m_window != nullptr)
        {
            QMessageBox::warning(m_window, tr("Script"), message);
        }
    }
}

QAction* ToolbarHost::makeButtonAction(const ToolbarButtonDef& def, QObject* parent, bool reportErrors)
{
    if (def.type == ToolbarButtonType::Separator) {
        return nullptr;
    }

    auto* action = new QAction(parent);
    switch (def.type) {
    case ToolbarButtonType::Action: {
        QAction* const original = m_actions.value(def.id);
        QIcon icon = iconFromPath(def.iconPath, def.iconIndex);
        if (icon.isNull() && original != nullptr) {
            icon = original->icon();
        }
        if (icon.isNull()) {
            icon = actionIcons::resolvedActionIcon(def.id);
        }
        if (icon.isNull()) {
            icon = fallbackIcon(parent, QStyle::SP_FileDialogContentsView);
        }
        action->setIcon(icon);

        if (!def.label.isEmpty()) {
            action->setText(def.label);
        } else if (original != nullptr) {
            action->setText(original->text());
        } else {
            action->setText(def.id);
        }

        QString tooltip = def.tooltip;
        if (tooltip.isEmpty() && original != nullptr) {
            tooltip = original->toolTip();
        }
        if (tooltip.isEmpty()) {
            tooltip = original != nullptr ? action->text() : tr("Unknown action: %1").arg(def.id);
        }
        if (original != nullptr && !original->shortcut().isEmpty()) {
            const QString sequence = original->shortcut().toString();
            if (!sequence.isEmpty() && !tooltip.contains(sequence)) {
                tooltip += QStringLiteral(" (%1)").arg(sequence);
            }
        }
        action->setToolTip(tooltip);
        if (!def.shortcut.isEmpty()) {
            const QKeySequence sequence(def.shortcut);
            // Per-button hotkey from toolbars.xml: apply it to the clone
            // only when it does not merely duplicate the original
            // action's own shortcut (which would double-trigger).
            if (original == nullptr || !original->shortcuts().contains(sequence))
            {
                action->setShortcut(sequence);
            }
        }

        if (original != nullptr) {
            action->setStatusTip(original->statusTip());
            action->setCheckable(original->isCheckable());
            action->setChecked(original->isChecked());
            action->setEnabled(original->isEnabled());
            // Deliberately no setShortcut() on the clone (see header): the
            // original keeps its shortcut, the clone-trigger path is the
            // mouse/menu route, and the tooltip above shows the sequence.
            const QPointer<QAction> originalPtr(original);
            const QPointer<ToolbarHost> host(this);
            connect(action, &QAction::triggered, action, [host, originalPtr, def] {
                if (host != nullptr && !def.parameters.isEmpty() && host->m_commandDispatcher) {
                    QStringList expanded;
                    expanded.reserve(def.parameters.size());
                    const placeholders::Context ctx = host->placeholderContext();
                    for (const QString& parameter : def.parameters) {
                        expanded.append(placeholders::expand(parameter, ctx).text);
                    }
                    if (host->m_commandDispatcher(def.id, expanded)) {
                        return;
                    }
                }
                if (originalPtr != nullptr) {
                    originalPtr->trigger();
                }
            });
            connect(original, &QAction::toggled, action, [action](bool checked) { action->setChecked(checked); });
            connect(original, &QAction::changed, action, [action, originalPtr] {
                if (originalPtr != nullptr) {
                    action->setEnabled(originalPtr->isEnabled());
                    action->setChecked(originalPtr->isChecked());
                }
            });
        } else {
            action->setEnabled(false);
        }
        break;
    }
    case ToolbarButtonType::Program: {
        QIcon icon = iconFromPath(def.iconPath, def.iconIndex);
        if (icon.isNull()) {
            icon = fallbackIcon(parent, QStyle::SP_FileDialogContentsView);
        }
        action->setIcon(icon);
        QString label = def.label;
        if (label.isEmpty()) {
            label = QFileInfo(def.command).fileName();
        }
        action->setText(label.isEmpty() ? tr("Program") : label);
        action->setToolTip(!def.tooltip.isEmpty() ? def.tooltip : def.command);
        if (!def.shortcut.isEmpty()) {
            action->setShortcut(QKeySequence(def.shortcut));
        }
        const QPointer<ToolbarHost> host(this);
        connect(action, &QAction::triggered, action, [host, def, reportErrors] {
            if (host != nullptr) {
                host->launchProgram(def, reportErrors);
            }
        });
        break;
    }
    case ToolbarButtonType::Script: {
        QIcon icon = iconFromPath(def.iconPath, def.iconIndex);
        if (icon.isNull()) {
            icon = fallbackIcon(parent, QStyle::SP_FileDialogContentsView);
        }
        action->setIcon(icon);
        QString label = def.label;
        if (label.isEmpty()) {
            label = QFileInfo(def.command).fileName();
        }
        action->setText(label.isEmpty() ? tr("Script") : label);
        action->setToolTip(!def.tooltip.isEmpty() ? def.tooltip : def.command);
        if (!def.shortcut.isEmpty()) {
            action->setShortcut(QKeySequence(def.shortcut));
        }
        const QPointer<ToolbarHost> host(this);
        connect(action, &QAction::triggered, action, [host, def, reportErrors] {
            if (host != nullptr) {
                host->runScript(def, reportErrors);
            }
        });
        break;
    }
    case ToolbarButtonType::Submenu: {
        QIcon icon = iconFromPath(def.iconPath, def.iconIndex);
        if (icon.isNull()) {
            icon = fallbackIcon(parent, QStyle::SP_FileDialogContentsView);
        }
        action->setIcon(icon);
        action->setText(!def.label.isEmpty() ? def.label : tr("Submenu"));
        action->setToolTip(def.tooltip);
        if (!def.shortcut.isEmpty()) {
            action->setShortcut(QKeySequence(def.shortcut));
        }
        action->setMenu(makeSubmenu(def, parent));
        break;
    }
    case ToolbarButtonType::Separator:
        break;
    }
    return action;
}

QMenu* ToolbarHost::makeSubmenu(const ToolbarButtonDef& def, QObject* parent)
{
    auto* menu = new QMenu(qobject_cast<QWidget*>(parent));
    menu->setTitle(!def.label.isEmpty() ? def.label : tr("Submenu"));
    const QIcon icon = iconFromPath(def.iconPath, def.iconIndex);
    if (!icon.isNull()) {
        menu->setIcon(icon);
    }
    populateMenu(menu, def.children);
    if (menu->actions().isEmpty()) {
        QAction* placeholder = menu->addAction(tr("(empty)"));
        placeholder->setEnabled(false);
    }
    return menu;
}

void ToolbarHost::populateToolbar(QToolBar* toolbar, const QList<ToolbarButtonDef>& buttons, bool reportErrors)
{
    for (const ToolbarButtonDef& def : buttons) {
        if (def.type == ToolbarButtonType::Separator) {
            if (def.separatorStyle == 1) {
                // Space/divider: empty gap instead of a line.
                auto* spacer = new QWidget(toolbar);
                if (toolbar->orientation() == Qt::Vertical) {
                    spacer->setFixedHeight(12);
                } else {
                    spacer->setFixedWidth(12);
                }
                toolbar->addWidget(spacer);
            } else {
                // Line (and line-break, which is split into separate
                // toolbar rows by rebuildFromDefs before we get here).
                toolbar->addSeparator();
            }
            continue;
        }
        if (QAction* action = makeButtonAction(def, toolbar, reportErrors)) {
            toolbar->addAction(action);
        }
    }
}

void ToolbarHost::populateMenu(QMenu* menu, const QList<ToolbarButtonDef>& buttons)
{
    for (const ToolbarButtonDef& def : buttons) {
        if (def.type == ToolbarButtonType::Separator) {
            menu->addSeparator();
            continue;
        }
        if (QAction* action = makeButtonAction(def, menu)) {
            menu->addAction(action);
        }
    }
}

void ToolbarHost::rebuildFromDefs(QMainWindow* window, const QList<ToolbarDef>& defs)
{
    for (const QPointer<QToolBar>& toolbarPtr : std::as_const(m_toolbars)) {
        if (toolbarPtr != nullptr) {
            // Remove any break inserted before this bar first, or orphan
            // breaks would accumulate across rebuilds.
            window->removeToolBarBreak(toolbarPtr.data());
            window->removeToolBar(toolbarPtr.data());
            delete toolbarPtr.data();
        }
    }
    m_toolbars.clear();
    m_lastDefs = defs;
    m_barMappings.clear();
    m_middleShown = false;
    applyMiddleThickness();
    if (m_middleHost != nullptr)
    {
        m_middleHost->setVisible(false);
    }

    QSet<QString> usedObjectNames;
    QSet<int> edgesWithBars; // Qt::ToolBarArea values (int to keep QSet simple)
    for (int index = 0; index < defs.size(); ++index) {
        const ToolbarDef& def = defs.at(index);
        if (!def.visible) {
            continue;
        }

        const QString displayName = def.name.trimmed().isEmpty() ? tr("Toolbar %1").arg(index + 1) : def.name;
        const bool isMiddle = def.position == QStringLiteral("middle");
        if (isMiddle && (m_middleHost == nullptr || m_middleLayout == nullptr))
        {
            continue;
        }
        const Qt::ToolBarArea area = dockAreaFor(def.position);

        // Split the button list into rows at line-break separators; each
        // row becomes its own QToolBar stacked below the previous one.
        // Segments keep indexes into def.buttons for the bar-button
        // context menu mapping. A dynamic drives bar has no editable
        // buttons: it always builds exactly one toolbar.
        QList<QList<int>> segmentIndexes;
        if (def.dynamicDrives) {
            segmentIndexes.append(QList<int>{});
        } else {
            QList<int> currentIndexes;
            for (int buttonIndex = 0; buttonIndex < def.buttons.size(); ++buttonIndex) {
                const ToolbarButtonDef& button = def.buttons.at(buttonIndex);
                if (button.type == ToolbarButtonType::Separator && button.separatorStyle == 2) {
                    segmentIndexes.append(currentIndexes);
                    currentIndexes.clear();
                } else {
                    currentIndexes.append(buttonIndex);
                }
            }
            segmentIndexes.append(currentIndexes);
        }

        for (int segmentIndex = 0; segmentIndex < segmentIndexes.size(); ++segmentIndex) {
            const QList<int>& segmentButtonIndexes = segmentIndexes.at(segmentIndex);
            QList<ToolbarButtonDef> segment;
            segment.reserve(segmentButtonIndexes.size());
            for (const int buttonIndex : segmentButtonIndexes) {
                segment.append(def.buttons.at(buttonIndex));
            }
            if (segment.isEmpty() && !def.dynamicDrives) {
                continue;
            }

            QString objectName = QStringLiteral("userToolbar_") + sanitizedObjectNameBase(def.name, index + 1);
            if (segmentIndexes.size() > 1) {
                objectName += QStringLiteral("_seg%1").arg(segmentIndex + 1);
            }
            const QString uniqueBase = objectName;
            int suffix = 2;
            while (usedObjectNames.contains(objectName)) {
                objectName = QStringLiteral("%1_%2").arg(uniqueBase).arg(suffix++);
            }
            usedObjectNames.insert(objectName);

            auto* toolbar = new QToolBar(displayName, isMiddle ? m_middleHost : window);
            toolbar->setObjectName(objectName);
            toolbar->setMovable(!isMiddle && (def.movable || def.floatable));
            toolbar->setFloatable(!isMiddle && def.floatable);
            toolbar->setAllowedAreas(isMiddle ? Qt::NoToolBarArea : area);
            if (isMiddle) {
                toolbar->setOrientation(m_middleHorizontal ? Qt::Horizontal : Qt::Vertical);
                // Take only the content size in both axes (segments
                // stack tightly from the start, aligned to the edge
                // under the panel tab "+"): Expanding across the strip
                // would stretch the buttons and center their icons in
                // the empty space instead of hugging that edge.
                toolbar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
            } else if (area == Qt::LeftToolBarArea || area == Qt::RightToolBarArea) {
                toolbar->setOrientation(Qt::Vertical);
            }
            int pixels = effectiveIconSize(def);
            if (isMiddle) {
                // The strip thickness is fixed (32px), so middle-strip
                // buttons must fit it regardless of the icon size: the
                // auto size follows the panel icon size (48px by
                // default) and an explicit larger size would overflow
                // the gutter the same way.
                pixels = qMin(pixels, 24);
            }
            toolbar->setIconSize(QSize(pixels, pixels));
            toolbar->setToolButtonStyle(toolButtonStyleFor(def.textMode));
            if (def.flat) {
                installFlatButtonStyle(toolbar);
            }
            if (def.dynamicDrives) {
                populateDriveButtons(toolbar);
            } else {
                populateToolbar(toolbar, segment, def.reportErrors);
            }
            if (def.buttonSize > 0 && def.textMode == 0) {
                // Middle-strip buttons may not exceed the fixed strip
                // thickness either (see the icon-size clamp above).
                const int buttonSize =
                    isMiddle ? qMin(def.buttonSize, kMiddleBarThickness) : def.buttonSize;
                for (QAction* action : toolbar->actions()) {
                    if (QWidget* widget = toolbar->widgetForAction(action)) {
                        widget->setFixedSize(buttonSize, buttonSize);
                    }
                }
            }

            if (isMiddle) {
                // AlignTop|AlignLeft: segments start at the top edge of
                // the strip (under the tab "+" row) and hug its left
                // edge instead of filling/stretching across it.
                m_middleLayout->addWidget(toolbar, 0, Qt::AlignTop | Qt::AlignLeft);
                m_middleHost->setVisible(true);
                m_middleShown = true;
            } else {
                const bool needBreak =
                    segmentIndex > 0 || (def.breakBefore && edgesWithBars.contains(static_cast<int>(area)));
                if (needBreak) {
                    window->addToolBarBreak(area);
                }
                window->addToolBar(area, toolbar);
                edgesWithBars.insert(static_cast<int>(area));
            }
            m_toolbars.append(toolbar);

            // Map actions back to button indexes for the right-click menu.
            // Dynamic drives bars have no def buttons to map to.
            if (!def.dynamicDrives) {
                BarMapping mapping;
                mapping.toolbar = toolbar;
                mapping.defIndex = index;
                const QList<QAction*> actions = toolbar->actions();
                qsizetype actionPos = 0;
                for (const int buttonIndex : segmentButtonIndexes) {
                    const ToolbarButtonDef& button = def.buttons.at(buttonIndex);
                    if (button.type == ToolbarButtonType::Separator && button.separatorStyle == 1) {
                        continue; // space separators are widgets, not actions
                    }
                    if (actionPos < actions.size()) {
                        mapping.actionToButton.insert(actions.at(actionPos++), buttonIndex);
                    }
                }
                m_barMappings.append(mapping);
            }

            toolbar->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(toolbar, &QWidget::customContextMenuRequested, this,
                    [this, toolbar](const QPoint& position) { showBarButtonMenu(toolbar, position); });
        }
    }
    applyMiddleThickness();
    addHotPathsBar(window, usedObjectNames, edgesWithBars);
    addFKeyBar(window, usedObjectNames, edgesWithBars);
}

bool ToolbarHost::persistAndRebuild()
{
    if (m_window == nullptr)
    {
        return false;
    }
    if (!ToolbarDefinitions::save(m_lastDefs))
    {
        if (m_window->statusBar() != nullptr)
        {
            m_window->statusBar()->showMessage(
                tr("Could not save toolbars to \"%1\".").arg(ToolbarDefinitions::filePath()), 5000);
        }
        return false;
    }
    // Deferred: callers run inside QMenu::exec() on the stack above us;
    // deleting/recreating toolbars synchronously here would destroy
    // objects the menu machinery still references.
    QTimer::singleShot(0, this, [this] {
        if (m_window != nullptr)
        {
            rebuild(m_window.data(), m_lastDefs, m_baseIconSize);
        }
    });
    return true;
}

void ToolbarHost::addHotPathsBar(QMainWindow* window, QSet<QString>& usedObjectNames, QSet<int>& edgesWithBars)
{
    if (Settings::instance().value(QStringLiteral("toolbars/hotPathsBar"), QStringLiteral("off")).toString()
        != QStringLiteral("top"))
    {
        return;
    }
    const QStringList bookmarks =
        Settings::instance().value(QLatin1String(settingsKey::navigationBookmarks)).toStringList();
    if (bookmarks.isEmpty())
    {
        return;
    }
    QString objectName = QStringLiteral("userToolbar_hotpaths");
    const QString uniqueBase = objectName;
    int suffix = 2;
    while (usedObjectNames.contains(objectName))
    {
        objectName = QStringLiteral("%1_%2").arg(uniqueBase).arg(suffix++);
    }
    usedObjectNames.insert(objectName);

    auto* hotBar = new QToolBar(tr("Hot Paths"), window);
    hotBar->setObjectName(objectName);
    hotBar->setMovable(false);
    hotBar->setFloatable(false);
    hotBar->setAllowedAreas(Qt::TopToolBarArea);
    const int pixels = qMax(m_baseIconSize, 16);
    hotBar->setIconSize(QSize(pixels, pixels));
    hotBar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);

    const QFileIconProvider iconProvider;
    for (const QString& path : bookmarks)
    {
        if (path.isEmpty())
        {
            continue;
        }
        auto* action = new QAction(hotBar);
        QString label = QFileInfo(path).fileName();
        if (label.isEmpty())
        {
            label = path;
        }
        action->setText(label);
        action->setToolTip(QDir::toNativeSeparators(path));
        QIcon icon = iconProvider.icon(QFileInfo(path));
        if (icon.isNull())
        {
            icon = fallbackIcon(hotBar, QStyle::SP_DirIcon);
        }
        action->setIcon(icon);
        connect(action, &QAction::triggered, this, [this, path] {
            if (m_driveNavigator)
            {
                m_driveNavigator(path);
            }
        });
        hotBar->addAction(action);
    }

    if (edgesWithBars.contains(static_cast<int>(Qt::TopToolBarArea)))
    {
        window->addToolBarBreak(Qt::TopToolBarArea);
    }
    window->addToolBar(Qt::TopToolBarArea, hotBar);
    edgesWithBars.insert(static_cast<int>(Qt::TopToolBarArea));
    m_toolbars.append(hotBar);
}

void ToolbarHost::addFKeyBar(QMainWindow* window, QSet<QString>& usedObjectNames, QSet<int>& edgesWithBars)
{
    if (!Settings::instance().value(QStringLiteral("toolbars/fKeyBar"), true).toBool())
    {
        return;
    }
    QString objectName = QStringLiteral("userToolbar_fkeys");
    const QString uniqueBase = objectName;
    int suffix = 2;
    while (usedObjectNames.contains(objectName))
    {
        objectName = QStringLiteral("%1_%2").arg(uniqueBase).arg(suffix++);
    }
    usedObjectNames.insert(objectName);

    auto* fBar = new QToolBar(tr("Function Keys"), window);
    fBar->setObjectName(objectName);
    fBar->setMovable(false);
    fBar->setFloatable(false);
    fBar->setAllowedAreas(Qt::BottomToolBarArea);
    const int pixels = qMax(m_baseIconSize, 16);
    fBar->setIconSize(QSize(pixels, pixels));
    fBar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);

    struct FKeyEntry
    {
        const char* caption;
        const char* actionId;
    };
    static const FKeyEntry entries[] = {
        {"F3 View", "view"},       {"F4 Edit", "edit"},          {"F5 Copy", "copy"},
        {"F6 Move", "move"},       {"F7 New Folder", "newFolder"}, {"F8 Delete", "delete"},
        {"F9 User Menu", "userMenu"}, {"F10 Exit", "quit"},
    };
    for (const FKeyEntry& entry : entries)
    {
        QAction* original = m_actions.value(QString::fromLatin1(entry.actionId));
        auto* action = new QAction(tr(entry.caption), fBar);
        if (original != nullptr)
        {
            action->setIcon(original->icon());
            const QPointer<QAction> originalPtr(original);
            const QString actionId = QString::fromLatin1(entry.actionId);
            connect(action, &QAction::triggered, this, [originalPtr, actionId, this] {
                if (actionId == QStringLiteral("delete")
                    && (QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0)
                {
                    if (QAction* permanent = m_actions.value(QStringLiteral("permanentDelete")))
                    {
                        permanent->trigger();
                        return;
                    }
                }
                if (originalPtr != nullptr)
                {
                    originalPtr->trigger();
                }
            });
        }
        else
        {
            action->setEnabled(false);
        }
        fBar->addAction(action);
    }

    if (edgesWithBars.contains(static_cast<int>(Qt::BottomToolBarArea)))
    {
        window->addToolBarBreak(Qt::BottomToolBarArea);
    }
    window->addToolBar(Qt::BottomToolBarArea, fBar);
    edgesWithBars.insert(static_cast<int>(Qt::BottomToolBarArea));
    m_toolbars.append(fBar);
}

void ToolbarHost::showBarButtonMenu(QToolBar* toolbar, const QPoint& position)
{
    const QPoint globalPosition = toolbar->mapToGlobal(position);
    const BarMapping* foundMapping = nullptr;
    for (const BarMapping& mapping : m_barMappings)
    {
        if (mapping.toolbar.data() == toolbar)
        {
            foundMapping = &mapping;
            break;
        }
    }

    int buttonIndex = -1;
    if (foundMapping != nullptr)
    {
        for (auto it = foundMapping->actionToButton.cbegin(); it != foundMapping->actionToButton.cend(); ++it)
        {
            QWidget* widget = toolbar->widgetForAction(it.key());
            if (widget != nullptr && widget->rect().contains(widget->mapFromGlobal(globalPosition)))
            {
                buttonIndex = it.value();
                break;
            }
        }
    }

    // Parent the menu to the main window, not the toolbar: a rebuild
    // triggered from a menu item deletes toolbars, and a menu parented
    // to one of them would be destroyed while its exec() loop is still
    // running.
    QMenu menu(m_window.data());
    const bool hasButton =
        foundMapping != nullptr && buttonIndex >= 0
        && buttonIndex < m_lastDefs.at(foundMapping->defIndex).buttons.size();
    ToolbarButtonDef* button = nullptr;
    ToolbarDef* barDef = nullptr;
    if (hasButton)
    {
        barDef = &m_lastDefs[foundMapping->defIndex];
        button = &barDef->buttons[buttonIndex];

        QAction* editAction = menu.addAction(tr("Edit..."));
        connect(editAction, &QAction::triggered, this, [this, button, barDef, buttonIndex] {
            const QStringList knownIds = m_actions.keys();
            bool changed = false;
            switch (button->type)
            {
            case ToolbarButtonType::Action:
                changed = ToolbarEditorDialog::editActionButton(m_window.data(), *button, knownIds);
                break;
            case ToolbarButtonType::Program:
                changed = ToolbarEditorDialog::editProgramButton(m_window.data(), *button);
                break;
            case ToolbarButtonType::Script:
                changed = ToolbarEditorDialog::editScriptButton(m_window.data(), *button);
                break;
            case ToolbarButtonType::Separator:
                changed = ToolbarEditorDialog::editSeparatorButton(m_window.data(), *button);
                break;
            case ToolbarButtonType::Submenu:
                changed = ToolbarEditorDialog::editSubmenuButton(m_window.data(), *button, knownIds);
                break;
            }
            if (changed)
            {
                persistAndRebuild();
            }
            (void)barDef;
            (void)buttonIndex;
        });

        QAction* deleteAction = menu.addAction(tr("Delete"));
        connect(deleteAction, &QAction::triggered, this, [this, foundMapping, buttonIndex] {
            ToolbarDef& target = m_lastDefs[foundMapping->defIndex];
            if (buttonIndex >= 0 && buttonIndex < target.buttons.size())
            {
                target.buttons.removeAt(buttonIndex);
                persistAndRebuild();
            }
        });

        QAction* duplicateAction = menu.addAction(tr("Duplicate"));
        connect(duplicateAction, &QAction::triggered, this, [this, foundMapping, buttonIndex] {
            ToolbarDef& target = m_lastDefs[foundMapping->defIndex];
            if (buttonIndex >= 0 && buttonIndex < target.buttons.size())
            {
                ToolbarButtonDef copy = target.buttons.at(buttonIndex);
                copy.shortcut.clear();
                target.buttons.insert(buttonIndex + 1, copy);
                persistAndRebuild();
            }
        });

        QAction* moveLeft = menu.addAction(tr("Move Left"));
        moveLeft->setEnabled(buttonIndex > 0);
        connect(moveLeft, &QAction::triggered, this, [this, foundMapping, buttonIndex] {
            ToolbarDef& target = m_lastDefs[foundMapping->defIndex];
            if (buttonIndex > 0 && buttonIndex < target.buttons.size())
            {
                target.buttons.swapItemsAt(buttonIndex, buttonIndex - 1);
                persistAndRebuild();
            }
        });

        QAction* moveRight = menu.addAction(tr("Move Right"));
        moveRight->setEnabled(buttonIndex >= 0 && buttonIndex + 1 < barDef->buttons.size());
        connect(moveRight, &QAction::triggered, this, [this, foundMapping, buttonIndex] {
            ToolbarDef& target = m_lastDefs[foundMapping->defIndex];
            if (buttonIndex >= 0 && buttonIndex + 1 < target.buttons.size())
            {
                target.buttons.swapItemsAt(buttonIndex, buttonIndex + 1);
                persistAndRebuild();
            }
        });

        QAction* copyAction = menu.addAction(tr("Copy Button"));
        connect(copyAction, &QAction::triggered, this, [this, button] { m_buttonClipboard = *button; });

        menu.addSeparator();
    }

    if (m_buttonClipboard.has_value())
    {
        QAction* pasteAction = menu.addAction(tr("Paste Button"));
        connect(pasteAction, &QAction::triggered, this, [this, foundMapping, buttonIndex, hasButton] {
            if (foundMapping == nullptr || !m_buttonClipboard.has_value())
            {
                return;
            }
            ToolbarDef& target = m_lastDefs[foundMapping->defIndex];
            ToolbarButtonDef copy = *m_buttonClipboard;
            copy.shortcut.clear();
            if (hasButton && buttonIndex >= 0 && buttonIndex < target.buttons.size())
            {
                target.buttons.insert(buttonIndex + 1, copy);
            }
            else
            {
                target.buttons.append(copy);
            }
            persistAndRebuild();
        });
    }

    QAction* customizeAction = menu.addAction(tr("Customize Toolbars..."));
    connect(customizeAction, &QAction::triggered, this, [this] {
        QStringList knownIds = m_actions.keys();
        std::sort(knownIds.begin(), knownIds.end());
        ToolbarEditorDialog dialog(knownIds, m_window.data());
        // Rebuild only when the editor saved (Accepted), and defer it out
        // of this menu's exec() frame (see persistAndRebuild).
        if (dialog.exec() == QDialog::Accepted)
        {
            QTimer::singleShot(0, this, [this] {
                if (m_window != nullptr)
                {
                    rebuild(m_window.data(), ToolbarDefinitions::load(), m_baseIconSize);
                }
            });
        }
    });

    menu.exec(globalPosition);
}

void ToolbarHost::rebuild(QMainWindow* window, int baseIconSize)
{
    if (window == nullptr) {
        return;
    }
    if (baseIconSize > 0) {
        m_baseIconSize = baseIconSize;
    }
    m_window = window;

    // A saved (possibly empty) toolbars.xml is authoritative; only a
    // missing file falls back to the built-in layout.
    QList<ToolbarDef> defs;
    if (QFileInfo::exists(ToolbarDefinitions::filePath())) {
        defs = ToolbarDefinitions::load();
    } else {
        defs = ToolbarDefinitions::defaultMainToolbar();
    }
    rebuildFromDefs(window, defs);
}

void ToolbarHost::rebuild(QMainWindow* window, const QList<ToolbarDef>& defs, int baseIconSize)
{
    if (window == nullptr) {
        return;
    }
    if (baseIconSize > 0) {
        m_baseIconSize = baseIconSize;
    }
    m_window = window;
    rebuildFromDefs(window, defs);
}

}  // namespace fc
