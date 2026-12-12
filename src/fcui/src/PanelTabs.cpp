#include "fcui/PanelTabs.h"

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
#include <QPen>
#include <QPixmap>
#include <QResizeEvent>
#include <QSet>
#include <QShowEvent>
#include <QShortcut>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QHBoxLayout>
#include <QSpacerItem>
#include <QToolButton>
#include <QVBoxLayout>

#include <functional>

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

protected:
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
        menu.addSeparator();
        auto* closeAction = menu.addAction(tr("Close Tab"));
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
        else if (chosen == closeAction)
        {
            m_owner->closeTab(index);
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
    newTabButton->setIconSize(QSize(16, 16));
    newTabButton->setFixedSize(28, 28);
    newTabButton->setAutoRaise(false);
    newTabButton->setToolTip(tr("New Tab (Ctrl+T)"));
    newTabButton->setAccessibleName(tr("New Tab"));
    connect(newTabButton, &QToolButton::clicked, this, [this] {
        const QString path = currentPanel() != nullptr ? currentPanel()->currentPath() : QDir::homePath();
        addTab(path);
    });

    connect(m_tabs, &QTabWidget::currentChanged, this, [this](int) {
        if (PanelWidget* panel = currentPanel())
        {
            emit currentPanelChanged(panel);
        }
    });
    connect(m_tabs, &QTabWidget::tabCloseRequested, this, &PanelTabs::closeTab);
    // Per-tab close buttons are named in updateTabTitle() (tabLayoutChange
    // is a protected signal, unreachable from here).

    // Reserve a 34px column at the right edge for the "+" button, which
    // positionNewTabButton() centers vertically on the tab bar.
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_tabs, 1);
    layout->addSpacing(34);
    if (layout->count() > 1 && layout->itemAt(1) != nullptr)
    {
        m_newTabSpacer = layout->itemAt(1)->spacerItem();
    }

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
    if (m_newTabSpacer != nullptr)
    {
        // External placement frees the reserved internal column (the
        // tab widget then extends to this widget's right edge, up to
        // the external column); internal placement restores it.
        m_newTabSpacer->changeSize(external ? 0 : 34, 0);
        if (layout() != nullptr)
        {
            layout()->invalidate();
        }
    }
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
    if (tabBar->height() <= 0 || width() <= 0)
    {
        return;
    }
    const int tabBarTop = m_tabs->y() + tabBar->y();
    const int y = tabBarTop + (tabBar->height() - m_newTabButton->height()) / 2;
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
    if (!m_newTabButtonExternal)
    {
        x = width() - 34 + (34 - m_newTabButton->width()) / 2;
    }
    else if (m_newTabButtonColumnWidth > 0)
    {
        // Centered over the external column that starts at this
        // widget's right edge (the between-panels strip column).
        x = width() + (m_newTabButtonColumnWidth - m_newTabButton->width()) / 2;
    }
    else
    {
        x = width() - m_newTabButton->width();
    }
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

bool PanelTabs::event(QEvent* event)
{
    const bool handled = QWidget::event(event);
    if (event->type() == QEvent::FontChange || event->type() == QEvent::LayoutRequest
        || event->type() == QEvent::Show)
    {
        scheduleNewTabButtonPosition();
    }
    return handled;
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
        return panel->currentPath();
    }
    return {};
}

PanelWidget* PanelTabs::createTab(const QString& path, int index)
{
    auto* panel = new PanelWidget(m_icons, m_tabs);
    connect(panel, &PanelWidget::pathChanged, this, [this, panel](const QString&, int) { updateTabTitle(panel); });
    connect(panel, &PanelWidget::switchPanelRequested, this, [this, panel] { emit switchPanelRequested(panel); });
    emit panelAdded(panel);

    const int inserted = m_tabs->insertTab(index, panel, tr("New Tab"));
    m_tabs->setCurrentIndex(inserted);
    panel->navigateTo(path);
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
    for (const QString& path : paths)
    {
        addTab(path);
    }
    if (activeIndex >= 0 && activeIndex < m_tabs->count())
    {
        m_tabs->setCurrentIndex(activeIndex);
    }
}

void PanelTabs::resetTabs(const QStringList& paths, int activeIndex)
{
    while (m_tabs->count() > 0)
    {
        QWidget* widget = m_tabs->widget(0);
        m_tabs->removeTab(0);
        widget->deleteLater();
    }
    restoreTabs(paths, activeIndex);
}

QStringList PanelTabs::tabPaths() const
{
    QStringList paths;
    for (PanelWidget* panel : panels())
    {
        paths.append(panel->currentPath());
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
    if (PanelWidget* panel = currentPanel())
    {
        panel->navigateTo(path);
    }
}

void PanelTabs::refreshAll()
{
    for (PanelWidget* panel : panels())
    {
        panel->refresh();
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
    // Property-only restore: the tabs already sit on their restored paths
    // and locked tabs must not be navigated anywhere.
    for (int index = 0; index < states.size(); ++index)
    {
        const TabSessionState& state = states.at(index);
        setTabPinned(index, state.pinned);
        setTabLocked(index, state.locked);
        setTabColor(index, state.color.isEmpty() ? QColor() : QColor(state.color));
        setTabGroup(index, state.group);
    }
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
    QWidget* widget = m_tabs->widget(index);
    const QString path = static_cast<PanelWidget*>(widget)->currentPath();
    m_tabs->removeTab(index);
    widget->deleteLater();
    emit detachTabRequested(path);
    return path;
}

void PanelTabs::closeTab(int index)
{
    closeTabInternal(index, true);
}

void PanelTabs::closeTabInternal(int index, bool recordClosed)
{
    if (m_tabs->count() <= 1 || index < 0)
    {
        return; // always keep one tab
    }
    if (isTabPinned(index))
    {
        return; // pinned tabs survive closing (unlock by unpinning first)
    }
    QWidget* widget = m_tabs->widget(index);
    if (recordClosed)
    {
        m_closedTabPaths.append(static_cast<PanelWidget*>(widget)->currentPath());
        while (m_closedTabPaths.size() > 20)
        {
            m_closedTabPaths.removeFirst();
        }
    }
    m_tabs->removeTab(index);
    widget->deleteLater();
}

bool PanelTabs::reopenClosedTab()
{
    if (m_closedTabPaths.isEmpty())
    {
        return false;
    }
    const QString path = m_closedTabPaths.takeLast();
    addTab(path);
    return true;
}

bool PanelTabs::hasClosedTabs() const
{
    return !m_closedTabPaths.isEmpty();
}

void PanelTabs::updateTabTitle(PanelWidget* panel)
{
    const int index = m_tabs->indexOf(panel);
    if (index < 0)
    {
        return;
    }
    const QString path = panel->currentPath();
    QString title = QFileInfo(path).fileName();
    if (title.isEmpty())
    {
        title = QDir::toNativeSeparators(path);
    }
    m_tabs->setTabText(index, title);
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
}

} // namespace fc
