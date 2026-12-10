#include "fcui/MainWindow.h"

#include "fcui/IconService.h"
#include "fcui/PanelWidget.h"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QDir>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QSettings>
#include <QSplitter>
#include <QStatusBar>

namespace fc {

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent)
{
    m_icons = new IconService(this);

    m_splitter = new QSplitter(Qt::Horizontal, this);
    m_leftPanel = new PanelWidget(m_icons, m_splitter);
    m_rightPanel = new PanelWidget(m_icons, m_splitter);
    m_splitter->addWidget(m_leftPanel);
    m_splitter->addWidget(m_rightPanel);
    m_splitter->setChildrenCollapsible(false);
    m_splitter->setSizes({600, 600});
    setCentralWidget(m_splitter);

    m_activePanel = m_leftPanel;
    createActions();

    // The active panel follows keyboard/mouse focus.
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* now) {
        PanelWidget* panel = panelForWidget(now);
        if (panel != nullptr && panel != m_activePanel)
        {
            setActivePanel(panel);
        }
    });

    for (PanelWidget* panel : {m_leftPanel, m_rightPanel})
    {
        connect(panel, &PanelWidget::pathChanged, this, [this, panel](const QString&, int count) {
            statusBar()->showMessage(tr("%n item(s)", nullptr, count));
            if (panel == m_activePanel)
            {
                updateWindowTitle();
            }
        });
        connect(panel, &PanelWidget::switchPanelRequested, this, [this, panel] {
            PanelWidget* other = otherPanel(panel);
            if (other != nullptr)
            {
                other->focusView();
            }
        });
    }

    resize(1200, 800);
    QSettings settings;
    const QByteArray geometry = settings.value(QStringLiteral("mainWindow/geometry")).toByteArray();
    if (!geometry.isEmpty())
    {
        restoreGeometry(geometry);
    }
    const QByteArray splitterState = settings.value(QStringLiteral("mainWindow/splitter")).toByteArray();
    if (!splitterState.isEmpty())
    {
        m_splitter->restoreState(splitterState);
    }

    m_leftPanel->navigateTo(QDir::homePath());
    m_rightPanel->navigateTo(QDir::homePath());
    m_leftPanel->focusView();
}

void MainWindow::openPath(const QString& path)
{
    m_activePanel->navigateTo(path);
}

PanelWidget* MainWindow::panelForWidget(QWidget* widget) const
{
    for (QWidget* current = widget; current != nullptr; current = current->parentWidget())
    {
        if (auto* panel = qobject_cast<PanelWidget*>(current))
        {
            return panel;
        }
    }
    return nullptr;
}

PanelWidget* MainWindow::otherPanel(PanelWidget* panel) const
{
    return panel == m_leftPanel ? m_rightPanel : m_leftPanel;
}

void MainWindow::setActivePanel(PanelWidget* panel)
{
    if (panel == nullptr || panel == m_activePanel)
    {
        return;
    }
    m_activePanel = panel;
    updateWindowTitle();
}

void MainWindow::updateWindowTitle()
{
    const QString path = m_activePanel != nullptr ? m_activePanel->currentPath() : QString();
    setWindowTitle(tr("%1 - FileCommander").arg(QDir::toNativeSeparators(path)));
}

void MainWindow::createActions()
{
    auto* backAction = new QAction(tr("Back"), this);
    backAction->setShortcut(QKeySequence(QStringLiteral("Alt+Left")));
    connect(backAction, &QAction::triggered, this, [this] { m_activePanel->goBack(); });

    auto* forwardAction = new QAction(tr("Forward"), this);
    forwardAction->setShortcut(QKeySequence(QStringLiteral("Alt+Right")));
    connect(forwardAction, &QAction::triggered, this, [this] { m_activePanel->goForward(); });

    auto* upAction = new QAction(tr("Up"), this);
    upAction->setShortcut(QKeySequence(QStringLiteral("Alt+Up")));
    connect(upAction, &QAction::triggered, this, [this] { m_activePanel->goUp(); });

    auto* refreshAction = new QAction(tr("Refresh"), this);
    refreshAction->setShortcut(QKeySequence(Qt::Key_F5));
    connect(refreshAction, &QAction::triggered, this, [this] { m_activePanel->refresh(); });

    auto* addressAction = new QAction(tr("Focus Address Bar"), this);
    addressAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+L")));
    connect(addressAction, &QAction::triggered, this, [this] { m_activePanel->focusAddressBar(); });

    auto* quitAction = new QAction(tr("Quit"), this);
    quitAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Q")));
    connect(quitAction, &QAction::triggered, this, &QWidget::close);

    auto* aboutAction = new QAction(tr("About FileCommander"), this);
    connect(aboutAction, &QAction::triggered, this, [this] {
        QMessageBox::about(this,
                           tr("About FileCommander"),
                           tr("FileCommander 0.1.0\nA fast native Windows file manager."));
    });

    QMenu* fileMenu = menuBar()->addMenu(tr("&File"));
    fileMenu->addAction(quitAction);

    QMenu* navigationMenu = menuBar()->addMenu(tr("&Navigation"));
    navigationMenu->addAction(backAction);
    navigationMenu->addAction(forwardAction);
    navigationMenu->addAction(upAction);
    navigationMenu->addAction(refreshAction);
    navigationMenu->addSeparator();
    navigationMenu->addAction(addressAction);

    QMenu* helpMenu = menuBar()->addMenu(tr("&Help"));
    helpMenu->addAction(aboutAction);
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    QSettings settings;
    settings.setValue(QStringLiteral("mainWindow/geometry"), saveGeometry());
    settings.setValue(QStringLiteral("mainWindow/splitter"), m_splitter->saveState());
    QMainWindow::closeEvent(event);
}

} // namespace fc
