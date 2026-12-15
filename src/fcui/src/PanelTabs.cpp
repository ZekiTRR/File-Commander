#include "fcui/PanelTabs.h"

#include "AppearanceRuntime.h"
#include "fccore/Settings.h"
#include "fcui/PanelWidget.h"

#include <QApplication>
#include <QDir>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QEvent>
#include <QMimeData>
#include <QColor>
#include <QColorDialog>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QContextMenuEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPen>
#include <QPixmap>
#include <QResizeEvent>
#include <QScopeGuard>
#include <QStyle>
#include <QStyleOptionTab>
#include <QSet>
#include <QShowEvent>
#include <QShortcut>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QMetaType>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <utility>

namespace fc {
namespace {

const char tabMimeType[] = "application/x-filecommander-tab";

// Live tabs widgets, so a drop can validate the source pointer carried in the
// drag payload (same process, pointer never crosses a process boundary).
QSet<PanelTabs*>& livePanels()
{
    static QSet<PanelTabs*> panels;
    return panels;
}

bool panelProp(const PanelWidget* panel, const char* name)
{
    return panel != nullptr && panel->property(name).toBool();
}

QList<TabGroupDef> loadTabGroups()
{
    QList<TabGroupDef> groups;
    const QJsonDocument document = QJsonDocument::fromJson(
        Settings::instance().value(QStringLiteral("tabs/groupsV1")).toString().toUtf8());
    if (document.isArray())
    {
        for (const QJsonValue& value : document.array())
        {
            const QJsonObject object = value.toObject();
            const QString name = object.value(QStringLiteral("name")).toString();
            if (!name.isEmpty())
            {
                groups.append({name, QColor(object.value(QStringLiteral("color")).toString())});
            }
        }
    }
    return groups;
}

void saveTabGroups(const QList<TabGroupDef>& groups)
{
    QJsonArray array;
    for (const TabGroupDef& group : groups)
    {
        array.append(QJsonObject{{QStringLiteral("name"), group.name},
                                 {QStringLiteral("color"), group.color.name()}});
    }
    Settings::instance().setValue(QStringLiteral("tabs/groupsV1"),
                                  QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

QColor colorOfGroup(const QString& name)
{
    for (const TabGroupDef& group : loadTabGroups())
    {
        if (group.name.compare(name, Qt::CaseInsensitive) == 0)
        {
            return group.color;
        }
    }
    return {};
}

// Stable per-tab decoration store: color/prefix are mirrored in Settings
// under "tabs/byId/<id>/<field>" the moment they change, keyed by the
// tab's stable id (fcTabId) rather than by pane/tab index. Ids are QUuids
// without braces; anything else is stripped to [A-Za-z0-9_-] so a hostile
// or legacy id can never escape the byId group. An empty result means
// "no stable key": nothing is read or written.
QString sanitizeTabId(const QString& id)
{
    QString sanitized;
    sanitized.reserve(id.size());
    for (const QChar ch : id)
    {
        if (ch.isLetterOrNumber() || ch == u'-' || ch == u'_')
        {
            sanitized.append(ch);
        }
    }
    return sanitized;
}

QString tabDecorationKey(const QString& id, const char* field)
{
    const QString clean = sanitizeTabId(id);
    return clean.isEmpty() ? QString() : QStringLiteral("tabs/byId/%1/%2").arg(clean, QLatin1String(field));
}

QString storedTabDecoration(const QString& id, const char* field)
{
    const QString key = tabDecorationKey(id, field);
    return key.isEmpty() ? QString() : Settings::instance().value(key).toString();
}

void storeTabDecoration(const QString& id, const char* field, const QString& value)
{
    const QString key = tabDecorationKey(id, field);
    if (key.isEmpty())
    {
        return;
    }
    if (value.isEmpty())
    {
        Settings::instance().remove(key);
    }
    else
    {
        Settings::instance().setValue(key, value);
    }
}

QIcon makePinIcon()
{
    static const QIcon icon = [] {
        QPixmap pixmap(16, 16);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        const QColor color = QGuiApplication::palette().windowText().color();
        painter.setPen(QPen(color, 2));
        painter.drawEllipse(QRectF(5, 1, 6, 6));
        painter.drawLine(QPointF(8, 7), QPointF(8, 14));
        painter.drawLine(QPointF(4, 10), QPointF(12, 10));
        return QIcon(pixmap);
    }();
    return icon;
}

QIcon makeLockIcon()
{
    static const QIcon icon = [] {
        QPixmap pixmap(16, 16);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        const QColor color = QGuiApplication::palette().windowText().color();
        painter.setPen(QPen(color, 2));
        painter.drawArc(QRectF(4.5, 1.5, 7, 7), 0, 180 * 16);
        painter.drawRect(QRectF(3, 8, 10, 6));
        painter.setBrush(color);
        painter.drawEllipse(QRectF(7, 10, 2, 2));
        return QIcon(pixmap);
    }();
    return icon;
}

class TabHost final : public QTabWidget
{
public:
    explicit TabHost(QWidget* parent = nullptr)
        : QTabWidget(parent)
    {
    }
    using QTabWidget::setTabBar; // protected in QTabWidget
};

class PanelTabBar final : public QTabBar
{
public:
    PanelTabBar(PanelTabs* owner, QWidget* parent)
        : QTabBar(parent)
        , m_owner(owner)
    {
        setAcceptDrops(true);
    }

    void setAppearanceTextColors(const QColor& active, const QColor& inactive)
    {
        if (m_activeText != active || m_inactiveText != inactive)
        {
            m_activeText = active;
            m_inactiveText = inactive;
            update();
        }
    }

private:
    QColor m_activeText;
    QColor m_inactiveText;

protected:
    void initStyleOption(QStyleOptionTab* option, int index) const override
    {
        QTabBar::initStyleOption(option, index);
        const QColor& text = index == currentIndex() ? m_activeText : m_inactiveText;
        // Keep explicit tab and group decorations ahead of the theme.
        if (text.isValid() && !tabTextColor(index).isValid())
        {
            option->palette.setColor(QPalette::WindowText, text);
        }
    }

    void tabLayoutChange() override
    {
        QTabBar::tabLayoutChange();
        m_owner->scheduleNewTabButtonPosition();
    }

    // The style draws light frame lines along the tab bar's top edge and
    // along its base (both across the empty stretches too) - they read
    // as second separator lines with the tabs hanging from/on them. The
    // only separator line must be fcTopRule under the toolbars
    // (MainWindow), with the tab tops below it, so erase every such line
    // wherever no tab (or scroll button) covers it: repaint the whole
    // tab-bar height outside the covered intervals with the flat tab-bar
    // background (the stylesheet already paints it flat there).
    void paintEvent(QPaintEvent* event) override
    {
        QTabBar::paintEvent(event);
        // tabRect() extends past the visible tab shape on the right (tab
        // overlap zone), where the style still draws the top-edge line -
        // that leftover segment beside the tab must go too. The visible
        // right border sits a few px right of the tab's close button, so
        // anchor the covered interval there instead of at tabRect().right().
        QList<QRect> closeButtons;
        for (QWidget* child : findChildren<QWidget*>())
        {
            if (child->parentWidget() == this && child->isVisible()
                && QString::fromLatin1(child->metaObject()->className()) == QStringLiteral("CloseButton"))
            {
                closeButtons.append(child->geometry());
            }
        }
        std::sort(closeButtons.begin(), closeButtons.end(),
                  [](const QRect& a, const QRect& b) { return a.left() < b.left(); });
        QList<QPair<int, int>> covered; // x intervals [left, right) to keep
        for (int i = 0; i < count(); ++i)
        {
            const QRect rect = tabRect(i);
            const int right = (i < closeButtons.size()) ? closeButtons.at(i).right() + 2 : rect.right() + 1;
            covered.append({rect.left(), right});
        }
        // Hidden scroll buttons keep a default (0,0,100x30) geometry:
        // counting them would protect a 100px stretch beside the first
        // tab from the erase. Only visible children cover their area.
        for (QWidget* child : findChildren<QWidget*>())
        {
            if (child->parentWidget() == this && child->isVisible()
                && QString::fromLatin1(child->metaObject()->className()) != QStringLiteral("CloseButton"))
            {
                covered.append({child->x(), child->x() + child->width()});
            }
        }
        std::sort(covered.begin(), covered.end());
        QPainter painter(this);
        painter.setPen(Qt::NoPen);
        const QBrush brush(palette().color(QPalette::Window));
        int x = 0;
        for (const auto& interval : covered)
        {
            if (interval.first > x)
            {
                painter.fillRect(QRect(x, 0, interval.first - x, height()), brush);
            }
            x = qMax(x, interval.second);
        }
        if (x < width())
        {
            painter.fillRect(QRect(x, 0, width() - x, height()), brush);
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton)
        {
            m_pressIndex = tabAt(event->position().toPoint());
            m_pressPosition = event->position().toPoint();
        }
        QTabBar::mousePressEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        const int index = tabAt(event->position().toPoint());
        if (index >= 0)
        {
            m_owner->closeTab(index);
        }
        else
        {
            const QString path = m_owner->currentPanel() != nullptr ? m_owner->currentPanel()->currentPath()
                                                                    : QDir::homePath();
            m_owner->addTab(path);
        }
        event->accept();
    }

    void contextMenuEvent(QContextMenuEvent* event) override
    {
        const int index = tabAt(event->pos());
        if (index < 0)
        {
            QTabBar::contextMenuEvent(event);
            return;
        }
        QMenu menu(this);
        auto* pinAction = menu.addAction(tr("Pin Tab"));
        pinAction->setCheckable(true);
        pinAction->setChecked(m_owner->isTabPinned(index));
        auto* lockAction = menu.addAction(tr("Lock Tab (prevent navigation)"));
        lockAction->setCheckable(true);
        lockAction->setChecked(m_owner->isTabLocked(index));
        auto* groupsMenu = menu.addMenu(tr("Tab Group"));
        const QList<TabGroupDef> groups = PanelTabs::tabGroups();
        QList<QAction*> groupActions;
        for (int i = 0; i < groups.size(); ++i)
        {
            auto* groupAction = groupsMenu->addAction(groups.at(i).name);
            groupAction->setCheckable(true);
            groupAction->setChecked(
                m_owner->tabGroup(index).compare(groups.at(i).name, Qt::CaseInsensitive) == 0);
            groupAction->setData(i);
            groupActions.append(groupAction);
        }
        auto* noGroupAction = groupsMenu->addAction(tr("No Group"));
        noGroupAction->setCheckable(true);
        noGroupAction->setChecked(m_owner->tabGroup(index).isEmpty());
        groupsMenu->addSeparator();
        auto* newGroupAction = groupsMenu->addAction(tr("New Group..."));

        auto* colorAction = menu.addAction(tr("Tab Color..."));
        auto* resetColorAction = menu.addAction(tr("Reset Tab Color"));
        resetColorAction->setEnabled(m_owner->tabColor(index).isValid());
        auto* prefixAction = menu.addAction(tr("Tab Prefix..."));
        auto* resetPrefixAction = menu.addAction(tr("Reset Tab Prefix"));
        resetPrefixAction->setEnabled(!m_owner->tabPrefix(index).isEmpty());
        menu.addSeparator();
        auto* duplicateAction = menu.addAction(tr("Duplicate Tab"));
        auto* closeAction = menu.addAction(tr("Close Tab"));
        auto* closeOthersAction = menu.addAction(tr("Close All Tabs Except This"));
        closeOthersAction->setEnabled(m_owner->tabCount() > 1);
        auto* detachAction = menu.addAction(tr("Detach to New Window"));
        detachAction->setEnabled(m_owner->tabCount() > 1);
        auto* reopenAction = menu.addAction(tr("Reopen Closed Tab"));
        reopenAction->setEnabled(m_owner->hasClosedTabs());
        QAction* chosen = menu.exec(event->globalPos());
        if (chosen == pinAction)
        {
            m_owner->setTabPinned(index, pinAction->isChecked());
        }
        else if (chosen == lockAction)
        {
            m_owner->setTabLocked(index, lockAction->isChecked());
        }
        else if (chosen == noGroupAction)
        {
            m_owner->setTabGroup(index, QString());
        }
        else if (chosen == newGroupAction)
        {
            const QString name = QInputDialog::getText(this, tr("New Tab Group"), tr("Group name:")).trimmed();
            if (!name.isEmpty())
            {
                const QColor color =
                    QColorDialog::getColor(QColor(QStringLiteral("#8a8f98")), this, tr("Group Color"));
                if (color.isValid())
                {
                    const TabGroupDef created = PanelTabs::addTabGroup(name, color);
                    m_owner->setTabGroup(index, created.name);
                }
            }
        }
        else if (groupActions.contains(chosen))
        {
            const int groupIndex = chosen->data().toInt();
            if (groupIndex >= 0 && groupIndex < groups.size())
            {
                m_owner->setTabGroup(index, groups.at(groupIndex).name);
            }
        }
        else if (chosen == colorAction)
        {
            const QColor chosenColor = QColorDialog::getColor(m_owner->tabColor(index), this, tr("Tab Color"));
            if (chosenColor.isValid())
            {
                m_owner->setTabColor(index, chosenColor);
            }
        }
        else if (chosen == resetColorAction)
        {
            m_owner->setTabColor(index, QColor());
        }
        else if (chosen == prefixAction)
        {
            bool accepted = false;
            const QString prefix = QInputDialog::getText(this, tr("Tab Prefix"),
                                                          tr("Prefix shown before the folder name (empty clears it):"),
                                                          QLineEdit::Normal, m_owner->tabPrefix(index), &accepted);
            if (accepted)
            {
                m_owner->setTabPrefix(index, prefix);
            }
        }
        else if (chosen == resetPrefixAction)
        {
            m_owner->setTabPrefix(index, QString());
        }
        else if (chosen == duplicateAction)
        {
            m_owner->duplicateTab(index);
        }
        else if (chosen == closeAction)
        {
            m_owner->closeTab(index);
        }
        else if (chosen == closeOthersAction)
        {
            m_owner->closeAllTabsExcept(index);
        }
        else if (chosen == detachAction)
        {
            m_owner->detachTab(index);
        }
        else if (chosen == reopenAction)
        {
            m_owner->reopenClosedTab();
        }
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if ((event->buttons() & Qt::LeftButton) == 0 || m_pressIndex < 0)
        {
            QTabBar::mouseMoveEvent(event);
            return;
        }
        if ((event->position().toPoint() - m_pressPosition).manhattanLength() < QApplication::startDragDistance())
        {
            QTabBar::mouseMoveEvent(event);
            return;
        }
        const QString path = m_owner->tabPathAt(m_pressIndex);
        m_pressIndex = -1;
        if (path.isEmpty())
        {
            return;
        }
        auto* mimeData = new QMimeData();
        mimeData->setData(tabMimeType, QByteArray::number(reinterpret_cast<quintptr>(m_owner)) + ';' + path.toUtf8());
        auto* drag = new QDrag(this);
        drag->setMimeData(mimeData);
        drag->exec(Qt::MoveAction);
    }

    void dragEnterEvent(QDragEnterEvent* event) override
    {
        if (event->mimeData()->hasFormat(tabMimeType))
        {
            event->acceptProposedAction();
            return;
        }
        QTabBar::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent* event) override
    {
        if (event->mimeData()->hasFormat(tabMimeType))
        {
            event->acceptProposedAction();
            return;
        }
        QTabBar::dragMoveEvent(event);
    }

    void dropEvent(QDropEvent* event) override
    {
        if (!event->mimeData()->hasFormat(tabMimeType))
        {
            QTabBar::dropEvent(event);
            return;
        }
        const QByteArray payload = event->mimeData()->data(tabMimeType);
        const qsizetype separator = payload.indexOf(';');
        if (separator <= 0)
        {
            return;
        }
        const auto sourcePointer = static_cast<quintptr>(payload.left(separator).toULongLong());
        const QString path = QString::fromUtf8(payload.mid(separator + 1));
        auto* source = reinterpret_cast<PanelTabs*>(sourcePointer);
        if (source == m_owner)
        {
            return; // reordering inside one bar is not handled by this drag
        }
        const int targetIndex = tabAt(event->position().toPoint());
        m_owner->adoptTab(path, targetIndex < 0 ? m_owner->tabCount() : targetIndex);
        if (livePanels().contains(source))
        {
            source->removeTabByPath(path);
        }
        event->acceptProposedAction();
    }

private:
    PanelTabs* m_owner = nullptr;
    int m_pressIndex = -1;
    QPoint m_pressPosition;
};

} // namespace

PanelTabs::PanelTabs(IconService* icons, QWidget* parent)
    : QWidget(parent)
    , m_icons(icons)
{
    // detachTabRequestedWithState carries a TabSessionState by const
    // reference; register it once so queued connections and signal
    // spies can store the argument.
    static const bool tabStateRegistered = qRegisterMetaType<TabSessionState>("fc::TabSessionState");
    Q_UNUSED(tabStateRegistered);

    // The enclosing column splitter owns this pane's size; content
    // minimums must not resize it during navigation.
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    livePanels().insert(this);

    auto* tabHost = new TabHost(this);
    tabHost->setTabBar(new PanelTabBar(this, tabHost));
    m_tabs = tabHost;
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(false);
    m_tabs->setDocumentMode(true);
    m_tabs->setUsesScrollButtons(true);
    m_tabs->setElideMode(Qt::ElideRight);
    m_tabs->tabBar()->setExpanding(false);
    refreshTabStyle(); // refreshed again on ApplicationPaletteChange (see event())

    // The "+" button is a sibling of the tab widget (see the layout
    // below), not a QTabWidget corner widget: the corner area is laid
    // out by the widget style below the tab tops, which parked the
    // button at the bottom edge of the tab bar at any font size.
    auto* newTabButton = new QToolButton(this);
    m_newTabButton = newTabButton;
    {
        QPixmap pixmap(16, 16);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(QGuiApplication::palette().windowText().color(), 2));
        painter.drawLine(8, 2, 8, 14);
        painter.drawLine(2, 8, 14, 8);
        newTabButton->setIcon(QIcon(pixmap));
    }
    newTabButton->setIconSize(QSize(12, 12));
    newTabButton->setFixedSize(16, 16);
    newTabButton->setAutoRaise(false);
    newTabButton->setToolTip(tr("New Tab (Ctrl+T)"));
    newTabButton->setAccessibleName(tr("New Tab"));
    connect(newTabButton, &QToolButton::clicked, this, [this] {
        const QString path = currentPanel() != nullptr ? currentPanel()->currentPath() : QDir::homePath();
        addTab(path);
    });

    connect(m_tabs, &QTabWidget::currentChanged, this, [this](int) {
        if (m_restoringTabs)
        {
            return; // restoreTabs() activates the target tab once, at the end
        }
        if (PanelWidget* panel = currentPanel())
        {
            activatePanel(panel);
            emit currentPanelChanged(panel);
        }
        if (m_tabsChangeDepth == 0)
        {
            emit tabsChanged();
        }
    });
    connect(m_tabs, &QTabWidget::tabCloseRequested, this, &PanelTabs::closeTab);
    // Per-tab close buttons are named in updateTabTitle() (tabLayoutChange
    // is a protected signal, unreachable from here).

    // No reserved column for "+": positionNewTabButton() places it right
    // after the last tab (or hides it when the tabs overflow). The drive
    // combo lives in each panel's header row (left of the tree button).
    // The top spacing keeps the tab tops below the single separator
    // line under the toolbars (fcTopRule in MainWindow), with a modest
    // gap: the tab bar's own top-edge line is erased in paintEvent, so
    // the tabs' top borders sit under the rule without touching it.
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addSpacing(9);
    layout->addWidget(m_tabs, 1);

    const auto addShortcut = [this](const QKeySequence& sequence, const std::function<void()>& handler) {
        auto* shortcut = new QShortcut(sequence, m_tabs);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(shortcut, &QShortcut::activated, this, handler);
        return shortcut;
    };
    auto* newTabShortcut = addShortcut(QKeySequence(QStringLiteral("Ctrl+T")), [this] {
        const QString path = currentPanel() != nullptr ? currentPanel()->currentPath() : QDir::homePath();
        addTab(path);
    });
    auto* closeTabShortcut =
        addShortcut(QKeySequence(QStringLiteral("Ctrl+W")), [this] { closeTab(m_tabs->currentIndex()); });
    const auto applyTabShortcuts = [newTabShortcut, closeTabShortcut] {
        const auto customSequence = [](const QString& id) {
            return Settings::instance().value(QStringLiteral("shortcuts/%1").arg(id));
        };
        if (const QVariant value = customSequence(QStringLiteral("newTab")); value.isValid())
        {
            newTabShortcut->setKey(QKeySequence(value.toString()));
        }
        if (const QVariant value = customSequence(QStringLiteral("closeTab")); value.isValid())
        {
            closeTabShortcut->setKey(QKeySequence(value.toString()));
        }
    };
    applyTabShortcuts();
    connect(&Settings::instance(), &Settings::changed, this, [applyTabShortcuts](const QString& key) {
        if (key.startsWith(QStringLiteral("shortcuts/")))
        {
            applyTabShortcuts();
        }
    });
    addShortcut(QKeySequence(QStringLiteral("Ctrl+Tab")), [this] {
        if (m_tabs->count() > 1)
        {
            m_tabs->setCurrentIndex((m_tabs->currentIndex() + 1) % m_tabs->count());
        }
    });
    for (int digit = 1; digit <= 9; ++digit)
    {
        addShortcut(QKeySequence(QStringLiteral("Ctrl+%1").arg(digit)), [this, digit] {
            if (m_tabs->count() >= digit)
            {
                m_tabs->setCurrentIndex(digit - 1);
            }
        });
    }
}

void PanelTabs::setNewTabButtonExternal(QWidget* parent, int rightColumnWidth, QLayout* stripLayout)
{
    if (m_newTabButton == nullptr)
    {
        return;
    }
    const bool external = parent != nullptr;
    const int columnWidth = external ? qMax(rightColumnWidth, 0) : 0;
    QWidget* desiredParent = external ? parent : this;
    // A null stripLayout keeps the previously registered one (callers
    // that only toggle the column width need not repeat it).
    QLayout* effectiveStripLayout = stripLayout != nullptr ? stripLayout : m_externalStripLayout;
    if (external == m_newTabButtonExternal && columnWidth == m_newTabButtonColumnWidth
        && effectiveStripLayout == m_externalStripLayout
        && m_newTabButton->parentWidget() == desiredParent)
    {
        return;
    }
    m_newTabButtonExternal = external;
    m_newTabButtonColumnWidth = columnWidth;
    m_externalStripLayout = effectiveStripLayout;
    if (m_newTabButton->parentWidget() != desiredParent)
    {
        m_newTabButton->setParent(desiredParent);
    }
    m_newTabButton->raise();
    scheduleNewTabButtonPosition();
    positionNewTabButton();
}

void PanelTabs::positionNewTabButton()
{
    if (m_newTabButton == nullptr || m_tabs == nullptr || m_tabs->tabBar() == nullptr)
    {
        return;
    }
    const QTabBar* tabBar = m_tabs->tabBar();
    // The external "+" is not a child of this pane (it lives in the middle
    // strip container), so hiding the pane (Quick View) or the tab header
    // ("Show tab header" off) would otherwise leave it floating over the
    // viewer: hide it explicitly whenever there is no tab row to sit on.
    if (!isVisible() || !tabBar->isVisible())
    {
        m_newTabButton->setVisible(false);
        return;
    }
    if (tabBar->height() <= 0 || width() <= 0)
    {
        return;
    }
    const int tabBarTop = m_tabs->y() + tabBar->y();
    int y = tabBarTop + (tabBar->height() - m_newTabButton->height()) / 2;
    if (m_externalStripLayout != nullptr)
    {
        // The strip buttons must start below the tab bar row that the
        // external "+" occupies, not behind it: offset the strip
        // layout by the lower of the tab bar / "+" bottom edges (0
        // while the external column is inactive: strip hidden or
        // stacked layout).
        int topMargin = 0;
        if (m_newTabButtonExternal && m_newTabButtonColumnWidth > 0
            && m_externalStripLayout->parentWidget() != nullptr)
        {
            // The strip host is a sibling of this widget, not an
            // ancestor, so mapTo() cannot be used: go via global
            // coordinates (re-synced on show/resize once mapped).
            const int tabBarBottomGlobalY =
                mapToGlobal(QPoint(0, qMax(tabBarTop + tabBar->height(), y + m_newTabButton->height()))).y();
            const int stripTopGlobalY =
                m_externalStripLayout->parentWidget()->mapToGlobal(QPoint(0, 0)).y();
            topMargin = qMax(0, tabBarBottomGlobalY - stripTopGlobalY);
        }
        if (m_externalStripLayout->contentsMargins().top() != topMargin)
        {
            m_externalStripLayout->setContentsMargins(0, topMargin, 0, 0);
        }
    }
    int x = 0;
    bool fits = true;
    if (!m_newTabButtonExternal || m_newTabButtonColumnWidth <= 0)
    {
        // Internal (and flush-external): immediately after the last tab,
        // hidden when the tabs overflow the bar (Ctrl+T still works).
        const int tabBarLeft = m_tabs->x() + tabBar->x();
        const int count = tabBar->count();
        if (count <= 0)
        {
            fits = false;
        }
        else
        {
            const QRect last = tabBar->tabRect(count - 1);
            x = tabBarLeft + last.right() + 6;
            y = tabBarTop + last.center().y() - m_newTabButton->height() / 2;
            fits = last.isValid() && !last.isEmpty()
                && x + m_newTabButton->width() <= tabBarLeft + tabBar->width();
        }
    }
    else
    {
        // Centered over the external column that starts at this
        // widget's right edge (the between-panels strip column).
        x = width() + (m_newTabButtonColumnWidth - m_newTabButton->width()) / 2;
    }
    if (!fits)
    {
        m_newTabButton->setVisible(false);
        return;
    }
    m_newTabButton->setVisible(true);
    if (m_newTabButton->parentWidget() == this)
    {
        m_newTabButton->setGeometry(x, y, m_newTabButton->width(), m_newTabButton->height());
    }
    else if (m_newTabButton->parentWidget() != nullptr)
    {
        const QPoint inParent = mapTo(m_newTabButton->parentWidget(), QPoint(x, y));
        m_newTabButton->setGeometry(inParent.x(), inParent.y(), m_newTabButton->width(), m_newTabButton->height());
    }
    m_newTabButton->raise();
}

void PanelTabs::scheduleNewTabButtonPosition()
{
    if (m_newTabButtonFixScheduled)
    {
        return;
    }
    m_newTabButtonFixScheduled = true;
    // Deferred: the tab widget lays out its tab bar during its own
    // resize handling, so the final tab-bar height is only known after
    // this widget's resize event finishes.
    QTimer::singleShot(0, this, [this] {
        m_newTabButtonFixScheduled = false;
        positionNewTabButton();
    });
}

void PanelTabs::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    positionNewTabButton();
    scheduleNewTabButtonPosition();
}

void PanelTabs::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    // Hidden panes are only marked stale (MainWindow never reloads off
    // screen); catch the active tab up now that the pane is visible again.
    // Deferred: reloading during showEvent runs while the window is still
    // being laid out.
    QTimer::singleShot(0, this, [this] {
        PanelWidget* panel = currentPanel();
        if (panel != nullptr
            && (m_stalePanels.contains(panel) || !panel->property("fcPendingPath").toString().isEmpty()))
        {
            activatePanel(panel);
        }
    });
}

bool PanelTabs::event(QEvent* event)
{
    const bool handled = QWidget::event(event);
    if (event->type() == QEvent::FontChange || event->type() == QEvent::LayoutRequest
        || event->type() == QEvent::Show || event->type() == QEvent::Hide)
    {
        scheduleNewTabButtonPosition();
    }
    if (event->type() == QEvent::ApplicationPaletteChange)
    {
        refreshTabStyle();
    }
    return handled;
}

void PanelTabs::setPaneActive(bool active)
{
    if (m_paneActiveKnown && m_paneActive == active)
    {
        return;
    }
    m_paneActiveKnown = true;
    m_paneActive = active;
    refreshTabStyle();
}

void PanelTabs::refreshTabStyle()
{
    if (m_tabs == nullptr)
    {
        return;
    }
    // Default tab greys: TC relationship measured on
    // Total Commander 11.58 - current tab the lightest, other tabs
    // darker, inactive pane overall darker than the active one. All
    // values are additive lightness steps over one palette-derived mid
    // grey, so both themes keep the ordering.
    const QPalette pal = palette();
    const QColor base = pal.color(QPalette::Base);
    const auto blend2 = [](const QColor& first, const QColor& second, int firstPercent) {
        const auto channel = [&](int f, int s) { return (f * firstPercent + s * (100 - firstPercent)) / 100; };
        return QColor(channel(first.red(), second.red()), channel(first.green(), second.green()),
                      channel(first.blue(), second.blue()));
    };
    const auto grayify = [](const QColor& color) {
        const int gray = qGray(color.rgb());
        return QColor(gray, gray, gray);
    };
    const QColor grayWindow = grayify(pal.color(QPalette::Window));
    const QColor grayButton = grayify(pal.color(QPalette::Button));
    const QColor grayText = grayify(pal.color(QPalette::WindowText));
    // Mid face/button grey nudged toward the text grey so the tabs stay
    // distinguishable from the pane background.
    const QColor mid = blend2(blend2(grayButton, grayWindow, 50), grayText, 88);
    const auto shiftedGray = [&mid](int delta) {
        const int gray = qBound(0, mid.red() + delta, 255);
        return QColor(gray, gray, gray);
    };
    const QString region = QStringLiteral("tabs");
    const QColor inactive = fcappearance::customColor(region, QStringLiteral("InactiveTab"), {});
    const QColor active = fcappearance::customColor(region, QStringLiteral("ActiveTab"), {});
    const QColor unselected = inactive.isValid() ? inactive : shiftedGray(m_paneActive ? 8 : 0);
    const QColor selected = active.isValid() ? active : shiftedGray(m_paneActive ? 26 : 16);
    const QColor inactiveText = fcappearance::customColor(region, QStringLiteral("InactiveTabText"), {});
    const QString defaultHover = shiftedGray(m_paneActive ? 16 : 8).name();
    QString hover = defaultHover;
    if (inactive.isValid() || active.isValid() || inactiveText.isValid())
    {
        // Hover keeps the inactive label. Limit the shift toward the active face
        // when the two backgrounds have very different brightness.
        const QColor text = inactiveText.isValid() ? inactiveText : pal.color(QPalette::WindowText);
        const QColor tint = blend2(unselected, selected, 80);
        const int brightness = qGray(unselected.rgb());
        const int textBrightness = qGray(text.rgb());
        const int shift = qAbs(qGray(tint.rgb()) - brightness);
        if (shift >= 5 && shift <= 16 && qAbs(qGray(tint.rgb()) - textBrightness) >= 80)
        {
            hover = tint.name();
        }
        else
        {
            // For low contrast, move the background away from the label.
            const bool lighten = qAbs(brightness - textBrightness) < 100 ? brightness >= textBrightness
                                                                          : brightness < 128;
            hover = blend2(unselected, lighten ? Qt::white : Qt::black, 93).name();
        }
    }
    const QString scrollButton = shiftedGray(m_paneActive ? 12 : 4).name();
    static_cast<PanelTabBar*>(m_tabs->tabBar())->setAppearanceTextColors(
        fcappearance::customColor(region, QStringLiteral("ActiveTabText"), {}),
        inactiveText);
    // The single separator line under the toolbars is drawn by MainWindow
    // across the whole central width (fcTopRule); the tab bar keeps a
    // top margin below that line so the tabs never touch it (and the
    // per-pane border-top that used to fragment the line is gone). The
    // selected tab is raised (no top margin, rounded top corners,
    // side/top border, open bottom) so it stands out by shape,
    // unselected tabs sit 2px lower without a frame. Overflow scroll
    // buttons get a large, contrasting hit area (Double Commander
    // style) instead of the style's tiny arrows.
    const QString separator = grayify(blend2(pal.color(QPalette::WindowText), base, 35)).name();
    const QString sheet =
        QStringLiteral("QTabWidget::pane { border: none; }"
                       "QTabBar { margin-top: 4px; background: %6; border: none; }"
                       "QTabBar::tab { background: %1; border: none; padding: 2px 18px; margin-top: 2px; }"
                       "QTabBar::tab:selected { background: %2; border: 1px solid %4; border-bottom: none;"
                       " border-top-left-radius: 5px; border-top-right-radius: 5px; margin-top: 0px; }"
                       "QTabBar::tab:hover { background: %3; }"
                       "QTabBar::tab:selected:hover { background: %2; }"
                       "QTabBar QToolButton { min-width: 22px; min-height: 20px; background: %5;"
                       " border: 1px solid %4; }"
                       "QTabBar QToolButton:hover { background: %7; }")
            .arg(unselected.name(), selected.name(), hover, separator, scrollButton, grayWindow.name(), defaultHover);
    if (m_tabs->styleSheet() != sheet)
    {
        m_tabs->setStyleSheet(sheet);
    }
}

PanelTabs::~PanelTabs()
{
    livePanels().remove(this);
}

PanelWidget* PanelTabs::currentPanel() const
{
    return qobject_cast<PanelWidget*>(m_tabs->currentWidget());
}

QList<PanelWidget*> PanelTabs::panels() const
{
    QList<PanelWidget*> result;
    result.reserve(m_tabs->count());
    for (int index = 0; index < m_tabs->count(); ++index)
    {
        if (auto* panel = qobject_cast<PanelWidget*>(m_tabs->widget(index)))
        {
            result.append(panel);
        }
    }
    return result;
}

QString PanelTabs::tabPathAt(int index) const
{
    if (auto* panel = qobject_cast<PanelWidget*>(m_tabs->widget(index)))
    {
        const QString path = panel->currentPath();
        // A lazily restored tab has not read its directory yet; the pending
        // path is what the session/persistence must see.
        return path.isEmpty() ? panel->property("fcPendingPath").toString() : path;
    }
    return {};
}

QString PanelTabs::tabTitleAt(int index) const
{
    if (m_tabs == nullptr || index < 0 || index >= m_tabs->count())
    {
        return {};
    }
    return m_tabs->tabText(index);
}

PanelWidget* PanelTabs::createTab(const QString& path, int index, bool loadContent)
{
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    auto* panel = new PanelWidget(m_icons, m_tabs);
    // Every tab gets its stable identity up front (before panelAdded, so
    // handlers can read it); session restore may later replace it with
    // the persisted id via applyStateToTab().
    panel->setProperty("fcTabId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    connect(panel, &PanelWidget::pathChanged, this, [this, panel](const QString&, int) { updateTabTitle(panel); });
    connect(panel, &PanelWidget::switchPanelRequested, this, [this, panel] { emit switchPanelRequested(panel); });
    emit panelAdded(panel);

    if (!loadContent)
    {
        // Deferred load: nothing is read from disk until the tab is shown.
        // Set before insertTab so handlers already see the tab's path.
        panel->setProperty("fcPendingPath", path);
    }
    const int inserted = m_tabs->insertTab(index, panel, tr("New Tab"));
    m_tabs->setCurrentIndex(inserted);
    if (loadContent)
    {
        panel->navigateTo(path);
    }
    updateTabTitle(panel);
    return panel;
}

PanelWidget* PanelTabs::addTab(const QString& path)
{
    return createTab(path, m_tabs->count());
}

void PanelTabs::adoptTab(const QString& path, int index)
{
    createTab(path, index);
}

void PanelTabs::removeTabByPath(const QString& path)
{
    for (int index = 0; index < m_tabs->count(); ++index)
    {
        if (tabPathAt(index) == path)
        {
            closeTabInternal(index, false); // a drag-move is not a close
            return;
        }
    }
}

void PanelTabs::restoreTabs(const QStringList& paths, int activeIndex)
{
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    // Lazily: only the active tab reads its directory now; the others load
    // when first activated. Restoring a session of many tabs on slow paths
    // otherwise blocks startup for one directory read per tab.
    m_restoringTabs = true;
    for (const QString& path : paths)
    {
        createTab(path, m_tabs->count(), false);
    }
    m_restoringTabs = false;

    // Invalid index keeps the previous behaviour: the last created tab (which
    // insertTab made current) stays active.
    const int target = (activeIndex >= 0 && activeIndex < m_tabs->count())
                           ? activeIndex
                           : m_tabs->count() - 1;
    if (target < 0)
    {
        return; // no tabs at all
    }
    if (m_tabs->currentIndex() == target)
    {
        // insertTab already made the last tab current, so no currentChanged
        // fires for the target: activate it directly.
        if (PanelWidget* panel = currentPanel())
        {
            activatePanel(panel);
            emit currentPanelChanged(panel);
        }
    }
    else
    {
        m_tabs->setCurrentIndex(target); // handler loads it and emits
    }
}

void PanelTabs::resetTabs(const QStringList& paths, int activeIndex)
{
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    m_stalePanels.clear();
    m_restoringTabs = true; // removals promote the next tab; do not load it
    while (m_tabs->count() > 0)
    {
        QWidget* widget = m_tabs->widget(0);
        m_tabs->removeTab(0);
        widget->deleteLater();
    }
    m_restoringTabs = false;
    restoreTabs(paths, activeIndex);
}

QStringList PanelTabs::tabPaths() const
{
    QStringList paths;
    paths.reserve(m_tabs->count());
    for (int index = 0; index < m_tabs->count(); ++index)
    {
        paths.append(tabPathAt(index));
    }
    return paths;
}

int PanelTabs::currentIndex() const
{
    return m_tabs->currentIndex();
}

int PanelTabs::tabCount() const
{
    return m_tabs->count();
}

void PanelTabs::navigateTo(const QString& path)
{
    PanelWidget* panel = currentPanel();
    if (panel == nullptr)
    {
        return;
    }
    const int index = currentIndex();
    if (isTabLocked(index))
    {
        const QString currentPath = panel->currentPath();
        // Re-navigating to the shown path is not a directory change:
        // never ask, never emit.
        if (QDir::cleanPath(currentPath).compare(QDir::cleanPath(path), Qt::CaseInsensitive) == 0)
        {
            return;
        }
        bool approved = false;
        if (m_lockedNavigationCallback)
        {
            approved = m_lockedNavigationCallback(index, currentPath, path);
        }
        if (!approved)
        {
            emit lockedNavigationRequested(index, currentPath, path);
            return; // hard lock: no callback, or the callback declined
        }
        // Approved: the confirmation unlocks the tab, then navigates.
        setTabLocked(index, false);
    }
    panel->navigateTo(path);
}

void PanelTabs::setLockedNavigationCallback(LockedNavigationCallback callback)
{
    m_lockedNavigationCallback = std::move(callback);
}

bool PanelTabs::hasLockedNavigationCallback() const
{
    return static_cast<bool>(m_lockedNavigationCallback);
}

void PanelTabs::refreshAll()
{
    for (PanelWidget* panel : panels())
    {
        panel->refresh();
    }
    m_stalePanels.clear(); // everything was just reloaded
}

void PanelTabs::refreshActive()
{
    PanelWidget* panel = currentPanel();
    if (panel == nullptr)
    {
        return;
    }
    m_stalePanels.remove(panel);
    panel->refresh();
}

void PanelTabs::markStale(bool includeActiveTab)
{
    PanelWidget* current = currentPanel();
    for (PanelWidget* panel : panels())
    {
        if (panel != current || includeActiveTab)
        {
            m_stalePanels.insert(panel);
        }
    }
}

void PanelTabs::activatePanel(PanelWidget* panel)
{
    if (panel == nullptr)
    {
        return;
    }
    const QString pendingPath = panel->property("fcPendingPath").toString();
    if (!pendingPath.isEmpty())
    {
        panel->setProperty("fcPendingPath", QString());
        m_stalePanels.remove(panel);
        // Apply the restored view mode before navigating: navigate() supports
        // Flat/Branch chosen at startup (it adopts the target as flat root), and
        // applying it after navigate() would race with the asynchronous read.
        const QVariant pendingMode = panel->property("fcPendingViewMode");
        if (pendingMode.isValid())
        {
            panel->setProperty("fcPendingViewMode", QVariant());
            panel->restoreViewMode(pendingMode.toInt());
        }
        panel->navigateTo(pendingPath);
        return;
    }
    if (m_stalePanels.remove(panel))
    {
        panel->refresh();
    }
}

void PanelTabs::setTabHeaderVisible(bool visible)
{
    if (m_tabs != nullptr && m_tabs->tabBar() != nullptr)
    {
        m_tabs->tabBar()->setVisible(visible);
        scheduleNewTabButtonPosition();
    }
}

void PanelTabs::setTabPinned(int index, bool pinned)
{
    QWidget* widget = (index >= 0 && index < m_tabs->count()) ? m_tabs->widget(index) : nullptr;
    if (widget != nullptr)
    {
        widget->setProperty("fcTabPinned", pinned);
        updateTabTitle(static_cast<PanelWidget*>(widget));
    }
}

void PanelTabs::setTabLocked(int index, bool locked)
{
    QWidget* widget = (index >= 0 && index < m_tabs->count()) ? m_tabs->widget(index) : nullptr;
    if (widget != nullptr)
    {
        widget->setProperty("fcTabLocked", locked);
        updateTabTitle(static_cast<PanelWidget*>(widget));
    }
}

bool PanelTabs::isTabPinned(int index) const
{
    PanelWidget* panel = (index >= 0 && index < m_tabs->count())
                             ? static_cast<PanelWidget*>(m_tabs->widget(index))
                             : nullptr;
    return panelProp(panel, "fcTabPinned");
}

bool PanelTabs::isTabLocked(int index) const
{
    PanelWidget* panel = (index >= 0 && index < m_tabs->count())
                             ? static_cast<PanelWidget*>(m_tabs->widget(index))
                             : nullptr;
    return panelProp(panel, "fcTabLocked");
}

void PanelTabs::setTabColor(int index, const QColor& color)
{
    QWidget* widget = (index >= 0 && index < m_tabs->count()) ? m_tabs->widget(index) : nullptr;
    if (widget != nullptr)
    {
        widget->setProperty("fcTabColor", color.isValid() ? color.name() : QString());
        // Mirror under the tab's stable id so the color survives by
        // identity, not only via the index-based session snapshot.
        storeTabDecoration(widget->property("fcTabId").toString(), "color",
                           color.isValid() ? color.name() : QString());
        updateTabTitle(static_cast<PanelWidget*>(widget));
    }
}

QColor PanelTabs::tabColor(int index) const
{
    if (index < 0 || index >= m_tabs->count())
    {
        return {};
    }
    return QColor(m_tabs->widget(index)->property("fcTabColor").toString());
}

void PanelTabs::setTabPrefix(int index, const QString& prefix)
{
    QWidget* widget = (index >= 0 && index < m_tabs->count()) ? m_tabs->widget(index) : nullptr;
    if (widget != nullptr)
    {
        const QString trimmed = prefix.trimmed();
        widget->setProperty("fcTabPrefix", trimmed);
        storeTabDecoration(widget->property("fcTabId").toString(), "prefix", trimmed);
        updateTabTitle(static_cast<PanelWidget*>(widget));
    }
}

QString PanelTabs::tabPrefix(int index) const
{
    if (index < 0 || index >= m_tabs->count())
    {
        return {};
    }
    return m_tabs->widget(index)->property("fcTabPrefix").toString();
}

QString PanelTabs::tabIdAt(int index) const
{
    if (index < 0 || index >= m_tabs->count())
    {
        return {};
    }
    return m_tabs->widget(index)->property("fcTabId").toString();
}

QList<TabGroupDef> PanelTabs::tabGroups()
{
    return loadTabGroups();
}

TabGroupDef PanelTabs::addTabGroup(const QString& name, const QColor& color)
{
    QList<TabGroupDef> groups = loadTabGroups();
    const QString trimmed = name.trimmed();
    for (const TabGroupDef& group : groups)
    {
        if (group.name.compare(trimmed, Qt::CaseInsensitive) == 0)
        {
            return group;
        }
    }
    TabGroupDef created{trimmed, color.isValid() ? color : QColor(QStringLiteral("#8a8f98"))};
    groups.append(created);
    saveTabGroups(groups);
    return created;
}

void PanelTabs::setTabGroup(int index, const QString& groupName)
{
    QWidget* widget = (index >= 0 && index < m_tabs->count()) ? m_tabs->widget(index) : nullptr;
    if (widget != nullptr)
    {
        widget->setProperty("fcTabGroup", groupName.trimmed());
        updateTabTitle(static_cast<PanelWidget*>(widget));
    }
}

QString PanelTabs::tabGroup(int index) const
{
    if (index < 0 || index >= m_tabs->count())
    {
        return {};
    }
    return m_tabs->widget(index)->property("fcTabGroup").toString();
}

QColor PanelTabs::effectiveTabColor(int index) const
{
    const QString group = tabGroup(index);
    if (!group.isEmpty())
    {
        if (const QColor groupColor = colorOfGroup(group); groupColor.isValid())
        {
            return groupColor;
        }
    }
    return tabColor(index);
}

QList<TabSessionState> PanelTabs::tabSessionStates() const
{
    QList<TabSessionState> states;
    states.reserve(tabCount());
    for (int index = 0; index < tabCount(); ++index)
    {
        TabSessionState state;
        state.path = tabPathAt(index);
        state.pinned = isTabPinned(index);
        state.locked = isTabLocked(index);
        const QColor color = tabColor(index);
        state.color = color.isValid() ? color.name() : QString();
        state.group = tabGroup(index);
        state.id = tabIdAt(index);
        state.prefix = tabPrefix(index);
        state.viewMode = panels().at(index)->currentViewMode();
        // A lazily restored tab carries its not-yet-applied view mode in a
        // property; persist that instead of the default the panel shows now.
        const QVariant pendingMode = panels().at(index)->property("fcPendingViewMode");
        if (pendingMode.isValid())
        {
            state.viewMode = pendingMode.toInt();
        }
        states.append(state);
    }
    return states;
}

void PanelTabs::applyTabSessionStates(const QList<TabSessionState>& states)
{
    if (states.size() != tabCount())
    {
        return;
    }
    // Validate every path before touching any tab, so a mismatch applies
    // nothing instead of half-applying state to the wrong tabs.
    for (int index = 0; index < states.size(); ++index)
    {
        const QString& path = states.at(index).path;
        if (!path.isEmpty() && path != tabPathAt(index))
        {
            return;
        }
    }
    if (states.isEmpty())
    {
        return; // nothing to apply (also avoids a spurious tabsChanged)
    }
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    // Property-only restore: the tabs already sit on their restored paths
    // and locked tabs must not be navigated anywhere.
    for (int index = 0; index < states.size(); ++index)
    {
        applyStateToTab(index, states.at(index), true);
    }
}

void PanelTabs::applyStateToTab(int index, const TabSessionState& state, bool restoreId)
{
    QWidget* widget = (index >= 0 && index < m_tabs->count()) ? m_tabs->widget(index) : nullptr;
    if (widget == nullptr)
    {
        return;
    }
    // Adopt the persisted stable id first, so the by-id Settings lookup
    // below (and the setters' write-back) use the restored identity.
    const QString restoredId = restoreId ? sanitizeTabId(state.id) : QString();
    if (!restoredId.isEmpty())
    {
        widget->setProperty("fcTabId", restoredId);
    }
    const QString id = widget->property("fcTabId").toString();

    QColor color = state.color.isEmpty() ? QColor() : QColor(state.color);
    if (!color.isValid())
    {
        color = QColor(storedTabDecoration(id, "color"));
    }
    QString prefix = state.prefix.trimmed();
    if (prefix.isEmpty())
    {
        prefix = storedTabDecoration(id, "prefix").trimmed();
    }

    // View mode before the lock: Flat/Branch entry inside setViewMode
    // must not be refused by a restored locked tab.
    if (state.viewMode >= 0)
    {
        if (auto* panel = qobject_cast<PanelWidget*>(widget))
        {
            const bool needsDirectory =
                state.viewMode == static_cast<int>(PanelWidget::FlatMode)
                || state.viewMode == static_cast<int>(PanelWidget::BranchMode);
            if (needsDirectory && !panel->property("fcPendingPath").toString().isEmpty())
            {
                // Lazily restored tab: entering Flat/Branch now would build a
                // flat view with no root. activatePanel() applies it after the
                // deferred load instead.
                panel->setProperty("fcPendingViewMode", state.viewMode);
            }
            else
            {
                panel->restoreViewMode(state.viewMode);
            }
        }
    }
    setTabPinned(index, state.pinned);
    setTabLocked(index, state.locked);
    setTabColor(index, color);
    setTabGroup(index, state.group);
    setTabPrefix(index, prefix);
}

QString PanelTabs::serializeTabStates(const QList<TabSessionState>& states)
{
    QJsonArray array;
    for (const TabSessionState& state : states)
    {
        QJsonObject object;
        object.insert(QStringLiteral("path"), state.path);
        if (state.pinned)
        {
            object.insert(QStringLiteral("pinned"), true);
        }
        if (state.locked)
        {
            object.insert(QStringLiteral("locked"), true);
        }
        if (!state.color.isEmpty())
        {
            object.insert(QStringLiteral("color"), state.color);
        }
        if (!state.group.isEmpty())
        {
            object.insert(QStringLiteral("group"), state.group);
        }
        if (!state.id.isEmpty())
        {
            object.insert(QStringLiteral("id"), state.id);
        }
        if (!state.prefix.isEmpty())
        {
            object.insert(QStringLiteral("prefix"), state.prefix);
        }
        if (state.viewMode >= 0)
        {
            object.insert(QStringLiteral("viewMode"), qBound(0, state.viewMode, 10));
        }
        array.append(object);
    }
    return QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact));
}

QList<TabSessionState> PanelTabs::deserializeTabStates(const QStringView& text)
{
    QList<TabSessionState> states;
    if (text.isEmpty())
    {
        return states;
    }
    const QJsonDocument document = QJsonDocument::fromJson(text.toString().toUtf8());
    if (!document.isArray())
    {
        return states;
    }
    for (const QJsonValue& value : document.array())
    {
        const QJsonObject object = value.toObject();
        TabSessionState state;
        state.path = object.value(QStringLiteral("path")).toString();
        state.pinned = object.value(QStringLiteral("pinned")).toBool();
        state.locked = object.value(QStringLiteral("locked")).toBool();
        state.color = object.value(QStringLiteral("color")).toString();
        state.group = object.value(QStringLiteral("group")).toString();
        state.id = object.value(QStringLiteral("id")).toString();
        state.prefix = object.value(QStringLiteral("prefix")).toString();
        const QJsonValue viewModeValue = object.value(QStringLiteral("viewMode"));
        state.viewMode = viewModeValue.isDouble() ? qBound(0, viewModeValue.toInt(), 10) : -1;
        states.append(state);
    }
    return states;
}

QString PanelTabs::detachTab(int index)
{
    if (m_tabs->count() <= 1 || index < 0 || index >= m_tabs->count())
    {
        return {};
    }
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    // Snapshot before removal so the WithState signal carries the tab's
    // full decoration; detach is a move, so nothing goes on the
    // closed-tab stack and the pinned guard does not apply.
    const TabSessionState state = tabSessionStates().at(index);
    QWidget* widget = m_tabs->widget(index);
    const QString path = tabPathAt(index);
    m_stalePanels.remove(static_cast<PanelWidget*>(widget));
    m_tabs->removeTab(index);
    widget->deleteLater();
    emit detachTabRequested(path);
    emit detachTabRequestedWithState(path, state);
    return path;
}

PanelWidget* PanelTabs::duplicateTab(int index)
{
    if (index < 0 || index >= m_tabs->count())
    {
        return nullptr;
    }
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    const TabSessionState source = tabSessionStates().at(index);
    // createTab navigates the fresh (unlocked) panel to the source path;
    // applying the snapshot afterwards re-locks/re-pins/re-colors the
    // copy without a second navigation. restoreId=false: the copy gets
    // its own stable id and its decoration is stored under it.
    PanelWidget* panel = createTab(source.path, index + 1);
    const int newIndex = m_tabs->indexOf(panel);
    if (newIndex >= 0)
    {
        applyStateToTab(newIndex, source, false);
    }
    return panel;
}

void PanelTabs::closeTab(int index)
{
    closeTabInternal(index, true);
}

int PanelTabs::closeAllTabsExcept(int index)
{
    if (index < 0 || index >= m_tabs->count())
    {
        return 0;
    }
    PanelWidget* keep = qobject_cast<PanelWidget*>(m_tabs->widget(index));
    if (keep == nullptr)
    {
        return 0;
    }
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    int closed = 0;
    // Descending order: closing a tab never shifts the indices still to
    // visit, and recording in this order means repeated reopenClosedTab()
    // calls bring the tabs back in their original left-to-right order.
    // Pinned tabs are skipped by closeTabInternal's guard.
    for (int i = m_tabs->count() - 1; i >= 0; --i)
    {
        if (i == index)
        {
            continue;
        }
        const int before = m_tabs->count();
        closeTabInternal(i, true);
        if (m_tabs->count() < before)
        {
            ++closed;
        }
    }
    const int keepIndex = m_tabs->indexOf(keep);
    if (keepIndex >= 0)
    {
        m_tabs->setCurrentIndex(keepIndex);
    }
    return closed;
}

int PanelTabs::closeAllTabsExceptCurrent()
{
    return closeAllTabsExcept(currentIndex());
}

void PanelTabs::closeTabInternal(int index, bool recordClosed)
{
    if (m_tabs->count() <= 1 || index < 0 || index >= m_tabs->count())
    {
        return; // always keep one tab
    }
    if (isTabPinned(index))
    {
        return; // pinned tabs survive closing (unlock by unpinning first)
    }
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    QWidget* widget = m_tabs->widget(index);
    if (recordClosed)
    {
        // Full snapshot, not just the path: reopening restores the
        // pin/lock/color/group/prefix and the stable id as well.
        m_closedTabs.append(tabSessionStates().at(index));
        while (m_closedTabs.size() > 20)
        {
            m_closedTabs.removeFirst();
        }
    }
    m_tabs->removeTab(index);
    m_stalePanels.remove(static_cast<PanelWidget*>(widget));
    widget->deleteLater();
}

bool PanelTabs::reopenClosedTab()
{
    if (m_closedTabs.isEmpty())
    {
        return false;
    }
    const TabSessionState state = m_closedTabs.takeLast();
    if (state.path.isEmpty())
    {
        return false;
    }
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    PanelWidget* panel = addTab(state.path);
    const int index = m_tabs->indexOf(panel);
    if (index >= 0)
    {
        applyStateToTab(index, state, true);
    }
    return true;
}

bool PanelTabs::hasClosedTabs() const
{
    return !m_closedTabs.isEmpty();
}

void PanelTabs::updateTabTitle(PanelWidget* panel)
{
    if (m_tabs == nullptr || panel == nullptr)
    {
        return;
    }
    const int index = m_tabs->indexOf(panel);
    if (index < 0)
    {
        return;
    }
    QString path = panel->currentPath();
    if (path.isEmpty())
    {
        path = panel->property("fcPendingPath").toString(); // lazy tab not loaded yet
    }
    QString title = QFileInfo(path).fileName();
    if (title.isEmpty())
    {
        title = QDir::toNativeSeparators(path);
    }
    const QString prefix = panel->property("fcTabPrefix").toString().trimmed();
    if (!prefix.isEmpty())
    {
        title = prefix + u' ' + title;
    }
    const bool titleChanged = m_tabs->tabText(index) != title;
    if (titleChanged)
    {
        m_tabs->setTabText(index, title);
    }
    if (QWidget* closeButton = m_tabs->tabBar()->tabButton(index, QTabBar::RightSide))
    {
        closeButton->setAccessibleName(tr("Close tab %1").arg(title));
    }
    m_tabs->setTabToolTip(index, QDir::toNativeSeparators(path));
    m_tabs->setTabIcon(index, panelProp(panel, "fcTabLocked") ? makeLockIcon()
                                : panelProp(panel, "fcTabPinned") ? makePinIcon()
                                                                   : QIcon());
    const QString groupName = panel->property("fcTabGroup").toString();
    const QColor groupColor = groupName.isEmpty() ? QColor() : colorOfGroup(groupName);
    m_tabs->tabBar()->setTabTextColor(
        index, groupColor.isValid() ? groupColor : QColor(panel->property("fcTabColor").toString()));
    if (titleChanged)
    {
        notifyTabsChanged();
    }
}

void PanelTabs::beginTabsMutation()
{
    ++m_tabsChangeDepth;
}

void PanelTabs::finishTabsMutation()
{
    if (m_tabsChangeDepth > 0)
    {
        --m_tabsChangeDepth;
    }
    if (m_tabsChangeDepth == 0 && m_tabs != nullptr)
    {
        emit tabsChanged();
    }
}

void PanelTabs::notifyTabsChanged()
{
    if (m_tabsChangeDepth == 0 && m_tabs != nullptr)
    {
        emit tabsChanged();
    }
}

} // namespace fc
