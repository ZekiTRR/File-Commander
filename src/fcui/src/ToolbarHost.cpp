#include "fcui/ToolbarHost.h"

#include "AppearanceRoles.h"
#include "fccore/Settings.h"
#include "fcui/ActionIcons.h"
#include "fcui/IconResolver.h"
#include "fcui/ToolbarEditorDialog.h"
#include "fcwin/IconLibrary.h"
#include "fcwin/ShellShortcut.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QDrag>
#include <QDragMoveEvent>
#include <QFileDialog>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QStandardPaths>
#include <QScreen>
#include <QToolButton>
#include <QUuid>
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
#include <QDialog>
#include <QPointer>
#include <QTimer>
#include <QProcess>
#include <QSet>
#include <QStatusBar>
#include <QStyle>
#include <QToolBar>
#include <QVariant>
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
            QStringLiteral("QToolButton { border: 1px solid transparent; border-radius: 3px;"
                           " background: %1; }"
                           "QToolButton:hover { background: rgba(128,128,128,45); }"
                           "QToolButton:pressed, QToolButton:checked { background: %2; }"
                           "QToolButton:checked:hover { background: %2; }"
                           "QToolButton:focus { border: 1px solid palette(highlight); }"
                           "QToolButton:disabled { background: %1; color: palette(mid); }")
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

qreal applicationDevicePixelRatio()
{
    return qApp->primaryScreen() != nullptr ? qApp->primaryScreen()->devicePixelRatio() : 1.0;
}

int logicalIconSize(QObject* parent)
{
    if (const auto* toolbar = qobject_cast<const QToolBar*>(parent))
        return toolbar->iconSize().width();
    if (const auto* button = qobject_cast<const QToolButton*>(parent))
        return button->iconSize().width();
    if (const auto* widget = qobject_cast<const QWidget*>(parent))
    {
        if (const auto* toolbar = qobject_cast<const QToolBar*>(widget->parentWidget()))
            return toolbar->iconSize().width();
    }
    return 24;
}

QIcon iconFromPath(const QString& iconPath, int iconIndex, QObject* parent)
{
    return IconResolver::resolve(iconPath, iconIndex, {}, {},
                                 Settings::dataDirectory(), logicalIconSize(parent),
                                 applicationDevicePixelRatio());
}

QIcon fallbackIcon(QObject* parent, QStyle::StandardPixmap kind)
{
    QWidget* widget = qobject_cast<QWidget*>(parent);
    QStyle* style = widget != nullptr ? widget->style() : QApplication::style();
    return style != nullptr ? style->standardIcon(kind) : QIcon();
}

constexpr auto kButtonMime = "application/x-filecommander-toolbar-button";

ToolbarButtonDef* findButton(QList<ToolbarButtonDef>& buttons, const QString& uid)
{
    if (uid.isEmpty())
        return nullptr;
    for (ToolbarButtonDef& button : buttons) {
        if (button.uid == uid)
            return &button;
        if (auto* child = findButton(button.children, uid))
            return child;
    }
    return nullptr;
}

void renewIdentity(ToolbarButtonDef& button)
{
    button.uid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    button.shortcut.clear();
    for (ToolbarButtonDef& child : button.children)
        renewIdentity(child);
}

void ensureIdentities(QList<ToolbarButtonDef>& buttons, QSet<QString>& used)
{
    for (ToolbarButtonDef& button : buttons) {
        if (button.uid.isEmpty() || used.contains(button.uid))
            button.uid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        used.insert(button.uid);
        ensureIdentities(button.children, used);
    }
}

QStringList localDropPaths(const QMimeData* mime)
{
    QStringList paths;
    if (!mime->hasUrls())
        return paths;
    const QList<QUrl> urls = mime->urls();
    if (urls.isEmpty())
        return paths;
    for (const QUrl& url : urls) {
        if (!url.isLocalFile() || !QFileInfo::exists(url.toLocalFile()))
            return {};
        paths.append(QDir::toNativeSeparators(url.toLocalFile()));
    }
    return paths;
}

bool creatableTarget(const QString& path)
{
    static const QSet<QString> extensions{QStringLiteral("exe"), QStringLiteral("lnk"),
        QStringLiteral("bat"), QStringLiteral("cmd"), QStringLiteral("lua"),
        QStringLiteral("py"), QStringLiteral("ps1")};
    return QFileInfo(path).isFile() && extensions.contains(QFileInfo(path).suffix().toLower());
}

struct ScriptDirectives
{
    bool perFile = false;
    bool preserveSelection = false;
    bool processOnly = false;
    bool keep = false;
};

QString normalizedDirective(const QString& raw)
{
    QString directive = raw.trimmed();
    if (directive.startsWith(u'@'))
        directive.remove(0, 1);
    return directive.trimmed().toLower();
}

void applyScriptDirective(ScriptDirectives& state, const QString& raw)
{
    const QString name = normalizedDirective(raw);
    if (name == QStringLiteral("perfile")) state.perFile = true;
    else if (name == QStringLiteral("once")) state.perFile = false;
    else if (name == QStringLiteral("nodeselect")) state.preserveSelection = true;
    else if (name == QStringLiteral("admin") || name == QStringLiteral("hidden")
             || name == QStringLiteral("keep")) {
        state.processOnly = true;
        if (name == QStringLiteral("keep")) state.keep = true;
    }
}

void stripLeadingScriptDirectives(QString& text, ScriptDirectives& state,
                                 QStringList* extractedDirectives = nullptr)
{
    int offset = 0;
    bool found = false;
    while (offset < text.size()) {
        while (offset < text.size() && text.at(offset).isSpace()) ++offset;
        if (offset >= text.size() || text.at(offset) != u'@') break;
        int end = offset + 1;
        while (end < text.size() && !text.at(end).isSpace()) ++end;
        const QString name = normalizedDirective(text.mid(offset, end - offset));
        if (name != QStringLiteral("perfile") && name != QStringLiteral("once")
            && name != QStringLiteral("nodeselect") && name != QStringLiteral("admin")
            && name != QStringLiteral("hidden") && name != QStringLiteral("keep"))
            break;
        applyScriptDirective(state, name);
        if (extractedDirectives != nullptr)
            extractedDirectives->append(QLatin1Char('@') + name);
        found = true;
        offset = end;
    }
    if (found) text.remove(0, offset);
}

QString unquoteTarget(QString path)
{
    path = path.trimmed();
    if (path.size() >= 2 && path.startsWith(u'"') && path.endsWith(u'"'))
        path = path.mid(1, path.size() - 2);
    return path;
}

QString resolveToolbarTarget(const QString& source, const placeholders::Context& context,
                             const QString& dataDirectory, bool searchPath)
{
    const QString expanded = unquoteTarget(placeholders::expand(source, context, true).text);
    if (expanded.isEmpty())
        return {};
    QString resolved = IconResolver::resolvePath(expanded, dataDirectory);
    if (!QFileInfo::exists(resolved)) {
        const QString legacy = IconResolver::resolvePath(
            expanded, QFileInfo(ToolbarDefinitions::filePath()).absolutePath());
        if (QFileInfo::exists(legacy))
            resolved = legacy;
    }
    if (searchPath && !QFileInfo::exists(resolved)
        && !expanded.contains(u'/') && !expanded.contains(u'\\') && !expanded.contains(u':')) {
        const QString executable = QStandardPaths::findExecutable(expanded);
        if (!executable.isEmpty())
            resolved = executable;
    }
    return resolved;
}

void overrideSelection(placeholders::Context& context, const QStringList& paths)
{
    context.selectedPaths = paths;
    context.cursorPath = paths.value(0);
    if (QDir::cleanPath(context.leftDirectory).compare(QDir::cleanPath(context.activeDirectory), Qt::CaseInsensitive) == 0) {
        context.leftSelectedPaths = paths;
        context.leftCursorPath = context.cursorPath;
    }
    if (QDir::cleanPath(context.rightDirectory).compare(QDir::cleanPath(context.activeDirectory), Qt::CaseInsensitive) == 0) {
        context.rightSelectedPaths = paths;
        context.rightCursorPath = context.cursorPath;
    }
}

placeholders::LaunchOptions launchOptions(const ToolbarButtonDef& def, QWidget* parent)
{
    placeholders::LaunchOptions options;
    options.workingDirectory = ToolbarHost::resolvedToolbarPath(def.workingDirectory);
    options.runMode = def.runMode;
    options.waitForExit = def.waitForExit;
    options.throughShell = def.throughShell;
    options.closeShell = def.closeShell;
    options.parent = parent;
    options.loopMode = def.loopMode == ToolbarLoopMode::PerFile ? placeholders::LoopMode::PerFile
        : def.loopMode == ToolbarLoopMode::Once ? placeholders::LoopMode::Once : placeholders::LoopMode::Auto;
    options.directives = def.directives;
    return options;
}

} // namespace

ToolbarHost::ToolbarHost(QObject* parent) : QObject(parent),
    m_toolbarDataDirectory(Settings::dataDirectory()),
    m_dragToken(QUuid::createUuid().toString(QUuid::WithoutBraces)) {}

QString ToolbarHost::resolvedToolbarPath(const QString& path)
{
    if (path.isEmpty() || path.contains(u'%') || QFileInfo(path).isAbsolute())
        return path;
    const QString expanded = IconResolver::resolvePath(path, Settings::dataDirectory());
    if (QFileInfo::exists(expanded))
        return expanded;
    const QString base = QFileInfo(ToolbarDefinitions::filePath()).absolutePath();
    const QString candidate = IconResolver::resolvePath(path, base);
    return QFileInfo::exists(candidate) ? candidate : path;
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

void ToolbarHost::setScriptButtonRunner(ScriptButtonRunner runner)
{
    m_scriptButtonRunner = std::move(runner);
}

void ToolbarHost::setToolbarDataDirectory(const QString& directory)
{
    m_toolbarDataDirectory = directory;
}

QList<ToolbarButtonDef> ToolbarHost::searchableButtons() const
{
    QList<ToolbarButtonDef> result;
    const auto collect = [&result](const auto& self, const QList<ToolbarButtonDef>& buttons) -> void {
        for (const ToolbarButtonDef& button : buttons) {
            if (button.type != ToolbarButtonType::Separator && button.type != ToolbarButtonType::Submenu)
                result.append(button);
            self(self, button.children);
        }
    };
    for (const ToolbarDef& bar : m_lastDefs)
        if (!bar.dynamicDrives)
            collect(collect, bar.buttons);
    return result;
}

bool ToolbarHost::triggerButton(const QString& uid)
{
    for (ToolbarDef& bar : m_lastDefs) {
        if (!bar.dynamicDrives) {
            if (const auto* button = findButton(bar.buttons, uid)) {
                const ToolbarButtonDef copy = *button;
                return executeButton(copy, placeholderContext(), bar.reportErrors);
            }
        }
    }
    return false;
}

QList<ToolbarButtonDef>* ToolbarHost::buttonsAt(int defIndex, const QStringList& parentPath)
{
    if (defIndex < 0 || defIndex >= m_lastDefs.size())
        return nullptr;
    auto* buttons = &m_lastDefs[defIndex].buttons;
    for (const QString& uid : parentPath) {
        auto it = std::find_if(buttons->begin(), buttons->end(), [&uid](const ToolbarButtonDef& b) { return b.uid == uid; });
        if (it == buttons->end() || it->type != ToolbarButtonType::Submenu)
            return nullptr;
        buttons = &it->children;
    }
    return buttons;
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

    QWidget* widget = qobject_cast<QWidget*>(watched);
    if (widget != nullptr && widget->property("toolbarUid").isValid()) {
        if (event->type() == QEvent::MouseButtonPress) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton) {
                m_dragWidget = widget;
                m_dragStart = mouse->pos();
                m_dragUid = widget->property("toolbarUid").toString();
                m_dragActive = false;
            }
        } else if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
            leaveSubbar(qobject_cast<QToolBar*>(widget->parentWidget()));
            return true;
        } else if (event->type() == QEvent::MouseMove && m_dragWidget == widget) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            QToolBar* toolbar = qobject_cast<QToolBar*>(widget->parentWidget());
            const bool unlocked = toolbar != nullptr && toolbar->isMovable();
            if (!m_dragActive && (mouse->pos() - m_dragStart).manhattanLength() >= QApplication::startDragDistance()
                && ((mouse->modifiers() & Qt::AltModifier) != 0 || unlocked)) {
                m_dragActive = true;
                auto* drag = new QDrag(widget);
                auto* mime = new QMimeData();
                mime->setData(QLatin1String(kButtonMime), (m_dragToken + QLatin1Char('|') + m_dragUid).toUtf8());
                drag->setMimeData(mime);
                drag->exec(Qt::MoveAction);
                m_dragActive = false;
                m_dragWidget.clear();
                m_dragUid.clear();
                return true;
            }
        } else if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove) {
            auto* drag = static_cast<QDragMoveEvent*>(event);
            if (drag->mimeData()->hasUrls() || drag->mimeData()->hasFormat(QLatin1String(kButtonMime))) {
                drag->acceptProposedAction();
                QToolBar* toolbar = qobject_cast<QToolBar*>(widget->parentWidget());
                if (toolbar != nullptr) {
                    if (m_dropIndicator == nullptr) {
                        m_dropIndicator = new QWidget(toolbar);
                        m_dropIndicator->setStyleSheet(QStringLiteral("background:#3488ff;"));
                    }
                    const QPoint local = widget->mapTo(toolbar, drag->position().toPoint());
                    const QPoint center = toolbar->mapFromGlobal(widget->mapToGlobal(widget->rect().center()));
                    const bool before = toolbar->orientation() == Qt::Horizontal ? local.x() < center.x()
                                                                                 : local.y() < center.y();
                    const int axis = toolbar->orientation() == Qt::Horizontal
                        ? center.x() + (before ? -widget->width() / 2 : widget->width() / 2)
                        : center.y() + (before ? -widget->height() / 2 : widget->height() / 2);
                    m_dropIndicator->setGeometry(toolbar->orientation() == Qt::Horizontal
                        ? QRect(axis, 1, 3, toolbar->height() - 2)
                        : QRect(1, axis, toolbar->width() - 2, 3));
                    m_dropIndicator->show();
                }
                return true;
            }
        } else if (event->type() == QEvent::Drop) {
            auto* drop = static_cast<QDropEvent*>(event);
            if (m_dropIndicator != nullptr) m_dropIndicator->hide();
            const QByteArray payload = drop->mimeData()->data(QLatin1String(kButtonMime));
            QToolBar* toolbar = qobject_cast<QToolBar*>(widget->parentWidget());
            if (!payload.isEmpty() && toolbar != nullptr) {
                BarMapping* mapping = nullptr;
                for (BarMapping& candidate : m_barMappings)
                    if (candidate.toolbar == toolbar) { mapping = &candidate; break; }
                const QString text = QString::fromUtf8(payload);
                const int delimiter = text.indexOf(QLatin1Char('|'));
                if (mapping != nullptr && delimiter >= 0 && text.left(delimiter) == m_dragToken) {
                    QList<ToolbarButtonDef>* buttons = buttonsAt(mapping->defIndex, mapping->parentPath);
                    const QString sourceUid = text.mid(delimiter + 1);
                    const QString targetUid = widget->property("toolbarUid").toString();
                    if (buttons != nullptr) {
                        auto source = std::find_if(buttons->begin(), buttons->end(), [&sourceUid](const ToolbarButtonDef& b) { return b.uid == sourceUid; });
                        auto target = std::find_if(buttons->begin(), buttons->end(), [&targetUid](const ToolbarButtonDef& b) { return b.uid == targetUid; });
                        if (source != buttons->end() && target != buttons->end()) {
                            int insertion = static_cast<int>(std::distance(buttons->begin(), target));
                            const QPoint local = drop->position().toPoint();
                            const bool after = toolbar->orientation() == Qt::Horizontal
                                ? local.x() >= widget->width() / 2 : local.y() >= widget->height() / 2;
                            if (after) ++insertion;
                            const int sourceIndex = static_cast<int>(std::distance(buttons->begin(), source));
                            ToolbarButtonDef moved = *source;
                            buttons->removeAt(sourceIndex);
                            if (sourceIndex < insertion) --insertion;
                            buttons->insert(qBound(0, insertion, buttons->size()), moved);
                            persistAndRebuild();
                            drop->acceptProposedAction();
                            return true;
                        }
                    }
                }
            }
            const QString uid = widget->property("toolbarUid").toString();
            const QStringList paths = localDropPaths(drop->mimeData());
            if (!paths.isEmpty()) {
                std::optional<ToolbarButtonDef> target;
                for (const ToolbarDef& bar : std::as_const(m_lastDefs)) {
                    if (const ToolbarButtonDef* found = findButton(
                            const_cast<QList<ToolbarButtonDef>&>(bar.buttons), uid)) {
                        target = *found;
                        break;
                    }
                }
                if (target.has_value() && target->type != ToolbarButtonType::Submenu
                    && target->type != ToolbarButtonType::Separator) {
                    placeholders::Context context = placeholderContext();
                    overrideSelection(context, paths);
                    executeButton(*target, context, true);
                } else {
                    return QObject::eventFilter(watched, event);
                }
                drop->acceptProposedAction();
                return true;
            }
        }
    }

    QToolBar* toolbar = qobject_cast<QToolBar*>(watched);
    if (toolbar != nullptr) {
        if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
            leaveSubbar(toolbar);
            return true;
        }
        if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove) {
            auto* drag = static_cast<QDragMoveEvent*>(event);
            if (drag->mimeData()->hasUrls() || drag->mimeData()->hasFormat(QLatin1String(kButtonMime))) {
                drag->acceptProposedAction();
                if (m_dropIndicator == nullptr) {
                    m_dropIndicator = new QWidget(toolbar);
                    m_dropIndicator->setStyleSheet(QStringLiteral("background:#3488ff;"));
                }
                const QPoint pos = drag->position().toPoint();
                const bool horizontal = toolbar->orientation() == Qt::Horizontal;
                m_dropIndicator->setGeometry(horizontal ? QRect(pos.x(), 1, 3, toolbar->height() - 2)
                                                        : QRect(1, pos.y(), toolbar->width() - 2, 3));
                m_dropIndicator->show();
                return true;
            }
        } else if (event->type() == QEvent::DragLeave) {
            if (m_dropIndicator != nullptr) m_dropIndicator->hide();
        } else if (event->type() == QEvent::Drop) {
            auto* drop = static_cast<QDropEvent*>(event);
            if (m_dropIndicator != nullptr) m_dropIndicator->hide();
            BarMapping* mapping = nullptr;
            for (BarMapping& candidate : m_barMappings)
                if (candidate.toolbar == toolbar) { mapping = &candidate; break; }
            if (mapping == nullptr || mapping->defIndex < 0 || mapping->defIndex >= m_lastDefs.size())
                return QObject::eventFilter(watched, event);
            QList<ToolbarButtonDef>* buttons = buttonsAt(mapping->defIndex, mapping->parentPath);
            if (buttons == nullptr)
                return QObject::eventFilter(watched, event);
            const QPoint pos = drop->position().toPoint();
            int insertion = mapping->insertionEnd;
            for (QAction* action : toolbar->actions()) {
                const auto it = mapping->actionToButton.constFind(action);
                if (it == mapping->actionToButton.cend() || !action->isVisible()) continue;
                QWidget* buttonWidget = toolbar->widgetForAction(action);
                if (buttonWidget == nullptr || !buttonWidget->isVisible() || buttonWidget->geometry().isEmpty()) continue;
                const QPoint local = toolbar->mapFromGlobal(buttonWidget->mapToGlobal(buttonWidget->rect().center()));
                const bool before = toolbar->orientation() == Qt::Horizontal
                    ? (toolbar->layoutDirection() == Qt::RightToLeft ? pos.x() > local.x() : pos.x() < local.x())
                    : pos.y() < local.y();
                if (before) { insertion = it.value(); break; }
                insertion = it.value() + 1;
            }
            const QByteArray payload = drop->mimeData()->data(QLatin1String(kButtonMime));
            if (!payload.isEmpty()) {
                const QString text = QString::fromUtf8(payload);
                const int delimiter = text.indexOf(QLatin1Char('|'));
                if (delimiter >= 0 && text.left(delimiter) == m_dragToken) {
                    const QString uid = text.mid(delimiter + 1);
                    auto source = std::find_if(buttons->begin(), buttons->end(), [&uid](const ToolbarButtonDef& b) { return b.uid == uid; });
                    if (source != buttons->end()) {
                        const int sourceIndex = static_cast<int>(std::distance(buttons->begin(), source));
                        ToolbarButtonDef moved = *source;
                        buttons->removeAt(sourceIndex);
                        if (sourceIndex < insertion) --insertion;
                        buttons->insert(qBound(0, insertion, buttons->size()), moved);
                        persistAndRebuild();
                        drop->acceptProposedAction();
                        return true;
                    }
                }
            }
            const QStringList paths = localDropPaths(drop->mimeData());
            if (!paths.isEmpty()) {
                const QString source = paths.first();
                if (paths.size() == 1 && creatableTarget(source)) {
                    const QString suffix = QFileInfo(source).suffix().toLower();
                    ToolbarButtonDef button;
                    button.uid = QUuid::createUuid().toString(QUuid::WithoutBraces);
                    button.label = QFileInfo(source).completeBaseName();
                    button.workingDirectory = QStringLiteral("%P");
                    if (suffix == QStringLiteral("lua")) {
                        button.type = ToolbarButtonType::Script;
                        button.scriptMode = ToolbarScriptMode::File;
                        button.scriptPath = source;
                    } else {
                        button.type = ToolbarButtonType::Program;
                        if (suffix == QStringLiteral("lnk"))
                            button.iconPath = source;
                        button.command = suffix == QStringLiteral("py") ? QStringLiteral("python.exe")
                            : suffix == QStringLiteral("ps1") ? QStringLiteral("powershell.exe")
                            : source;
                        button.arguments = suffix == QStringLiteral("exe") || suffix == QStringLiteral("lnk")
                            ? QStringList{QStringLiteral("%f")}
                            : suffix == QStringLiteral("py") ? QStringList{source, QStringLiteral("%f")}
                            : suffix == QStringLiteral("ps1") ? QStringList{QStringLiteral("-NoProfile"), QStringLiteral("-File"), source, QStringLiteral("%f")}
                            : QStringList{QStringLiteral("%f")};
                        if (suffix == QStringLiteral("bat") || suffix == QStringLiteral("cmd"))
                            button.throughShell = true;
                    }
                    buttons->insert(qBound(0, insertion, buttons->size()), button);
                    persistAndRebuild();
                } else if (paths.size() == 1) {
                    auto* target = buttonsAt(mapping->defIndex, mapping->parentPath);
                    if (target != nullptr) {
                        ToolbarButtonDef button;
                        button.uid = QUuid::createUuid().toString(QUuid::WithoutBraces);
                        button.type = ToolbarButtonType::Program;
                        button.label = QFileInfo(source).completeBaseName();
                        button.command = source;
                        button.arguments = {QStringLiteral("%f")};
                        button.workingDirectory = QStringLiteral("%P");
                        target->insert(qBound(0, insertion, target->size()), button);
                        persistAndRebuild();
                    }
                }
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

void ToolbarHost::launchProgram(const ToolbarButtonDef& def, bool reportErrors,
                                const placeholders::Context* context)
{
    const placeholders::Context snapshot = context != nullptr ? *context : placeholderContext();
    placeholders::LaunchOptions options = launchOptions(def, m_window.data());
    QString command = def.command.trimmed();
    ScriptDirectives textDirectives;
    QStringList commandDirectives;
    stripLeadingScriptDirectives(command, textDirectives, &commandDirectives);
    options.directives.append(commandDirectives);

    const bool hasTemplate = command.contains(u'%') || command.contains(QStringLiteral("$("))
        || command.contains(QStringLiteral("$[")) || command.contains(u'{');
    const QStringList commandWords = QProcess::splitCommand(command);
    if (!hasTemplate && (QFileInfo::exists(command) || commandWords.size() <= 1)) {
        // Resolve the same directive-free source used by targetPath() before
        // handing it to the launcher, so it cannot depend on process cwd.
        command = resolveToolbarTarget(command, snapshot, m_toolbarDataDirectory, true);
    } else {
        command = resolvedToolbarPath(command);
    }
    QString suffix = QFileInfo(command).suffix().toLower();
    if (suffix == QStringLiteral("lnk")) {
        const auto target = win::resolveShortcut(command);
        if (target) {
            command = *target;
            suffix = QFileInfo(command).suffix().toLower();
        }
    }
    if (suffix == QStringLiteral("bat") || suffix == QStringLiteral("cmd")) {
        // QProcess cannot execute command scripts directly; the executor's
        // generated batch wrapper safely forwards the argument vector.
        options.throughShell = true;
    }
    const placeholders::LaunchResult result = placeholders::launchDetailed(
        command, def.arguments, options, snapshot);
    if (!result.success || result.cancelled) {
        qWarning() << "ToolbarHost: failed to launch" << def.command << result.error;
        const QString message =
            result.error.isEmpty() ? tr("Failed to start \"%1\"").arg(def.command) : result.error;
        if (m_window != nullptr && m_window->statusBar() != nullptr) {
            m_window->statusBar()->showMessage(message, 5000);
        }
        if (reportErrors && m_window != nullptr) {
            QMessageBox::warning(m_window, tr("Toolbar"), message);
        }
    }
}

QString ToolbarHost::targetPath(const ToolbarButtonDef& def, const placeholders::Context& context) const
{
    if (def.type == ToolbarButtonType::Script && def.scriptMode == ToolbarScriptMode::Inline)
        return {};
    QString source = def.type == ToolbarButtonType::Script && !def.scriptPath.isEmpty()
        ? def.scriptPath : def.command;
    ScriptDirectives directives;
    stripLeadingScriptDirectives(source, directives);
    QString resolved = resolveToolbarTarget(source, context, m_toolbarDataDirectory,
                                            def.type == ToolbarButtonType::Program);
    if (def.type == ToolbarButtonType::Program
        && QFileInfo(resolved).suffix().compare(QStringLiteral("lnk"), Qt::CaseInsensitive) == 0) {
        const auto target = win::resolveShortcut(resolved);
        if (target)
            return *target;
    }
    return resolved;
}

bool ToolbarHost::targetMissing(const ToolbarButtonDef& def, const placeholders::Context& context,
                                QString* path) const
{
    if (def.type == ToolbarButtonType::Action || def.type == ToolbarButtonType::Separator
        || def.type == ToolbarButtonType::Submenu)
        return false;
    const QString resolved = targetPath(def, context);
    if (path != nullptr)
        *path = resolved;
    if (def.type == ToolbarButtonType::Script && def.scriptMode == ToolbarScriptMode::Inline)
        return false;
    if (def.type == ToolbarButtonType::Program) {
        // Shell built-ins and command-line templates must reach the launcher;
        // a filesystem preflight cannot validate them as one literal path.
        QString command = def.command;
        ScriptDirectives directives;
        for (const QString& directive : def.directives)
            applyScriptDirective(directives, directive);
        stripLeadingScriptDirectives(command, directives);
        for (QString argument : def.arguments)
            stripLeadingScriptDirectives(argument, directives);
        command = placeholders::expand(command, context, true).text.trimmed();
        if (def.throughShell || def.runMode == 1 || def.runMode == 2 || directives.keep)
            return false;
        if (QFileInfo::exists(resolved))
            return false;
        const QStringList words = QProcess::splitCommand(command);
        if (words.size() > 1) {
            const QString first = words.first();
            if ((!first.contains(u'/') && !first.contains(u'\\') && !first.contains(u':'))
                || (command.startsWith(u'"') && command.indexOf(u'"', 1) < command.size() - 1))
                return false;
        }
    }
    if (resolved.isEmpty())
        return true;
    return !QFileInfo::exists(resolved);
}

bool ToolbarHost::recoverMissingTarget(const ToolbarButtonDef& def, const QString& path)
{
    if (m_window == nullptr)
        return false;
    const QString title = tr("Missing toolbar target");
    const auto choice = QMessageBox::question(m_window.data(), title,
        tr("The target was not found:\n%1\n\nChoose a replacement file or edit the button?").arg(path),
        QMessageBox::Open | QMessageBox::Apply | QMessageBox::Cancel, QMessageBox::Open);
    if (choice == QMessageBox::Open) {
        const QString replacement = QFileDialog::getOpenFileName(m_window.data(), title);
        if (!replacement.isEmpty()) {
            for (ToolbarDef& bar : m_lastDefs) {
                if (ToolbarButtonDef* target = findButton(bar.buttons, def.uid)) {
                    if (target->type == ToolbarButtonType::Script) target->scriptPath = replacement;
                    else target->command = replacement;
                    persistAndRebuild();
                    return true;
                }
            }
        }
    } else if (choice == QMessageBox::Apply) {
        editButton(def.uid);
    }
    return false;
}

void ToolbarHost::runScript(const ToolbarButtonDef& def, bool reportErrors,
                            const placeholders::Context* context)
{
    const placeholders::Context ctx = context != nullptr ? *context : placeholderContext();
    ToolbarButtonDef effectiveDef = def;
    ScriptDirectives directives;
    directives.perFile = def.loopMode == ToolbarLoopMode::PerFile;
    for (const QString& directive : def.directives)
        applyScriptDirective(directives, directive);
    // command is metadata even for inline buttons; inlineCode is Lua source
    // and must never be parsed as launcher directives.
    stripLeadingScriptDirectives(effectiveDef.command, directives);
    if (!effectiveDef.scriptPath.isEmpty())
        stripLeadingScriptDirectives(effectiveDef.scriptPath, directives);
    effectiveDef.arguments.clear();
    for (QString argument : def.arguments) {
        const QString original = argument;
        stripLeadingScriptDirectives(argument, directives);
        if (argument.trimmed().isEmpty() && argument != original)
            continue;
        effectiveDef.arguments.append(argument);
    }
    effectiveDef.loopMode = directives.perFile ? ToolbarLoopMode::PerFile : ToolbarLoopMode::Once;
    effectiveDef.directives = {directives.perFile ? QStringLiteral("perfile") : QStringLiteral("once")};
    // The in-process Lua runner preserves selection already; it has no
    // automatic post-run deselection. Keep this explicit for custom runners.
    if (directives.preserveSelection)
        effectiveDef.directives.append(QStringLiteral("nodeselect"));
    const QString scriptPath = targetPath(effectiveDef, ctx);
    if (def.scriptMode != ToolbarScriptMode::Inline && scriptPath.isEmpty())
    {
        qWarning() << "ToolbarHost: script button with an empty path";
        return;
    }
    QStringList arguments;
    arguments.reserve(effectiveDef.arguments.size());
    QString error;
    bool ok = false;
    // Elevation and console/window modes belong to an external process.
    // Running this Lua callback cannot satisfy them, so report the limitation.
    if (directives.processOnly)
        error = tr("@admin, @hidden and @keep require an external process and are not supported by in-process toolbar Lua scripts.");
    QStringList invocations;
    if (directives.perFile) {
        invocations = ctx.selectedPaths;
        if (invocations.isEmpty() && !ctx.cursorPath.isEmpty())
            invocations.append(ctx.cursorPath);
    }
    if (invocations.isEmpty())
        invocations.append(QString{});
    ok = error.isEmpty();
    for (const QString& file : std::as_const(invocations)) {
        if (!ok) break;
        placeholders::Context invocationContext = ctx;
        if (!file.isEmpty())
            overrideSelection(invocationContext, {file});
        arguments.clear();
        arguments.reserve(effectiveDef.arguments.size());
        for (const QString& argument : effectiveDef.arguments)
            arguments.append(placeholders::expand(argument, invocationContext).text);
        ToolbarButtonDef runnerDef = effectiveDef;
        if (runnerDef.scriptMode == ToolbarScriptMode::File) {
            runnerDef.scriptPath = scriptPath;
            if (runnerDef.command.isEmpty()) runnerDef.command = scriptPath;
        }
        const bool invocationOk = m_scriptButtonRunner
            ? m_scriptButtonRunner(runnerDef, arguments, invocationContext, &error)
            : (m_scriptRunner && m_scriptRunner(scriptPath, arguments, &error));
        if (!invocationOk) {
            ok = false;
            break;
        }
    }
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

bool ToolbarHost::executeButton(const ToolbarButtonDef& def, const placeholders::Context& context,
                                bool reportErrors)
{
    QString missing;
    if (targetMissing(def, context, &missing)) {
        recoverMissingTarget(def, missing);
        return false;
    }
    switch (def.type) {
    case ToolbarButtonType::Action: {
        QAction* original = m_actions.value(def.id);
        if (original == nullptr || !original->isEnabled())
            return false;
        if (!def.parameters.isEmpty() && m_commandDispatcher) {
            QStringList expanded;
            for (const QString& parameter : def.parameters)
                expanded.append(placeholders::expand(parameter, context).text);
            if (m_commandDispatcher(def.id, expanded))
                return true;
        }
        original->trigger();
        return true;
    }
    case ToolbarButtonType::Program:
        launchProgram(def, reportErrors, &context);
        return true;
    case ToolbarButtonType::Script:
        runScript(def, reportErrors, &context);
        return true;
    case ToolbarButtonType::Submenu:
    case ToolbarButtonType::Separator:
        return false;
    }
    return false;
}

QAction* ToolbarHost::makeButtonAction(const ToolbarButtonDef& def, QObject* parent, bool reportErrors)
{
    if (def.type == ToolbarButtonType::Separator) {
        return nullptr;
    }

    auto* action = new QAction(parent);
    action->setProperty("toolbarUid", def.uid);
    switch (def.type) {
    case ToolbarButtonType::Action: {
        QAction* const original = m_actions.value(def.id);
        QIcon icon = iconFromPath(def.iconPath, def.iconIndex, parent);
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
                if (host != nullptr && originalPtr != nullptr && originalPtr->isEnabled())
                    host->executeButton(def, host->placeholderContext(), false);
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
        const QString target = targetPath(def, placeholderContext());
        QString iconTarget = QFileInfo(def.command).suffix().compare(QStringLiteral("lnk"), Qt::CaseInsensitive) == 0
            ? IconResolver::resolvePath(def.command, m_toolbarDataDirectory) : target;
        if (def.iconPath.isEmpty()) {
            for (const QString& argument : def.arguments) {
                const QString suffix = QFileInfo(argument).suffix().toLower();
                if ((suffix == QStringLiteral("py") || suffix == QStringLiteral("ps1")
                     || suffix == QStringLiteral("bat") || suffix == QStringLiteral("cmd"))
                    && QFileInfo::exists(argument)) {
                    iconTarget = argument;
                    break;
                }
            }
        }
        const int iconSize = logicalIconSize(parent);
        QIcon icon = IconResolver::resolve(def.iconPath, def.iconIndex, {}, iconTarget,
            m_toolbarDataDirectory, iconSize, applicationDevicePixelRatio(), fallbackIcon(parent, QStyle::SP_FileDialogContentsView));
        action->setIcon(icon);
        QString label = def.label;
        if (label.isEmpty()) {
            label = QFileInfo(def.command).fileName();
        }
        action->setText(label.isEmpty() ? tr("Program") : label);
        QString tooltip = !def.tooltip.isEmpty() ? def.tooltip : def.command;
        QString missing;
        if (targetMissing(def, placeholderContext(), &missing)) {
            tooltip += tr("\n[File not found: %1]").arg(missing);
            action->setIcon(IconResolver::withWarning(icon, iconSize, applicationDevicePixelRatio()));
        }
        action->setToolTip(tooltip);
        if (!def.shortcut.isEmpty()) {
            action->setShortcut(QKeySequence(def.shortcut));
        }
        const QPointer<ToolbarHost> host(this);
        connect(action, &QAction::triggered, action, [host, def, reportErrors] {
            if (host != nullptr)
                host->executeButton(def, host->placeholderContext(), reportErrors);
        });
        break;
    }
    case ToolbarButtonType::Script: {
        const QString target = targetPath(def, placeholderContext());
        const int iconSize = logicalIconSize(parent);
        QIcon icon = IconResolver::resolve(def.iconPath, def.iconIndex, {}, target,
            m_toolbarDataDirectory, iconSize, applicationDevicePixelRatio(), fallbackIcon(parent, QStyle::SP_FileDialogContentsView));
        action->setIcon(icon);
        QString label = def.label;
        if (label.isEmpty()) {
            label = QFileInfo(def.command).fileName();
        }
        action->setText(label.isEmpty() ? tr("Script") : label);
        QString tooltip = !def.tooltip.isEmpty() ? def.tooltip : target;
        QString missing;
        if (targetMissing(def, placeholderContext(), &missing)) {
            tooltip += tr("\n[File not found: %1]").arg(missing);
            action->setIcon(IconResolver::withWarning(icon, iconSize, applicationDevicePixelRatio()));
        }
        action->setToolTip(tooltip);
        if (!def.shortcut.isEmpty()) {
            action->setShortcut(QKeySequence(def.shortcut));
        }
        const QPointer<ToolbarHost> host(this);
        connect(action, &QAction::triggered, action, [host, def, reportErrors] {
            if (host != nullptr)
                host->executeButton(def, host->placeholderContext(), reportErrors);
        });
        break;
    }
    case ToolbarButtonType::Submenu: {
        QIcon icon = iconFromPath(def.iconPath, def.iconIndex, parent);
        if (icon.isNull()) {
            icon = fallbackIcon(parent, QStyle::SP_FileDialogContentsView);
        }
        action->setIcon(icon);
        action->setText(!def.label.isEmpty() ? def.label : tr("Submenu"));
        action->setToolTip(def.tooltip);
        if (!def.shortcut.isEmpty()) {
            action->setShortcut(QKeySequence(def.shortcut));
        }
        if (def.submenuMode == ToolbarSubmenuMode::Flyout)
            action->setMenu(makeSubmenu(def, parent));
        else {
            const QPointer<ToolbarHost> host(this);
            connect(action, &QAction::triggered, action, [host, uid = def.uid] {
                if (host != nullptr) host->enterSubbar(uid);
            });
        }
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
    const QIcon icon = iconFromPath(def.iconPath, def.iconIndex, parent);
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
            if (QWidget* widget = toolbar->widgetForAction(action)) {
                widget->setProperty("toolbarUid", def.uid);
                widget->installEventFilter(this);
                widget->setAcceptDrops(true);
            }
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
    // Must run before the old bars are deleted: a generated bar hidden
    // through Qt's built-in toolbar menu (or a restored window state) is
    // otherwise recreated from its still-enabled settings key below.
    migrateHiddenGeneratedBars(window);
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
    QSet<QString> usedUids;
    for (ToolbarDef& bar : m_lastDefs)
        ensureIdentities(bar.buttons, usedUids);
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
            const QStringList parentPath = m_subbarPaths.value(index);
            QList<ToolbarButtonDef>* visibleButtons = buttonsAt(index, parentPath);
            if (visibleButtons == nullptr)
                visibleButtons = &m_lastDefs[index].buttons;
            QList<QList<int>> segmentIndexes;
            if (def.dynamicDrives) {
                segmentIndexes.append(QList<int>{});
            } else {
                QList<int> currentIndexes;
                for (int buttonIndex = 0; buttonIndex < visibleButtons->size(); ++buttonIndex) {
                    const ToolbarButtonDef& button = visibleButtons->at(buttonIndex);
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
                segment.append(visibleButtons->at(buttonIndex));
            }
            const bool emptySubbar = !parentPath.isEmpty() && segmentIndexes.size() == 1
                && segmentButtonIndexes.isEmpty();
            if (segment.isEmpty() && !def.dynamicDrives && !emptySubbar) {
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
            toolbar->setAcceptDrops(true);
            toolbar->installEventFilter(this);
            toolbar->setFocusPolicy(Qt::StrongFocus);
            if (def.flat) {
                installFlatButtonStyle(toolbar);
            }
            if (def.dynamicDrives) {
                populateDriveButtons(toolbar);
            } else {
                if (!parentPath.isEmpty()) {
                    auto* back = new QAction(tr("← Back"), toolbar);
                    back->setProperty("toolbarBack", true);
                    connect(back, &QAction::triggered, this, [this, toolbar] { leaveSubbar(toolbar); });
                    toolbar->addAction(back);
                }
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
                mapping.parentPath = parentPath;
                mapping.insertionEnd = segmentButtonIndexes.isEmpty()
                    ? visibleButtons->size() : segmentButtonIndexes.last() + 1;
                const QList<QAction*> actions = toolbar->actions();
                qsizetype actionPos = 0;
                if (!parentPath.isEmpty() && !actions.isEmpty())
                    ++actionPos; // Back button is not part of the model.
                for (const int buttonIndex : segmentButtonIndexes) {
                    // addWidget() also inserts a QWidgetAction for a spacer.
                    // Consume it to keep every later model index aligned.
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
    emit definitionsChanged();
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

void ToolbarHost::scheduleRebuild()
{
    if (m_rebuildPending)
        return;
    m_rebuildPending = true;
    QTimer::singleShot(0, this, [this] {
        m_rebuildPending = false;
        if (m_window != nullptr)
            rebuild(m_window.data(), m_lastDefs, m_baseIconSize);
    });
}

void ToolbarHost::enterSubbar(const QString& uid)
{
    for (int index = 0; index < m_lastDefs.size(); ++index) {
        if (ToolbarButtonDef* button = findButton(m_lastDefs[index].buttons, uid);
            button != nullptr && button->type == ToolbarButtonType::Submenu
            && button->submenuMode == ToolbarSubmenuMode::Subbar) {
            QStringList path = m_subbarPaths.value(index);
            path.append(uid);
            m_subbarPaths.insert(index, path);
            scheduleRebuild();
            return;
        }
    }
}

void ToolbarHost::leaveSubbar(QToolBar* toolbar)
{
    if (toolbar == nullptr)
        return;
    for (const BarMapping& mapping : std::as_const(m_barMappings)) {
        if (mapping.toolbar == toolbar && !mapping.parentPath.isEmpty()) {
            QStringList path = mapping.parentPath;
            path.removeLast();
            m_subbarPaths.insert(mapping.defIndex, path);
            scheduleRebuild();
            return;
        }
    }
}

void ToolbarHost::editButton(const QString& uid)
{
    const QString buttonUid = uid;
    for (ToolbarDef& bar : m_lastDefs) {
        if (ToolbarButtonDef* button = findButton(bar.buttons, buttonUid)) {
            const QStringList ids = m_actions.keys();
            ToolbarButtonDef edited = *button;
            const QPointer<ToolbarHost> host(this);
            const ToolbarEditorDialog::ContextProvider provider = [host] {
                return host != nullptr ? host->placeholderContext() : placeholders::Context{};
            };
            bool changed = false;
            switch (edited.type) {
            case ToolbarButtonType::Action: changed = ToolbarEditorDialog::editActionButton(m_window.data(), edited, ids); break;
            case ToolbarButtonType::Program: changed = ToolbarEditorDialog::editProgramButton(m_window.data(), edited, provider); break;
            case ToolbarButtonType::Script: changed = ToolbarEditorDialog::editScriptButton(m_window.data(), edited, provider); break;
            case ToolbarButtonType::Submenu: changed = ToolbarEditorDialog::editSubmenuButton(m_window.data(), edited, ids, {}, provider); break;
            case ToolbarButtonType::Separator: changed = ToolbarEditorDialog::editSeparatorButton(m_window.data(), edited); break;
            }
            // A modal editor can process a rebuild or host destruction. Never
            // retain a reference into m_lastDefs across its event loop.
            if (host != nullptr && changed) {
                for (ToolbarDef& currentBar : host->m_lastDefs) {
                    if (ToolbarButtonDef* current = findButton(currentBar.buttons, buttonUid)) {
                        *current = edited;
                        host->persistAndRebuild();
                        break;
                    }
                }
            }
            return;
        }
    }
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
    hotBar->setProperty("generatedToolbar", QStringLiteral("hotpaths"));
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
    installGeneratedBarMenu(hotBar, QStringLiteral("toolbars/hotPathsBar"),
                            QVariant(QStringLiteral("off")), QVariant(QStringLiteral("top")),
                            QVariant(QStringLiteral("off")));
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
    fBar->setProperty("generatedToolbar", QStringLiteral("fkeys"));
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
        {"F1 Help", "keyboardShortcuts"}, {"F2 Rename", "rename"},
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
    installGeneratedBarMenu(fBar, QStringLiteral("toolbars/fKeyBar"), QVariant(false), QVariant(true),
                            QVariant(true));
}

void ToolbarHost::installGeneratedBarMenu(QToolBar* bar, const QString& settingsKey,
                                          const QVariant& disabledValue, const QVariant& enabledValue,
                                          const QVariant& defaultValue)
{
    bar->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(bar, &QWidget::customContextMenuRequested, this,
            [this, bar, settingsKey, disabledValue, enabledValue, defaultValue](const QPoint& position) {
        const QPoint globalPosition = bar->mapToGlobal(position);
        bool changed = false;
        // Parent the menu to the main window, not the toolbar: a rebuild
        // triggered from a menu item deletes toolbars, and a menu parented
        // to one of them would be destroyed while its exec() loop is still
        // running.
        QMenu menu(m_window.data());
        QAction* toggle = menu.addAction(bar->windowTitle());
        toggle->setCheckable(true);
        toggle->setChecked(Settings::instance().value(settingsKey, defaultValue) == enabledValue);
        connect(toggle, &QAction::toggled, &menu,
                [settingsKey, disabledValue, enabledValue, &changed](bool checked) {
            Settings::instance().setValue(settingsKey, checked ? enabledValue : disabledValue);
            changed = true;
        });
        menu.exec(globalPosition);
        // Deferred until after the menu (and this context-menu handler) has
        // returned: rebuilding synchronously would delete the bar whose
        // signal is still on the stack.
        if (changed)
        {
            scheduleRebuild();
        }
    });
}

void ToolbarHost::migrateHiddenGeneratedBars(QMainWindow* window)
{
    QSet<const QToolBar*> inspected;
    const auto inspect = [&inspected](QToolBar* bar) {
        if (bar == nullptr || inspected.contains(bar))
        {
            return;
        }
        inspected.insert(bar);
        // isHidden(), not !isVisible(): a bar inside a not-yet-shown window
        // is not visible without having been explicitly hidden.
        if (!bar->isHidden())
        {
            return;
        }
        const QString generated = bar->property("generatedToolbar").toString();
        if (generated == QStringLiteral("fkeys"))
        {
            if (Settings::instance().value(QStringLiteral("toolbars/fKeyBar"), true).toBool())
            {
                Settings::instance().setValue(QStringLiteral("toolbars/fKeyBar"), false);
            }
        }
        else if (generated == QStringLiteral("hotpaths"))
        {
            if (Settings::instance()
                    .value(QStringLiteral("toolbars/hotPathsBar"), QStringLiteral("off"))
                    .toString()
                == QStringLiteral("top"))
            {
                Settings::instance().setValue(QStringLiteral("toolbars/hotPathsBar"),
                                              QStringLiteral("off"));
            }
        }
    };
    for (const QPointer<QToolBar>& toolbarPtr : std::as_const(m_toolbars))
    {
        inspect(toolbarPtr.data());
    }
    if (window != nullptr)
    {
        const QList<QToolBar*> bars = window->findChildren<QToolBar*>();
        for (QToolBar* bar : bars)
        {
            inspect(bar);
        }
    }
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
    QList<ToolbarButtonDef>* buttons = foundMapping != nullptr
        ? buttonsAt(foundMapping->defIndex, foundMapping->parentPath) : nullptr;
    const bool hasButton = buttons != nullptr && buttonIndex >= 0 && buttonIndex < buttons->size();
    const QString uid = hasButton ? buttons->at(buttonIndex).uid : QString{};
    const int defIndex = foundMapping != nullptr ? foundMapping->defIndex : -1;
    const QStringList parentPath = foundMapping != nullptr ? foundMapping->parentPath : QStringList{};
    if (hasButton)
    {
        QAction* editAction = menu.addAction(tr("Edit..."));
        connect(editAction, &QAction::triggered, this, [this, uid] { editButton(uid); });

        QAction* deleteAction = menu.addAction(tr("Delete"));
        connect(deleteAction, &QAction::triggered, this, [this, defIndex, parentPath, uid] {
            if (auto* target = buttonsAt(defIndex, parentPath)) {
                const auto it = std::find_if(target->begin(), target->end(), [&uid](const ToolbarButtonDef& b) { return b.uid == uid; });
                if (it != target->end()) { target->erase(it); persistAndRebuild(); }
            }
        });

        QAction* duplicateAction = menu.addAction(tr("Duplicate"));
        connect(duplicateAction, &QAction::triggered, this, [this, defIndex, parentPath, uid] {
            if (auto* target = buttonsAt(defIndex, parentPath)) {
                const auto it = std::find_if(target->begin(), target->end(), [&uid](const ToolbarButtonDef& b) { return b.uid == uid; });
                if (it != target->end()) {
                    ToolbarButtonDef copy = *it; renewIdentity(copy);
                    target->insert(static_cast<int>(std::distance(target->begin(), it)) + 1, copy);
                    persistAndRebuild();
                }
            }
        });

        QAction* moveLeft = menu.addAction(tr("Move Left"));
        moveLeft->setEnabled(buttonIndex > 0);
        connect(moveLeft, &QAction::triggered, this, [this, defIndex, parentPath, uid] {
            if (auto* target = buttonsAt(defIndex, parentPath)) {
                const auto it = std::find_if(target->begin(), target->end(), [&uid](const ToolbarButtonDef& b) { return b.uid == uid; });
                const int index = static_cast<int>(std::distance(target->begin(), it));
                if (it != target->end() && index > 0) { target->swapItemsAt(index, index - 1); persistAndRebuild(); }
            }
        });

        QAction* moveRight = menu.addAction(tr("Move Right"));
        moveRight->setEnabled(buttonIndex >= 0 && buttons != nullptr && buttonIndex + 1 < buttons->size());
        connect(moveRight, &QAction::triggered, this, [this, defIndex, parentPath, uid] {
            if (auto* target = buttonsAt(defIndex, parentPath)) {
                const auto it = std::find_if(target->begin(), target->end(), [&uid](const ToolbarButtonDef& b) { return b.uid == uid; });
                const int index = static_cast<int>(std::distance(target->begin(), it));
                if (it != target->end() && index + 1 < target->size()) { target->swapItemsAt(index, index + 1); persistAndRebuild(); }
            }
        });

        QAction* copyAction = menu.addAction(tr("Copy Button"));
        connect(copyAction, &QAction::triggered, this, [this, defIndex, parentPath, uid] {
            if (auto* target = buttonsAt(defIndex, parentPath)) {
                for (const ToolbarButtonDef& item : std::as_const(*target))
                    if (item.uid == uid) {
                        m_buttonClipboardJson = serializeToolbarButton(item);
                        QApplication::clipboard()->setText(QString::fromUtf8(m_buttonClipboardJson));
                        break;
                    }
            }
        });

        menu.addSeparator();
    }

    const bool hasClipboard = !QApplication::clipboard()->text().trimmed().isEmpty()
        || !m_buttonClipboardJson.isEmpty();
    if (hasClipboard)
    {
        QAction* pasteAction = menu.addAction(tr("Paste Button"));
        connect(pasteAction, &QAction::triggered, this, [this, defIndex, parentPath, buttonIndex, hasButton] {
            if (defIndex < 0) return;
            QByteArray data = QApplication::clipboard()->text().trimmed().toUtf8();
            if (data.isEmpty()) data = m_buttonClipboardJson;
            ToolbarButtonDef copy;
            if (!deserializeToolbarButton(data, &copy)) return;
            renewIdentity(copy);
            if (auto* target = buttonsAt(defIndex, parentPath)) {
                const int insertion = hasButton ? buttonIndex + 1 : target->size();
                target->insert(qBound(0, insertion, target->size()), copy);
                persistAndRebuild();
            }
        });
    }

    if (foundMapping != nullptr && !m_lastDefs[defIndex].dynamicDrives) {
        QAction* lockAction = menu.addAction(tr("Lock Toolbars"));
        lockAction->setCheckable(true);
        lockAction->setChecked(!m_lastDefs[defIndex].movable);
        connect(lockAction, &QAction::toggled, this, [this, defIndex](bool locked) {
            if (defIndex >= 0 && defIndex < m_lastDefs.size()) {
                m_lastDefs[defIndex].movable = !locked;
                persistAndRebuild();
            }
        });
    }

    QAction* customizeAction = menu.addAction(tr("Customize Toolbars..."));
    connect(customizeAction, &QAction::triggered, this, [this] {
        if (m_window == nullptr)
        {
            return;
        }
        if (auto* existing = m_window->findChild<ToolbarEditorDialog*>())
        {
            existing->show();
            existing->raise();
            existing->activateWindow();
            return;
        }
        const QPointer<ToolbarHost> host(this);
        QStringList knownIds = m_actions.keys();
        std::sort(knownIds.begin(), knownIds.end());
        auto* dialog = new ToolbarEditorDialog(knownIds, m_window.data());
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowModality(Qt::NonModal);
        dialog->setContextProvider([host] {
            return host != nullptr ? host->placeholderContext() : placeholders::Context{};
        });
        // Rebuild only when the editor saved (Accepted), and defer it out
        // of this menu's exec() frame (see persistAndRebuild).
        connect(dialog, &QDialog::accepted, this, [host] {
            if (host == nullptr)
            {
                return;
            }
            QTimer::singleShot(0, host.data(), [host] {
                if (host != nullptr && host->m_window != nullptr)
                {
                    host->rebuild(host->m_window.data(), ToolbarDefinitions::load(), host->m_baseIconSize);
                }
            });
        });
        dialog->show();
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

    // Loading owns JSON/XML migration and backup recovery. An existing but
    // invalid document must not be replaced by the built-in layout.
    const QString jsonPath = ToolbarDefinitions::filePath();
    const QString xmlPath = ToolbarDefinitions::legacyFilePath();
    const bool hasSavedDefinitions = QFileInfo::exists(jsonPath)
        || QFileInfo::exists(jsonPath + QStringLiteral(".bak"))
        || QFileInfo::exists(xmlPath)
        || QFileInfo::exists(xmlPath + QStringLiteral(".bak"));
    QList<ToolbarDef> defs = ToolbarDefinitions::load();
    if (!hasSavedDefinitions) {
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
