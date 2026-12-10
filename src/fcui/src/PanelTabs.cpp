#include "fcui/PanelTabs.h"

#include "fcui/PanelWidget.h"

#include <QDir>
#include <QFileInfo>
#include <QShortcut>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <functional>

namespace fc {

PanelTabs::PanelTabs(IconService* icons, QWidget* parent)
    : QWidget(parent)
    , m_icons(icons)
{
    m_tabs = new QTabWidget(this);
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);
    m_tabs->setDocumentMode(true);

    auto* newTabButton = new QToolButton(m_tabs);
    newTabButton->setText(QStringLiteral("+"));
    newTabButton->setAutoRaise(true);
    newTabButton->setToolTip(tr("New Tab (Ctrl+T)"));
    m_tabs->setCornerWidget(newTabButton, Qt::TopRightCorner);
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
    };
    addShortcut(QKeySequence(QStringLiteral("Ctrl+T")), [this] {
        const QString path = currentPanel() != nullptr ? currentPanel()->currentPath() : QDir::homePath();
        addTab(path);
    });
    addShortcut(QKeySequence(QStringLiteral("Ctrl+W")), [this] { closeTab(m_tabs->currentIndex()); });
    addShortcut(QKeySequence(QStringLiteral("Ctrl+Tab")), [this] {
        if (m_tabs->count() > 1)
        {
            m_tabs->setCurrentIndex((m_tabs->currentIndex() + 1) % m_tabs->count());
        }
    });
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

PanelWidget* PanelTabs::addTab(const QString& path)
{
    auto* panel = new PanelWidget(m_icons, m_tabs);
    const int index = m_tabs->addTab(panel, tr("New Tab"));
    connect(panel, &PanelWidget::pathChanged, this, [this, panel](const QString&, int) { updateTabTitle(panel); });
    connect(panel, &PanelWidget::switchPanelRequested, this, [this, panel] { emit switchPanelRequested(panel); });
    emit panelAdded(panel);
    m_tabs->setCurrentIndex(index);
    panel->navigateTo(path);
    updateTabTitle(panel);
    return panel;
}

void PanelTabs::navigateTo(const QString& path)
{
    if (PanelWidget* panel = currentPanel())
    {
        panel->navigateTo(path);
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
