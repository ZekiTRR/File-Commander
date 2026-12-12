#include "fcui/PanelTabs.h"

#include "fccore/Settings.h"
#include "fcui/PanelWidget.h"

#include <QApplication>
#include <QDir>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QMimeData>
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

    void setNewTabButton(QToolButton* button)
    {
        m_newTabButton = button;
        syncNewTabButtonHeight();
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QTabBar::resizeEvent(event);
        syncNewTabButtonHeight();
    }

    void showEvent(QShowEvent* event) override
    {
        QTabBar::showEvent(event);
        syncNewTabButtonHeight();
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
    // The "+" corner button spans the full tab-bar height (instead of a
    // short fixed 24px button anchored to the bottom edge), so it lines
    // up with the tabs at any font/theme metrics.
    void syncNewTabButtonHeight()
    {
        if (m_newTabButton != nullptr && height() > 0)
        {
            m_newTabButton->setFixedHeight(height());
        }
    }

    PanelTabs* m_owner = nullptr;
    QToolButton* m_newTabButton = nullptr; // NOLINT: owned by the QTabWidget corner area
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

    auto* newTabButton = new QToolButton(m_tabs);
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
    // Width fixed; height is synced to the tab-bar height by
    // PanelTabBar so the button is flush with the tabs top and bottom.
    newTabButton->setFixedWidth(28);
    newTabButton->setFixedHeight(24);
    newTabButton->setAutoRaise(false);
    newTabButton->setToolTip(tr("New Tab (Ctrl+T)"));
    m_tabs->setCornerWidget(newTabButton, Qt::TopRightCorner);
    // The tab bar was installed above as a PanelTabBar (no Q_OBJECT, so
    // no qobject_cast); static_cast is exact here.
    static_cast<PanelTabBar*>(m_tabs->tabBar())->setNewTabButton(newTabButton);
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

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_tabs);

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
            closeTab(index);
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

void PanelTabs::closeTab(int index)
{
    if (m_tabs->count() <= 1 || index < 0)
    {
        return; // always keep one tab
    }
    QWidget* widget = m_tabs->widget(index);
    m_tabs->removeTab(index);
    widget->deleteLater();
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
    m_tabs->setTabToolTip(index, QDir::toNativeSeparators(path));
}

} // namespace fc
