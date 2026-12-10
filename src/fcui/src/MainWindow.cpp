#include "fcui/MainWindow.h"

#include "fccore/Settings.h"
#include "fcops/Operation.h"
#include "fcops/OperationQueue.h"
#include "fcui/FindDialog.h"
#include "fcui/HashDialog.h"
#include "fcui/IconService.h"
#include "fcui/FileTableModel.h"
#include "fcui/MultiRenameDialog.h"
#include "fcui/OperationsPanel.h"
#include "fcui/PanelTabs.h"
#include "fcui/PanelWidget.h"
#include "fcui/SettingsDialog.h"
#include "fcui/ThemeManager.h"
#include "fcui/ViewerWindow.h"
#include "fcwin/ShellActions.h"
#include "fcwin/ShellContextMenu.h"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileInfo>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QSplitter>
#include <QStatusBar>

namespace fc {

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent)
{
    m_icons = new IconService(this);
    m_queue = new OperationQueue(this);
    createOperationsDock();

    m_splitter = new QSplitter(Qt::Horizontal, this);
    m_leftTabs = new PanelTabs(m_icons, m_splitter);
    m_rightTabs = new PanelTabs(m_icons, m_splitter);
    m_splitter->addWidget(m_leftTabs);
    m_splitter->addWidget(m_rightTabs);
    m_splitter->setChildrenCollapsible(false);
    m_splitter->setSizes({600, 600});
    setCentralWidget(m_splitter);

    for (PanelTabs* tabs : {m_leftTabs, m_rightTabs})
    {
        connect(tabs, &PanelTabs::currentPanelChanged, this, &MainWindow::setActivePanel);
        connect(tabs, &PanelTabs::panelAdded, this, &MainWindow::connectPanel);
        connect(tabs, &PanelTabs::switchPanelRequested, this, &MainWindow::switchPanel);
    }

    createActions();

    // The active panel follows keyboard/mouse focus.
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* now) {
        for (QWidget* current = now; current != nullptr; current = current->parentWidget())
        {
            if (auto* panel = qobject_cast<PanelWidget*>(current))
            {
                setActivePanel(panel);
                break;
            }
        }
    });

    resize(1200, 800);
    restoreSession();
}

void MainWindow::openPath(const QString& path)
{
    if (m_activePanel)
    {
        m_activePanel->navigateTo(path);
    }
}

void MainWindow::createOperationsDock()
{
    auto* dock = new QDockWidget(tr("Operations"), this);
    dock->setObjectName(QStringLiteral("operationsDock"));
    dock->setWidget(new OperationsPanel(m_queue, dock));
    addDockWidget(Qt::BottomDockWidgetArea, dock);

    connect(m_queue, &OperationQueue::operationFinished, this, [this](Operation*) {
        m_leftTabs->refreshAll();
        m_rightTabs->refreshAll();
    });
}

void MainWindow::connectPanel(PanelWidget* panel)
{
    panel->model()->setShowHidden(
        Settings::instance().value(QLatin1String(settingsKey::behaviorShowHidden), false).toBool());
    connect(panel, &PanelWidget::pathChanged, this, [this, panel](const QString&, int count) {
        statusBar()->showMessage(tr("%n item(s)", nullptr, count));
        if (panel == m_activePanel)
        {
            updateWindowTitle();
        }
    });
    connect(panel, &PanelWidget::switchPanelRequested, this, [this, panel] { switchPanel(panel); });
    connect(panel, &PanelWidget::dropRequested, this, &MainWindow::handleDrop);
    connect(panel, &PanelWidget::contextMenuRequested, this, [this, panel](const QPoint& globalPosition) {
        win::showShellContextMenu(reinterpret_cast<void*>(winId()),
                                  globalPosition,
                                  panel->selectedPaths(),
                                  panel->currentPath());
        panel->refresh(); // the menu may have renamed, moved or deleted files
    });
}

void MainWindow::setActivePanel(PanelWidget* panel)
{
    if (panel == nullptr)
    {
        return;
    }
    m_activePanel = panel;
    m_activeTabs = tabsForPanel(panel);
    updateWindowTitle();
}

PanelTabs* MainWindow::tabsForPanel(PanelWidget* panel) const
{
    for (QWidget* current = panel; current != nullptr; current = current->parentWidget())
    {
        if (auto* tabs = qobject_cast<PanelTabs*>(current))
        {
            return tabs;
        }
    }
    return nullptr;
}

PanelWidget* MainWindow::otherPanel() const
{
    if (m_activeTabs == m_leftTabs)
    {
        return m_rightTabs->currentPanel();
    }
    return m_leftTabs->currentPanel();
}

void MainWindow::switchPanel(PanelWidget* from)
{
    PanelTabs* target = tabsForPanel(from) == m_leftTabs ? m_rightTabs : m_leftTabs;
    if (PanelWidget* panel = target->currentPanel())
    {
        panel->focusView();
    }
}

void MainWindow::updateWindowTitle()
{
    const QString path = m_activePanel ? m_activePanel->currentPath() : QString();
    setWindowTitle(tr("%1 - FileCommander").arg(QDir::toNativeSeparators(path)));
}

void MainWindow::copySelected()
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList sources = m_activePanel->selectedPaths();
    PanelWidget* target = otherPanel();
    if (sources.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    if (target == nullptr)
    {
        return;
    }
    OperationRequest request;
    request.type = OperationType::Copy;
    request.sources = sources;
    request.targetDirectory = target->currentPath();
    request.conflictPolicy = ConflictPolicy::AutoRename;
    m_queue->enqueue(std::move(request));
}

void MainWindow::moveSelected()
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList sources = m_activePanel->selectedPaths();
    PanelWidget* target = otherPanel();
    if (sources.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    if (target == nullptr)
    {
        return;
    }
    OperationRequest request;
    request.type = OperationType::Move;
    request.sources = sources;
    request.targetDirectory = target->currentPath();
    request.conflictPolicy = ConflictPolicy::AutoRename;
    m_queue->enqueue(std::move(request));
}

void MainWindow::viewSelected()
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedPaths();
    if (paths.size() != 1)
    {
        statusBar()->showMessage(tr("Select exactly one item to view"), 2000);
        return;
    }
    auto* viewer = new ViewerWindow(paths.first(), this);
    viewer->show();
}

void MainWindow::deleteSelected(bool permanent)
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList sources = m_activePanel->selectedPaths();
    if (sources.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    if (permanent)
    {
        const bool confirm =
            Settings::instance().value(QLatin1String(settingsKey::behaviorConfirmPermanentDelete), true).toBool();
        if (confirm)
        {
            const auto answer = QMessageBox::question(
                this,
                tr("Delete Permanently"),
                tr("Permanently delete %1 item(s)? This cannot be undone.").arg(sources.size()),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No);
            if (answer != QMessageBox::Yes)
            {
                return;
            }
        }
    }
    OperationRequest request;
    request.type = permanent ? OperationType::Delete : OperationType::Recycle;
    request.sources = sources;
    m_queue->enqueue(std::move(request));
}

void MainWindow::createFolder()
{
    if (!m_activePanel)
    {
        return;
    }
    bool accepted = false;
    const QString name = QInputDialog::getText(
        this, tr("New Folder"), tr("Name:"), QLineEdit::Normal, tr("New folder"), &accepted);
    if (!accepted || name.isEmpty())
    {
        return;
    }
    OperationRequest request;
    request.type = OperationType::CreateDirectory;
    request.sources = {QDir::cleanPath(m_activePanel->currentPath() + u'/' + name)};
    m_queue->enqueue(std::move(request));
}

void MainWindow::renameSelected()
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedPaths();
    if (paths.size() != 1)
    {
        statusBar()->showMessage(tr("Select exactly one item to rename"), 2000);
        return;
    }
    const QFileInfo info(paths.first());
    bool accepted = false;
    const QString newName = QInputDialog::getText(
        this, tr("Rename"), tr("New name:"), QLineEdit::Normal, info.fileName(), &accepted);
    if (!accepted || newName.isEmpty() || newName == info.fileName())
    {
        return;
    }
    const QString target = QDir(info.absolutePath()).filePath(newName);
    if (!QFile::rename(info.absoluteFilePath(), target))
    {
        QMessageBox::warning(
            this, tr("Rename"), tr("Could not rename:\n%1").arg(QDir::toNativeSeparators(info.absoluteFilePath())));
        return;
    }
    m_leftTabs->refreshAll();
    m_rightTabs->refreshAll();
}

void MainWindow::createFile()
{
    if (!m_activePanel)
    {
        return;
    }
    bool accepted = false;
    const QString name = QInputDialog::getText(
        this, tr("New File"), tr("Name:"), QLineEdit::Normal, QString(), &accepted);
    if (!accepted || name.isEmpty())
    {
        return;
    }
    const QString path = QDir::cleanPath(m_activePanel->currentPath() + u'/' + name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        QMessageBox::warning(
            this, tr("New File"), tr("Could not create:\n%1").arg(QDir::toNativeSeparators(path)));
        return;
    }
    file.close();
    m_activePanel->refresh();
}

void MainWindow::openWithSelected()
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedPaths();
    if (paths.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    win::showOpenWithDialog(reinterpret_cast<void*>(winId()), paths);
}

void MainWindow::showProperties()
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedPaths();
    if (paths.isEmpty())
    {
        return;
    }
    win::showPropertiesDialog(reinterpret_cast<void*>(winId()), paths);
}

void MainWindow::selectByMask()
{
    if (!m_activePanel)
    {
        return;
    }
    bool accepted = false;
    const QString mask = QInputDialog::getText(
        this, tr("Select by Mask"), tr("Mask:"), QLineEdit::Normal, QStringLiteral("*.*"), &accepted);
    if (accepted && !mask.isEmpty())
    {
        m_activePanel->selectByMask(mask);
    }
}

void MainWindow::invertSelection()
{
    if (m_activePanel)
    {
        m_activePanel->invertSelection();
    }
}

void MainWindow::handleDrop(const QStringList& sources, const QString& targetDirectory, bool move)
{
    OperationRequest request;
    request.type = move ? OperationType::Move : OperationType::Copy;
    request.sources = sources;
    request.targetDirectory = targetDirectory;
    request.conflictPolicy = ConflictPolicy::AutoRename;
    m_queue->enqueue(std::move(request));
}

void MainWindow::openFindDialog()
{
    if (!m_activePanel)
    {
        return;
    }
    auto* dialog = new FindDialog(m_activePanel->currentPath(), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &FindDialog::navigateRequested, this, [this](const QString& directory) {
        if (m_activePanel)
        {
            m_activePanel->navigateTo(directory);
        }
    });
    dialog->show();
}

void MainWindow::openMultiRename()
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedPaths();
    if (paths.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    MultiRenameDialog dialog(paths, this);
    connect(&dialog, &MultiRenameDialog::renamed, this, [this] {
        m_leftTabs->refreshAll();
        m_rightTabs->refreshAll();
    });
    dialog.exec();
}

void MainWindow::openHashDialog()
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedPaths();
    if (paths.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    auto* dialog = new HashDialog(paths, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
}

void MainWindow::createActions()
{
    auto* backAction = new QAction(tr("Back"), this);
    backAction->setShortcut(QKeySequence(QStringLiteral("Alt+Left")));
    connect(backAction, &QAction::triggered, this, [this] {
        if (m_activePanel)
        {
            m_activePanel->goBack();
        }
    });

    auto* forwardAction = new QAction(tr("Forward"), this);
    forwardAction->setShortcut(QKeySequence(QStringLiteral("Alt+Right")));
    connect(forwardAction, &QAction::triggered, this, [this] {
        if (m_activePanel)
        {
            m_activePanel->goForward();
        }
    });

    auto* upAction = new QAction(tr("Up"), this);
    upAction->setShortcut(QKeySequence(QStringLiteral("Alt+Up")));
    connect(upAction, &QAction::triggered, this, [this] {
        if (m_activePanel)
        {
            m_activePanel->goUp();
        }
    });

    auto* refreshAction = new QAction(tr("Refresh"), this);
    refreshAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+R")));
    connect(refreshAction, &QAction::triggered, this, [this] {
        if (m_activePanel)
        {
            m_activePanel->refresh();
        }
    });

    auto* addressAction = new QAction(tr("Focus Address Bar"), this);
    addressAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+L")));
    connect(addressAction, &QAction::triggered, this, [this] {
        if (m_activePanel)
        {
            m_activePanel->focusAddressBar();
        }
    });

    auto* orientationAction = new QAction(tr("Toggle Panel Arrangement"), this);
    orientationAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+L")));
    connect(orientationAction, &QAction::triggered, this, &MainWindow::toggleSplitOrientation);

    auto* copyAction = new QAction(tr("Copy to Other Panel"), this);
    copyAction->setShortcut(QKeySequence(Qt::Key_F5));
    connect(copyAction, &QAction::triggered, this, &MainWindow::copySelected);

    auto* moveAction = new QAction(tr("Move to Other Panel"), this);
    moveAction->setShortcut(QKeySequence(Qt::Key_F6));
    connect(moveAction, &QAction::triggered, this, &MainWindow::moveSelected);

    auto* viewAction = new QAction(tr("View"), this);
    viewAction->setShortcut(QKeySequence(Qt::Key_F3));
    connect(viewAction, &QAction::triggered, this, &MainWindow::viewSelected);

    auto* newFolderAction = new QAction(tr("New Folder"), this);
    newFolderAction->setShortcut(QKeySequence(Qt::Key_F7));
    connect(newFolderAction, &QAction::triggered, this, &MainWindow::createFolder);

    auto* renameAction = new QAction(tr("Rename"), this);
    renameAction->setShortcut(QKeySequence(Qt::Key_F2));
    connect(renameAction, &QAction::triggered, this, &MainWindow::renameSelected);

    auto* deleteAction = new QAction(tr("Delete to Recycle Bin"), this);
    deleteAction->setShortcuts({QKeySequence(Qt::Key_F8), QKeySequence(QKeySequence::Delete)});
    connect(deleteAction, &QAction::triggered, this, [this] { deleteSelected(false); });

    auto* permanentDeleteAction = new QAction(tr("Delete Permanently"), this);
    permanentDeleteAction->setShortcut(QKeySequence(QStringLiteral("Shift+Delete")));
    connect(permanentDeleteAction, &QAction::triggered, this, [this] { deleteSelected(true); });

    auto* newFileAction = new QAction(tr("New File"), this);
    newFileAction->setShortcut(QKeySequence(QStringLiteral("Shift+F4")));
    connect(newFileAction, &QAction::triggered, this, &MainWindow::createFile);

    auto* openWithAction = new QAction(tr("Open With..."), this);
    connect(openWithAction, &QAction::triggered, this, &MainWindow::openWithSelected);

    auto* propertiesAction = new QAction(tr("Properties"), this);
    propertiesAction->setShortcut(QKeySequence(QStringLiteral("Alt+Return")));
    connect(propertiesAction, &QAction::triggered, this, &MainWindow::showProperties);

    auto* selectAllAction = new QAction(tr("Select All"), this);
    selectAllAction->setShortcut(QKeySequence::SelectAll);
    connect(selectAllAction, &QAction::triggered, this, [this] {
        if (m_activePanel)
        {
            m_activePanel->selectAll();
        }
    });

    auto* selectMaskAction = new QAction(tr("Select by Mask..."), this);
    selectMaskAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+M")));
    connect(selectMaskAction, &QAction::triggered, this, &MainWindow::selectByMask);

    auto* invertAction = new QAction(tr("Invert Selection"), this);
    invertAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+I")));
    connect(invertAction, &QAction::triggered, this, &MainWindow::invertSelection);

    auto* findAction = new QAction(tr("Find Files..."), this);
    findAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+F")));
    connect(findAction, &QAction::triggered, this, &MainWindow::openFindDialog);

    auto* multiRenameAction = new QAction(tr("Multi Rename..."), this);
    multiRenameAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+M")));
    connect(multiRenameAction, &QAction::triggered, this, &MainWindow::openMultiRename);

    auto* hashAction = new QAction(tr("Calculate Hashes..."), this);
    hashAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+H")));
    connect(hashAction, &QAction::triggered, this, &MainWindow::openHashDialog);

    auto* quitAction = new QAction(tr("Quit"), this);
    quitAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Q")));
    connect(quitAction, &QAction::triggered, this, &QWidget::close);

    auto* settingsAction = new QAction(tr("Settings..."), this);
    settingsAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+,")));
    connect(settingsAction, &QAction::triggered, this, &MainWindow::openSettings);

    auto* aboutAction = new QAction(tr("About FileCommander"), this);
    connect(aboutAction, &QAction::triggered, this, [this] {
        QMessageBox::about(this,
                           tr("About FileCommander"),
                           tr("FileCommander 0.1.0\nA fast native Windows file manager."));
    });

    QMenu* fileMenu = menuBar()->addMenu(tr("&File"));
    fileMenu->addAction(viewAction);
    fileMenu->addAction(copyAction);
    fileMenu->addAction(moveAction);
    fileMenu->addSeparator();
    fileMenu->addAction(newFolderAction);
    fileMenu->addAction(newFileAction);
    fileMenu->addAction(renameAction);
    fileMenu->addAction(deleteAction);
    fileMenu->addAction(permanentDeleteAction);
    fileMenu->addSeparator();
    fileMenu->addAction(openWithAction);
    fileMenu->addAction(propertiesAction);
    fileMenu->addSeparator();
    fileMenu->addAction(settingsAction);
    fileMenu->addAction(quitAction);

    QMenu* selectionMenu = menuBar()->addMenu(tr("&Selection"));
    selectionMenu->addAction(selectAllAction);
    selectionMenu->addAction(selectMaskAction);
    selectionMenu->addAction(invertAction);

    QMenu* toolsMenu = menuBar()->addMenu(tr("&Tools"));
    toolsMenu->addAction(findAction);
    toolsMenu->addAction(multiRenameAction);
    toolsMenu->addAction(hashAction);

    QMenu* navigationMenu = menuBar()->addMenu(tr("&Navigation"));
    navigationMenu->addAction(backAction);
    navigationMenu->addAction(forwardAction);
    navigationMenu->addAction(upAction);
    navigationMenu->addAction(refreshAction);
    navigationMenu->addSeparator();
    navigationMenu->addAction(addressAction);
    navigationMenu->addAction(orientationAction);

    QMenu* helpMenu = menuBar()->addMenu(tr("&Help"));
    helpMenu->addAction(aboutAction);
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    Settings& settings = Settings::instance();
    settings.setValue(QStringLiteral("window/geometry"), saveGeometry());
    settings.setValue(QStringLiteral("window/splitter"), m_splitter->saveState());

    const auto saveSide = [&settings](const char* tabsKey, const char* activeKey, const PanelTabs* tabs) {
        const QStringList paths = tabs->tabPaths();
        settings.setValue(QLatin1String(tabsKey), paths.join(u'\n'));
        settings.setValue(QLatin1String(activeKey), tabs->currentIndex());
    };
    saveSide("session/leftTabs", "session/leftActive", m_leftTabs);
    saveSide("session/rightTabs", "session/rightActive", m_rightTabs);
    settings.setValue(QStringLiteral("session/activeSide"),
                      m_activeTabs == m_rightTabs ? QStringLiteral("right") : QStringLiteral("left"));
    if (m_activePanel)
    {
        m_activePanel->saveViewState();
    }
    settings.sync();

    QMainWindow::closeEvent(event);
}

void MainWindow::restoreSession()
{
    Settings& settings = Settings::instance();
    const QByteArray geometry = settings.value(QStringLiteral("window/geometry")).toByteArray();
    if (!geometry.isEmpty())
    {
        restoreGeometry(geometry);
    }
    const QByteArray splitterState = settings.value(QStringLiteral("window/splitter")).toByteArray();
    if (!splitterState.isEmpty())
    {
        m_splitter->restoreState(splitterState);
    }
    const auto orientation = static_cast<Qt::Orientation>(
        settings.value(QStringLiteral("layout/orientation"), static_cast<int>(Qt::Horizontal)).toInt());
    m_splitter->setOrientation(orientation);

    const auto restoreSide = [&settings](const char* tabsKey, const char* activeKey, PanelTabs* tabs) {
        const QStringList paths =
            settings.value(QLatin1String(tabsKey)).toString().split(u'\n', Qt::SkipEmptyParts);
        const int active = settings.value(QLatin1String(activeKey), 0).toInt();
        if (paths.isEmpty())
        {
            tabs->addTab(QDir::homePath());
            return;
        }
        tabs->restoreTabs(paths, active);
    };
    restoreSide("session/leftTabs", "session/leftActive", m_leftTabs);
    restoreSide("session/rightTabs", "session/rightActive", m_rightTabs);

    const QString activeSide =
        settings.value(QStringLiteral("session/activeSide"), QStringLiteral("left")).toString();
    PanelTabs* activeTabs = activeSide == QStringLiteral("right") ? m_rightTabs : m_leftTabs;
    if (PanelWidget* panel = activeTabs->currentPanel())
    {
        panel->focusView();
    }
}

void MainWindow::toggleSplitOrientation()
{
    const Qt::Orientation orientation =
        m_splitter->orientation() == Qt::Horizontal ? Qt::Vertical : Qt::Horizontal;
    m_splitter->setOrientation(orientation);
    Settings::instance().setValue(QStringLiteral("layout/orientation"), static_cast<int>(orientation));
}

void MainWindow::openSettings()
{
    SettingsDialog dialog(this);
    connect(&dialog, &SettingsDialog::settingsApplied, this, &MainWindow::applySettings);
    dialog.exec();
}

void MainWindow::applySettings()
{
    const bool showHidden =
        Settings::instance().value(QLatin1String(settingsKey::behaviorShowHidden), false).toBool();
    for (PanelTabs* tabs : {m_leftTabs, m_rightTabs})
    {
        for (PanelWidget* panel : tabs->panels())
        {
            panel->model()->setShowHidden(showHidden);
            panel->refresh();
        }
    }
}

bool MainWindow::nativeEvent(const QByteArray& eventType, void* message, qintptr* result)
{
    long long menuResult = 0;
    if (win::handleShellMenuMessage(message, &menuResult))
    {
        if (result != nullptr)
        {
            *result = static_cast<qintptr>(menuResult);
        }
        return true;
    }
    return QMainWindow::nativeEvent(eventType, message, result);
}

} // namespace fc
