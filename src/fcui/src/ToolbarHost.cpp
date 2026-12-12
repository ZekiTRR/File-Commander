#include "fcui/ToolbarHost.h"

#include "fcui/ActionIcons.h"
#include "fcwin/IconLibrary.h"

#include <QAction>
#include <QApplication>
#include <QFileInfo>
#include <QIcon>
#include <QMainWindow>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QSet>
#include <QStatusBar>
#include <QStyle>
#include <QToolBar>
#include <QWidget>

#include <QtCore/qdebug.h>

#include <utility>

namespace fc {
namespace {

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
    if (!iconPath.isEmpty() && QFileInfo::exists(iconPath)) {
        return win::loadLibraryIcon(iconPath, iconIndex);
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
    options.workingDirectory = def.workingDirectory;
    options.runMode = def.runMode;
    options.waitForExit = def.waitForExit;
    options.throughShell = def.throughShell;
    options.closeShell = def.closeShell;
    options.parent = m_window.data();

    QString error;
    if (!placeholders::launch(def.command, def.arguments, options, placeholderContext(), &error)) {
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
    const QString scriptPath = placeholders::expand(def.command, ctx).text.trimmed();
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

    QSet<QString> usedObjectNames;
    QSet<int> edgesWithBars; // Qt::ToolBarArea values (int to keep QSet simple)
    for (int index = 0; index < defs.size(); ++index) {
        const ToolbarDef& def = defs.at(index);
        if (!def.visible) {
            continue;
        }

        const QString displayName = def.name.trimmed().isEmpty() ? tr("Toolbar %1").arg(index + 1) : def.name;
        const Qt::ToolBarArea area = dockAreaFor(def.position);

        // Split the button list into rows at line-break separators; each
        // row becomes its own QToolBar stacked below the previous one.
        QList<QList<ToolbarButtonDef>> segments;
        QList<ToolbarButtonDef> current;
        for (const ToolbarButtonDef& button : def.buttons) {
            if (button.type == ToolbarButtonType::Separator && button.separatorStyle == 2) {
                segments.append(current);
                current.clear();
            } else {
                current.append(button);
            }
        }
        segments.append(current);

        for (int segmentIndex = 0; segmentIndex < segments.size(); ++segmentIndex) {
            const QList<ToolbarButtonDef>& segment = segments.at(segmentIndex);
            if (segment.isEmpty()) {
                continue;
            }

            QString objectName = QStringLiteral("userToolbar_") + sanitizedObjectNameBase(def.name, index + 1);
            if (segments.size() > 1) {
                objectName += QStringLiteral("_seg%1").arg(segmentIndex + 1);
            }
            const QString uniqueBase = objectName;
            int suffix = 2;
            while (usedObjectNames.contains(objectName)) {
                objectName = QStringLiteral("%1_%2").arg(uniqueBase).arg(suffix++);
            }
            usedObjectNames.insert(objectName);

            auto* toolbar = new QToolBar(displayName, window);
            toolbar->setObjectName(objectName);
            toolbar->setMovable(def.movable || def.floatable);
            toolbar->setFloatable(def.floatable);
            toolbar->setAllowedAreas(area);
            if (area == Qt::LeftToolBarArea || area == Qt::RightToolBarArea) {
                toolbar->setOrientation(Qt::Vertical);
            }
            const int pixels = effectiveIconSize(def);
            toolbar->setIconSize(QSize(pixels, pixels));
            toolbar->setToolButtonStyle(toolButtonStyleFor(def.textMode));
            if (def.flat) {
                toolbar->setStyleSheet(
                    QStringLiteral("QToolButton { border: none; background: transparent; }"
                                   "QToolButton:pressed { background: rgba(128,128,128,55); }"));
            }
            populateToolbar(toolbar, segment, def.reportErrors);
            if (def.buttonSize > 0 && def.textMode == 0) {
                for (QAction* action : toolbar->actions()) {
                    if (QWidget* widget = toolbar->widgetForAction(action)) {
                        widget->setFixedSize(def.buttonSize, def.buttonSize);
                    }
                }
            }

            const bool needBreak =
                segmentIndex > 0 || (def.breakBefore && edgesWithBars.contains(static_cast<int>(area)));
            if (needBreak) {
                window->addToolBarBreak(area);
            }
            window->addToolBar(area, toolbar);
            edgesWithBars.insert(static_cast<int>(area));
            m_toolbars.append(toolbar);
        }
    }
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
