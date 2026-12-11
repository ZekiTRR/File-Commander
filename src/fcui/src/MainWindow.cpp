#include "fcui/MainWindow.h"

#include "fccore/Settings.h"
#include "fcops/Operation.h"
#include "fcops/OperationQueue.h"
#include "fcui/FindDialog.h"
#include "fcui/DiskAnalyzerDialog.h"
#include "fcui/CompareDialog.h"
#include "fcui/DeveloperToolsDialog.h"
#include "fcui/FileCompareDialog.h"
#include "fcui/HashDialog.h"
#include "fcui/IconService.h"
#include "fcui/FileTableModel.h"
#include "fcui/MultiRenameDialog.h"
#include "fcui/OperationHistoryDialog.h"
#include "fcui/OperationsPanel.h"
#include "fcui/PanelTabs.h"
#include "fcui/PanelWidget.h"
#include "fcui/ProfileDialog.h"
#include "fcui/QuickAccessPanel.h"
#include "fcui/SettingsDialog.h"
#include "fcui/ThemeManager.h"
#include "fcui/ViewerWindow.h"
#include "fcwin/FileOps.h"
#include "fcwin/ShellActions.h"
#include "fcwin/ShellContextMenu.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHash>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSplitter>
#include <QStandardPaths>
#include <QStatusBar>
#include <QToolBar>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <expected>
#include <functional>
#include <vector>

namespace fc {

MainWindow::MainWindow(bool primary, QWidget* parent)
    : QMainWindow(parent)
    , m_primary(primary)
{
    m_icons = new IconService(this);
    m_queue = new OperationQueue(this);
    setDockOptions(QMainWindow::AnimatedDocks | QMainWindow::AllowNestedDocks | QMainWindow::AllowTabbedDocks |
                   QMainWindow::GroupedDragging);
    createOperationsDock();

    m_mainToolBar = new QToolBar(tr("Main"), this);
    m_mainToolBar->setObjectName(QStringLiteral("mainToolBar"));
    m_mainToolBar->setMovable(true);
    m_mainToolBar->setAllowedAreas(Qt::AllToolBarAreas);
    addToolBar(Qt::TopToolBarArea, m_mainToolBar);

    m_outerSplitter = new QSplitter(Qt::Horizontal, this);
    m_leftColumn = new QSplitter(Qt::Vertical, m_outerSplitter);
    m_rightColumn = new QSplitter(Qt::Vertical, m_outerSplitter);
    m_outerSplitter->addWidget(m_leftColumn);
    m_outerSplitter->addWidget(m_rightColumn);
    m_outerSplitter->setChildrenCollapsible(false);
    m_leftColumn->setChildrenCollapsible(false);
    m_rightColumn->setChildrenCollapsible(false);
    m_outerSplitter->setSizes({600, 600});

    m_panes[0] = new PanelTabs(m_icons, m_leftColumn);
    m_leftColumn->addWidget(m_panes[0]);
    m_panes[1] = new PanelTabs(m_icons, m_rightColumn);
    m_rightColumn->addWidget(m_panes[1]);
    connectPane(m_panes[0]);
    connectPane(m_panes[1]);
    setCentralWidget(m_outerSplitter);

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
    auto* operationsPanel = new OperationsPanel(m_queue, dock);
    connect(operationsPanel, &OperationsPanel::undoRequested, this, &MainWindow::undoLastOperation);
    dock->setWidget(operationsPanel);
    addDockWidget(Qt::BottomDockWidgetArea, dock);
    m_operationsDock = dock;

    connect(m_queue, &OperationQueue::operationFinished, this, [this](Operation*) { refreshAllPanes(); });

    auto* stagingDock = new QDockWidget(tr("Staging"), this);
    stagingDock->setObjectName(QStringLiteral("stagingDock"));
    auto* stagingWidget = new QWidget(stagingDock);
    m_stagingList = new QListWidget(stagingWidget);
    auto* addButton = new QPushButton(tr("Add Selection"), stagingWidget);
    auto* copyButton = new QPushButton(tr("Copy to Other Panel"), stagingWidget);
    auto* moveButton = new QPushButton(tr("Move to Other Panel"), stagingWidget);
    auto* clearButton = new QPushButton(tr("Clear"), stagingWidget);
    connect(addButton, &QPushButton::clicked, this, &MainWindow::addSelectionToStaging);
    connect(copyButton, &QPushButton::clicked, this, [this] { copyStagedToOtherPanel(false); });
    connect(moveButton, &QPushButton::clicked, this, [this] { copyStagedToOtherPanel(true); });
    connect(clearButton, &QPushButton::clicked, this, [this] {
        m_stagingPaths.clear();
        updateStagingList();
    });
    auto* stagingButtons = new QHBoxLayout();
    stagingButtons->addWidget(addButton);
    stagingButtons->addWidget(copyButton);
    stagingButtons->addWidget(moveButton);
    stagingButtons->addWidget(clearButton);
    stagingButtons->addStretch(1);
    auto* stagingLayout = new QVBoxLayout(stagingWidget);
    stagingLayout->addWidget(m_stagingList, 1);
    stagingLayout->addLayout(stagingButtons);
    stagingDock->setWidget(stagingWidget);
    addDockWidget(Qt::RightDockWidgetArea, stagingDock);
    m_stagingDock = stagingDock;

    auto* quickAccessDock = new QDockWidget(tr("Quick Access"), this);
    quickAccessDock->setObjectName(QStringLiteral("quickAccessDock"));
    auto* quickAccess = new QuickAccessPanel(quickAccessDock);
    connect(quickAccess, &QuickAccessPanel::pathRequested, this, [this](const QString& path) {
        if (m_activePanel)
        {
            m_activePanel->navigateTo(path);
        }
    });
    quickAccessDock->setWidget(quickAccess);
    addDockWidget(Qt::LeftDockWidgetArea, quickAccessDock);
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
    PanelTabs* partner = partnerTabsOf(m_activeTabs);
    return partner != nullptr ? partner->currentPanel() : nullptr;
}

int MainWindow::paneIndexOf(PanelTabs* tabs) const
{
    for (int index = 0; index < static_cast<int>(m_panes.size()); ++index)
    {
        if (m_panes[static_cast<std::size_t>(index)] == tabs)
        {
            return index;
        }
    }
    return -1;
}

PanelTabs* MainWindow::partnerTabsOf(PanelTabs* tabs) const
{
    const int index = paneIndexOf(tabs);
    if (index < 0 || index >= m_paneCount)
    {
        return nullptr;
    }
    const int partner = index ^ 1; // the other pane of the same row
    if (partner >= m_paneCount)
    {
        return nullptr;
    }
    return m_panes[static_cast<std::size_t>(partner)];
}

void MainWindow::connectPane(PanelTabs* pane)
{
    connect(pane, &PanelTabs::currentPanelChanged, this, &MainWindow::setActivePanel);
    connect(pane, &PanelTabs::panelAdded, this, &MainWindow::connectPanel);
    connect(pane, &PanelTabs::switchPanelRequested, this, &MainWindow::switchPanel);
}

void MainWindow::ensurePane(int index)
{
    if (index < 0 || index >= static_cast<int>(m_panes.size()) || m_panes[static_cast<std::size_t>(index)] != nullptr)
    {
        return;
    }
    QSplitter* column = (index % 2 == 0) ? m_leftColumn : m_rightColumn;
    auto* pane = new PanelTabs(m_icons, column);
    column->addWidget(pane);
    m_panes[static_cast<std::size_t>(index)] = pane;
    connectPane(pane);
}

void MainWindow::setPaneCount(int count)
{
    count = count == 4 ? 4 : 2;
    if (count == 4)
    {
        ensurePane(2);
        ensurePane(3);
    }
    for (int index = 0; index < static_cast<int>(m_panes.size()); ++index)
    {
        PanelTabs* pane = m_panes[static_cast<std::size_t>(index)];
        if (pane == nullptr)
        {
            continue;
        }
        if (index >= count)
        {
            pane->hide();
            continue;
        }
        pane->show();
        if (pane->currentPanel() == nullptr)
        {
            pane->addTab(QDir::homePath());
        }
    }
    m_paneCount = count;
    Settings::instance().setValue(QStringLiteral("layout/paneCount"), count);

    if (m_fourPanesAction != nullptr)
    {
        const QSignalBlocker blocker(m_fourPanesAction);
        m_fourPanesAction->setChecked(count == 4);
    }
    if (m_activePanel == nullptr || m_activeTabs == nullptr || paneIndexOf(m_activeTabs) >= m_paneCount)
    {
        if (PanelWidget* panel = m_panes[0]->currentPanel())
        {
            panel->focusView();
        }
    }
}

void MainWindow::refreshAllPanes()
{
    for (PanelTabs* pane : m_panes)
    {
        if (pane != nullptr && pane->isVisible())
        {
            pane->refreshAll();
        }
    }
}

void MainWindow::switchPanel(PanelWidget* from)
{
    PanelTabs* target = partnerTabsOf(tabsForPanel(from));
    if (target != nullptr && target->currentPanel() != nullptr)
    {
        target->currentPanel()->focusView();
    }
}

void MainWindow::updateWindowTitle()
{
    const QString path = m_activePanel ? m_activePanel->currentPath() : QString();
    setWindowTitle(tr("%1 - FileCommander").arg(QDir::toNativeSeparators(path)));
}

bool MainWindow::ensureLocalPanel()
{
    if (!m_activePanel)
    {
        return false;
    }
    if (m_activePanel->isArchivePath())
    {
        statusBar()->showMessage(tr("Not supported inside archives yet"), 2500);
        return false;
    }
    return true;
}

void MainWindow::copySelected()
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
    PanelWidget* target = otherPanel();
    if (target == nullptr)
    {
        return;
    }
    OperationRequest request;
    if (m_activePanel->isArchivePath())
    {
        if (target->isArchivePath())
        {
            statusBar()->showMessage(tr("Cannot extract from one archive into another"), 2500);
            return;
        }
        request.type = OperationType::Extract;
        request.sources = sources;
        request.targetDirectory = target->currentPath();
    }
    else
    {
        request.type = OperationType::Copy;
        request.sources = sources;
        request.targetDirectory = target->currentPath();
        request.conflictPolicy = ConflictPolicy::AutoRename;
    }
    m_queue->enqueue(std::move(request));
}

void MainWindow::moveSelected()
{
    if (!ensureLocalPanel())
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
    if (m_activePanel->isArchivePath())
    {
        m_activePanel->openArchiveEntry(paths.first());
        return;
    }
    auto* viewer = new ViewerWindow(paths.first(), this);
    viewer->show();
}

void MainWindow::deleteSelected(bool permanent)
{
    if (!ensureLocalPanel())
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
    refreshAllPanes();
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
    connect(&dialog, &MultiRenameDialog::renamed, this, [this] { refreshAllPanes(); });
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

void MainWindow::openDiskAnalyzer()
{
    if (!m_activePanel)
    {
        return;
    }
    auto* dialog = new DiskAnalyzerDialog(m_activePanel->currentPath(), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
}

void MainWindow::openCompareDialog()
{
    PanelWidget* left = m_panes[0] != nullptr ? m_panes[0]->currentPanel() : nullptr;
    PanelWidget* right = m_panes[1] != nullptr ? m_panes[1]->currentPanel() : nullptr;
    if (left == nullptr || right == nullptr)
    {
        return;
    }
    if (left->isArchivePath() || right->isArchivePath())
    {
        statusBar()->showMessage(tr("Not supported inside archives yet"), 2500);
        return;
    }
    auto* dialog = new CompareDialog(left->currentPath(), right->currentPath(), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &CompareDialog::changed, this, [this] { refreshAllPanes(); });
    dialog->show();
}

void MainWindow::openDeveloperTools()
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedPaths();
    if (paths.size() != 1)
    {
        statusBar()->showMessage(tr("Select exactly one file"), 2000);
        return;
    }
    auto* dialog = new DeveloperToolsDialog(paths.first(), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
}

void MainWindow::compareFiles()
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedPaths();
    if (paths.size() != 2)
    {
        statusBar()->showMessage(tr("Select exactly two files"), 2000);
        return;
    }
    auto* dialog = new FileCompareDialog(paths.at(0), paths.at(1), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
}

void MainWindow::undoLastOperation()
{
    Operation* operation = m_queue->lastUndoable();
    if (operation == nullptr)
    {
        statusBar()->showMessage(tr("Nothing to undo"), 2000);
        return;
    }

    // Snapshot the journal before retiring the operation.
    const QStringList createdTargets = operation->undoCreatedTargets();
    const QList<QPair<QString, QString>> movedPairs = operation->undoMovedPairs();
    const QStringList createdDirectories = operation->undoCreatedDirectories();
    m_queue->clearFinished();

    if (!createdTargets.isEmpty())
    {
        // Inverse of a copy: send the created targets to the Recycle Bin.
        OperationRequest request;
        request.type = OperationType::Recycle;
        request.sources = createdTargets;
        m_queue->enqueue(std::move(request));
        return;
    }
    if (!movedPairs.isEmpty())
    {
        QHash<QString, QStringList> targetsByOrigin;
        for (const auto& [source, target] : movedPairs)
        {
            targetsByOrigin[QFileInfo(source).absolutePath()].append(target);
        }
        for (auto it = targetsByOrigin.cbegin(); it != targetsByOrigin.cend(); ++it)
        {
            OperationRequest request;
            request.type = OperationType::Move;
            request.sources = it.value();
            request.targetDirectory = QDir::fromNativeSeparators(it.key());
            request.conflictPolicy = ConflictPolicy::AutoRename;
            m_queue->enqueue(std::move(request));
        }
        return;
    }
    for (const QString& directory : createdDirectories)
    {
        QDir().rmdir(directory); // only removes it when empty
    }
    refreshAllPanes();
}

void MainWindow::showCommandPalette()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Command Palette"));
    dialog.resize(520, 420);
    auto* layout = new QVBoxLayout(&dialog);
    auto* edit = new QLineEdit(&dialog);
    edit->setPlaceholderText(tr("Type a command..."));
    auto* list = new QListWidget(&dialog);
    layout->addWidget(edit);
    layout->addWidget(list, 1);

    std::vector<QAction*> commands;
    const std::function<void(QMenu*)> collect = [&commands, &collect](QMenu* menu) {
        for (QAction* action : menu->actions())
        {
            if (action->isSeparator())
            {
                continue;
            }
            if (action->menu() != nullptr)
            {
                collect(action->menu());
                continue;
            }
            commands.push_back(action);
        }
    };
    for (QAction* menuAction : menuBar()->actions())
    {
        if (menuAction->menu() != nullptr)
        {
            collect(menuAction->menu());
        }
    }

    const auto rebuild = [&] {
        const QString needle = edit->text().trimmed();
        list->clear();
        for (QAction* action : commands)
        {
            const QString text = action->text().remove(u'&');
            const QString shortcut = action->shortcut().toString(QKeySequence::NativeText);
            if (!needle.isEmpty() && !text.contains(needle, Qt::CaseInsensitive) &&
                !shortcut.contains(needle, Qt::CaseInsensitive))
            {
                continue;
            }
            auto* item = new QListWidgetItem(shortcut.isEmpty() ? text : QStringLiteral("%1    %2").arg(text, shortcut),
                                            list);
            item->setData(Qt::UserRole, QVariant::fromValue<QObject*>(action));
        }
        if (list->count() > 0)
        {
            list->setCurrentRow(0);
        }
    };
    connect(edit, &QLineEdit::textChanged, &dialog, [&] { rebuild(); });

    const auto trigger = [&] {
        QListWidgetItem* item = list->currentItem();
        if (item == nullptr)
        {
            return;
        }
        auto* action = qobject_cast<QAction*>(item->data(Qt::UserRole).value<QObject*>());
        dialog.accept();
        if (action != nullptr && action->isEnabled())
        {
            action->trigger();
        }
    };
    connect(list, &QListWidget::itemActivated, &dialog, [&](QListWidgetItem*) { trigger(); });
    connect(edit, &QLineEdit::returnPressed, &dialog, trigger);

    rebuild();
    dialog.exec();
}

QStringList MainWindow::workspaceNames() const
{
    return Settings::instance().keys(QStringLiteral("workspaces"));
}

void MainWindow::saveWorkspace()
{
    bool accepted = false;
    const QString name =
        QInputDialog::getText(this, tr("Save Workspace"), tr("Name:"), QLineEdit::Normal, QString(), &accepted);
    if (!accepted || name.isEmpty())
    {
        return;
    }

    QJsonObject root;
    root.insert(QStringLiteral("paneCount"), m_paneCount);
    root.insert(QStringLiteral("orientation"), static_cast<int>(m_outerSplitter->orientation()));
    QJsonArray panes;
    for (PanelTabs* pane : m_panes)
    {
        if (pane == nullptr)
        {
            continue;
        }
        QJsonObject paneObject;
        paneObject.insert(QStringLiteral("tabs"), QJsonArray::fromStringList(pane->tabPaths()));
        paneObject.insert(QStringLiteral("active"), pane->currentIndex());
        panes.append(paneObject);
    }
    root.insert(QStringLiteral("panes"), panes);
    root.insert(QStringLiteral("activePane"), paneIndexOf(m_activeTabs));

    Settings::instance().setValue(QStringLiteral("workspaces/") + name,
                                  QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)));
}

void MainWindow::loadWorkspace(const QString& name)
{
    const QString json = Settings::instance().value(QStringLiteral("workspaces/") + name).toString();
    if (json.isEmpty())
    {
        return;
    }
    const QJsonObject root = QJsonDocument::fromJson(json.toUtf8()).object();
    setPaneCount(root.value(QStringLiteral("paneCount")).toInt(2));
    m_outerSplitter->setOrientation(static_cast<Qt::Orientation>(
        root.value(QStringLiteral("orientation")).toInt(static_cast<int>(Qt::Horizontal))));

    const QJsonArray panes = root.value(QStringLiteral("panes")).toArray();
    for (qsizetype index = 0; index < panes.size() && index < 4; ++index)
    {
        PanelTabs* pane = m_panes[static_cast<std::size_t>(index)];
        if (pane == nullptr)
        {
            continue;
        }
        const QJsonObject paneObject = panes.at(index).toObject();
        QStringList paths;
        for (const QJsonValue& value : paneObject.value(QStringLiteral("tabs")).toArray())
        {
            paths.append(value.toString());
        }
        if (!paths.isEmpty())
        {
            pane->resetTabs(paths, paneObject.value(QStringLiteral("active")).toInt());
        }
    }

    const int activePane = root.value(QStringLiteral("activePane")).toInt();
    if (activePane >= 0 && activePane < m_paneCount && m_panes[static_cast<std::size_t>(activePane)] != nullptr)
    {
        if (PanelWidget* panel = m_panes[static_cast<std::size_t>(activePane)]->currentPanel())
        {
            panel->focusView();
        }
    }
}

void MainWindow::addSelectionToStaging()
{
    if (!m_activePanel)
    {
        return;
    }
    if (m_activePanel->isArchivePath())
    {
        statusBar()->showMessage(tr("Not supported inside archives yet"), 2500);
        return;
    }
    for (const QString& path : m_activePanel->selectedPaths())
    {
        if (!m_stagingPaths.contains(path))
        {
            m_stagingPaths.append(path);
        }
    }
    updateStagingList();
}

void MainWindow::updateStagingList()
{
    if (m_stagingList == nullptr)
    {
        return;
    }
    m_stagingList->clear();
    m_stagingList->addItems(m_stagingPaths);
}

void MainWindow::copyStagedToOtherPanel(bool move)
{
    PanelWidget* target = otherPanel();
    if (target == nullptr || m_stagingPaths.isEmpty())
    {
        return;
    }
    OperationRequest request;
    request.type = move ? OperationType::Move : OperationType::Copy;
    request.sources = m_stagingPaths;
    request.targetDirectory = target->currentPath();
    request.conflictPolicy = ConflictPolicy::AutoRename;
    m_queue->enqueue(std::move(request));
}

void MainWindow::copyCurrentPath()
{
    if (!m_activePanel)
    {
        return;
    }
    QApplication::clipboard()->setText(QDir::toNativeSeparators(m_activePanel->currentPath()));
}

void MainWindow::copySelectedNames()
{
    if (!m_activePanel)
    {
        return;
    }
    QStringList names;
    for (const QString& path : m_activePanel->selectedPaths())
    {
        names.append(QFileInfo(path).fileName());
    }
    if (!names.isEmpty())
    {
        QApplication::clipboard()->setText(names.join(u'\n'));
    }
}

void MainWindow::openTerminal()
{
    if (!ensureLocalPanel())
    {
        return;
    }
    const QString directory = QDir::toNativeSeparators(m_activePanel->currentPath());
    const QString windowsTerminal = QStandardPaths::findExecutable(QStringLiteral("wt.exe"));
    if (!windowsTerminal.isEmpty())
    {
        QProcess::startDetached(windowsTerminal, {QStringLiteral("-d"), directory});
        return;
    }
    QProcess::startDetached(QStringLiteral("cmd.exe"), {}, directory);
}

void MainWindow::wipeSelected()
{
    if (!ensureLocalPanel())
    {
        return;
    }
    const QStringList sources = m_activePanel->selectedPaths();
    if (sources.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    const auto answer = QMessageBox::warning(
        this,
        tr("Wipe"),
        tr("Overwrite and delete %1 item(s)? This cannot be undone.").arg(sources.size()),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (answer != QMessageBox::Yes)
    {
        return;
    }
    OperationRequest request;
    request.type = OperationType::Wipe;
    request.sources = sources;
    m_queue->enqueue(std::move(request));
}

void MainWindow::splitSelected()
{
    if (!ensureLocalPanel())
    {
        return;
    }
    const QStringList sources = m_activePanel->selectedPaths();
    if (sources.size() != 1 || QFileInfo(sources.first()).isDir())
    {
        statusBar()->showMessage(tr("Select exactly one file to split"), 2000);
        return;
    }
    bool accepted = false;
    const int megabytes =
        QInputDialog::getInt(this, tr("Split File"), tr("Part size (MB):"), 100, 1, 1024 * 1024, 1, &accepted);
    if (!accepted)
    {
        return;
    }
    OperationRequest request;
    request.type = OperationType::Split;
    request.sources = sources;
    request.option = static_cast<std::uint64_t>(megabytes) * 1024 * 1024;
    m_queue->enqueue(std::move(request));
}

void MainWindow::combineSelected()
{
    if (!ensureLocalPanel())
    {
        return;
    }
    const QStringList sources = m_activePanel->selectedPaths();
    if (sources.size() != 1 || !sources.first().endsWith(QStringLiteral(".001"), Qt::CaseInsensitive))
    {
        statusBar()->showMessage(tr("Select the first part (.001)"), 2000);
        return;
    }
    OperationRequest request;
    request.type = OperationType::Combine;
    request.sources = sources;
    m_queue->enqueue(std::move(request));
}

void MainWindow::showDataStreams()
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList sources = m_activePanel->selectedPaths();
    if (sources.size() != 1)
    {
        statusBar()->showMessage(tr("Select exactly one item"), 2000);
        return;
    }
    const QString path = sources.first();
    auto* watcher = new QFutureWatcher<std::expected<std::vector<win::DataStream>, win::FileOpError>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, path] {
        const auto result = watcher->result();
        watcher->deleteLater();
        if (!result)
        {
            QMessageBox::warning(this, tr("Data Streams"), result.error().message);
            return;
        }
        QStringList lines;
        for (const win::DataStream& stream : *result)
        {
            lines.append(QStringLiteral("%1    %2 bytes").arg(stream.name).arg(stream.size));
        }
        if (lines.isEmpty())
        {
            lines.append(tr("No streams"));
        }
        QMessageBox::information(this, tr("Data Streams - %1").arg(QFileInfo(path).fileName()), lines.join(u'\n'));
    });
    watcher->setFuture(QtConcurrent::run(&win::listAlternateStreams, path));
}

void MainWindow::createViewMenu()
{
    QMenu* viewMenu = menuBar()->addMenu(tr("&View"));

    auto* fullScreenAction = new QAction(tr("Full Screen"), this);
    fullScreenAction->setShortcut(QKeySequence(Qt::Key_F11));
    fullScreenAction->setCheckable(true);
    connect(fullScreenAction, &QAction::toggled, this, [this](bool checked) {
        if (checked)
        {
            showFullScreen();
        }
        else
        {
            showNormal();
        }
    });

    auto* compactAction = new QAction(tr("Compact Mode"), this);
    compactAction->setCheckable(true);
    connect(compactAction, &QAction::toggled, this, &MainWindow::setCompactMode);

    auto* customizeToolbarAction = new QAction(tr("Customize Toolbar..."), this);
    connect(customizeToolbarAction, &QAction::triggered, this, &MainWindow::customizeToolbar);

    viewMenu->addAction(fullScreenAction);
    viewMenu->addAction(compactAction);
    viewMenu->addSeparator();
    viewMenu->addAction(m_mainToolBar->toggleViewAction());
    viewMenu->addAction(m_operationsDock->toggleViewAction());
    viewMenu->addAction(m_stagingDock->toggleViewAction());
    viewMenu->addSeparator();
    viewMenu->addAction(customizeToolbarAction);
}

void MainWindow::setCompactMode(bool compact)
{
    menuBar()->setVisible(!compact);
    statusBar()->setVisible(!compact);
}

void MainWindow::registerToolbarAction(const QString& key, QAction* action)
{
    m_toolbarActions.insert(key, action);
}

QStringList MainWindow::toolbarActionKeys() const
{
    const QString stored = Settings::instance().value(QStringLiteral("toolbar/actions")).toString();
    if (!stored.isEmpty())
    {
        return stored.split(u'\n', Qt::SkipEmptyParts);
    }
    return {QStringLiteral("back"),     QStringLiteral("forward"), QStringLiteral("up"),
            QStringLiteral("refresh"), QStringLiteral("copy"),    QStringLiteral("move"),
            QStringLiteral("delete"),  QStringLiteral("view")};
}

void MainWindow::rebuildToolbar()
{
    if (m_mainToolBar == nullptr)
    {
        return;
    }
    m_mainToolBar->clear();
    for (const QString& key : toolbarActionKeys())
    {
        if (QAction* action = m_toolbarActions.value(key))
        {
            m_mainToolBar->addAction(action);
        }
    }
}

void MainWindow::customizeToolbar()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Customize Toolbar"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* list = new QListWidget(&dialog);

    const QStringList configured = toolbarActionKeys();
    QStringList keys = configured;
    for (auto it = m_toolbarActions.cbegin(); it != m_toolbarActions.cend(); ++it)
    {
        if (!keys.contains(it.key()))
        {
            keys.append(it.key());
        }
    }
    for (const QString& key : keys)
    {
        QAction* action = m_toolbarActions.value(key);
        if (action == nullptr)
        {
            continue;
        }
        auto* item = new QListWidgetItem(action->text().remove(u'&'), list);
        item->setData(Qt::UserRole, key);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(configured.contains(key) ? Qt::Checked : Qt::Unchecked);
    }

    auto* upButton = new QPushButton(tr("Move Up"), &dialog);
    auto* downButton = new QPushButton(tr("Move Down"), &dialog);
    connect(upButton, &QPushButton::clicked, &dialog, [list] {
        const int row = list->currentRow();
        if (row <= 0)
        {
            return;
        }
        QListWidgetItem* item = list->takeItem(row);
        list->insertItem(row - 1, item);
        list->setCurrentRow(row - 1);
    });
    connect(downButton, &QPushButton::clicked, &dialog, [list] {
        const int row = list->currentRow();
        if (row < 0 || row + 1 >= list->count())
        {
            return;
        }
        QListWidgetItem* item = list->takeItem(row);
        list->insertItem(row + 1, item);
        list->setCurrentRow(row + 1);
    });
    auto* orderRow = new QHBoxLayout();
    orderRow->addWidget(upButton);
    orderRow->addWidget(downButton);
    orderRow->addStretch(1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [this, list, &dialog] {
        QStringList selected;
        for (int row = 0; row < list->count(); ++row)
        {
            QListWidgetItem* item = list->item(row);
            if (item->checkState() == Qt::Checked)
            {
                selected.append(item->data(Qt::UserRole).toString());
            }
        }
        Settings::instance().setValue(QStringLiteral("toolbar/actions"), selected.join(u'\n'));
        rebuildToolbar();
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    layout->addWidget(list, 1);
    layout->addLayout(orderRow);
    layout->addWidget(buttons);
    dialog.resize(420, 420);
    dialog.exec();
}

void MainWindow::pastePathFromClipboard()
{
    if (!m_activePanel)
    {
        return;
    }
    const QString text = QApplication::clipboard()->text().trimmed();
    if (!text.isEmpty())
    {
        m_activePanel->navigateTo(text);
    }
}

void MainWindow::copySelectedNamesWithoutExtension()
{
    if (!m_activePanel)
    {
        return;
    }
    QStringList names;
    for (const QString& path : m_activePanel->selectedPaths())
    {
        names.append(QFileInfo(path).completeBaseName());
    }
    if (!names.isEmpty())
    {
        QApplication::clipboard()->setText(names.join(u'\n'));
    }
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

    m_fourPanesAction = new QAction(tr("Four Panels"), this);
    m_fourPanesAction->setCheckable(true);
    m_fourPanesAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+Q")));
    connect(m_fourPanesAction, &QAction::toggled, this, [this](bool checked) { setPaneCount(checked ? 4 : 2); });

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

    auto* exportAction = new QAction(tr("Export Listing..."), this);
    connect(exportAction, &QAction::triggered, this, [this] {
        if (m_activePanel)
        {
            m_activePanel->exportListing();
        }
    });

    auto* diskAnalyzerAction = new QAction(tr("Disk Analyzer..."), this);
    connect(diskAnalyzerAction, &QAction::triggered, this, &MainWindow::openDiskAnalyzer);

    auto* compareAction = new QAction(tr("Compare Directories..."), this);
    compareAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+C")));
    connect(compareAction, &QAction::triggered, this, &MainWindow::openCompareDialog);

    auto* developerToolsAction = new QAction(tr("Developer Tools..."), this);
    developerToolsAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+F3")));
    connect(developerToolsAction, &QAction::triggered, this, &MainWindow::openDeveloperTools);

    auto* compareFilesAction = new QAction(tr("Compare Files..."), this);
    connect(compareFilesAction, &QAction::triggered, this, &MainWindow::compareFiles);

    auto* undoAction = new QAction(tr("Undo Last Operation"), this);
    undoAction->setShortcut(QKeySequence::Undo);
    connect(undoAction, &QAction::triggered, this, &MainWindow::undoLastOperation);

    auto* historyAction = new QAction(tr("Operation History..."), this);
    connect(historyAction, &QAction::triggered, this, [this] {
        auto* dialog = new OperationHistoryDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->show();
    });

    auto* wipeAction = new QAction(tr("Wipe..."), this);
    connect(wipeAction, &QAction::triggered, this, &MainWindow::wipeSelected);

    auto* splitAction = new QAction(tr("Split File..."), this);
    connect(splitAction, &QAction::triggered, this, &MainWindow::splitSelected);

    auto* combineAction = new QAction(tr("Combine Parts"), this);
    connect(combineAction, &QAction::triggered, this, &MainWindow::combineSelected);

    auto* streamsAction = new QAction(tr("Data Streams..."), this);
    connect(streamsAction, &QAction::triggered, this, &MainWindow::showDataStreams);

    auto* commandPaletteAction = new QAction(tr("Command Palette..."), this);
    commandPaletteAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+P")));
    connect(commandPaletteAction, &QAction::triggered, this, &MainWindow::showCommandPalette);

    auto* copyPathAction = new QAction(tr("Copy Path"), this);
    copyPathAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Alt+C")));
    connect(copyPathAction, &QAction::triggered, this, &MainWindow::copyCurrentPath);

    auto* copyNamesAction = new QAction(tr("Copy Names"), this);
    copyNamesAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Alt+N")));
    connect(copyNamesAction, &QAction::triggered, this, &MainWindow::copySelectedNames);

    auto* copyBaseNamesAction = new QAction(tr("Copy Names Without Extension"), this);
    connect(copyBaseNamesAction, &QAction::triggered, this, &MainWindow::copySelectedNamesWithoutExtension);

    auto* pastePathAction = new QAction(tr("Paste Path from Clipboard"), this);
    connect(pastePathAction, &QAction::triggered, this, &MainWindow::pastePathFromClipboard);

    auto* terminalAction = new QAction(tr("Open Terminal Here"), this);
    terminalAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Alt+T")));
    connect(terminalAction, &QAction::triggered, this, &MainWindow::openTerminal);

    auto* quitAction = new QAction(tr("Quit"), this);
    quitAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Q")));
    connect(quitAction, &QAction::triggered, this, &QWidget::close);

    auto* newWindowAction = new QAction(tr("New Window"), this);
    newWindowAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+N")));
    connect(newWindowAction, &QAction::triggered, this, [] {
        auto* window = new MainWindow(false);
        window->setAttribute(Qt::WA_DeleteOnClose);
        window->show();
    });

    auto* settingsAction = new QAction(tr("Settings..."), this);
    settingsAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+,")));
    connect(settingsAction, &QAction::triggered, this, &MainWindow::openSettings);

    auto* profilesAction = new QAction(tr("Profiles..."), this);
    connect(profilesAction, &QAction::triggered, this, [this] {
        ProfileDialog dialog(this);
        dialog.exec();
    });

    auto* aboutAction = new QAction(tr("About FileCommander"), this);
    connect(aboutAction, &QAction::triggered, this, [this] {
        QMessageBox::about(this,
                           tr("About FileCommander"),
                           tr("FileCommander 0.1.0\nA fast native Windows file manager."));
    });

    QMenu* fileMenu = menuBar()->addMenu(tr("&File"));
    fileMenu->addAction(undoAction);
    fileMenu->addSeparator();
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
    fileMenu->addAction(copyPathAction);
    fileMenu->addAction(copyNamesAction);
    fileMenu->addAction(copyBaseNamesAction);
    fileMenu->addAction(terminalAction);
    fileMenu->addSeparator();
    fileMenu->addAction(settingsAction);
    fileMenu->addAction(profilesAction);
    fileMenu->addAction(newWindowAction);
    fileMenu->addAction(quitAction);

    QMenu* selectionMenu = menuBar()->addMenu(tr("&Selection"));
    selectionMenu->addAction(selectAllAction);
    selectionMenu->addAction(selectMaskAction);
    selectionMenu->addAction(invertAction);

    QMenu* toolsMenu = menuBar()->addMenu(tr("&Tools"));
    toolsMenu->addAction(commandPaletteAction);
    toolsMenu->addSeparator();
    toolsMenu->addAction(findAction);
    toolsMenu->addAction(multiRenameAction);
    toolsMenu->addAction(hashAction);
    toolsMenu->addAction(exportAction);
    toolsMenu->addAction(diskAnalyzerAction);
    toolsMenu->addAction(compareAction);
    toolsMenu->addAction(developerToolsAction);
    toolsMenu->addAction(compareFilesAction);
    toolsMenu->addAction(historyAction);
    toolsMenu->addAction(wipeAction);
    toolsMenu->addAction(splitAction);
    toolsMenu->addAction(combineAction);
    toolsMenu->addAction(streamsAction);

    QMenu* navigationMenu = menuBar()->addMenu(tr("&Navigation"));
    navigationMenu->addAction(backAction);
    navigationMenu->addAction(forwardAction);
    navigationMenu->addAction(upAction);
    navigationMenu->addAction(refreshAction);
    navigationMenu->addSeparator();
    navigationMenu->addAction(addressAction);
    navigationMenu->addAction(pastePathAction);
    navigationMenu->addAction(orientationAction);
    navigationMenu->addAction(m_fourPanesAction);

    QMenu* helpMenu = menuBar()->addMenu(tr("&Help"));
    helpMenu->addAction(aboutAction);

    QMenu* workspacesMenu = menuBar()->addMenu(tr("&Workspaces"));
    auto* saveWorkspaceAction = new QAction(tr("Save Current..."), this);
    connect(saveWorkspaceAction, &QAction::triggered, this, &MainWindow::saveWorkspace);
    workspacesMenu->addAction(saveWorkspaceAction);
    QMenu* loadWorkspaceMenu = workspacesMenu->addMenu(tr("Load"));
    connect(loadWorkspaceMenu, &QMenu::aboutToShow, this, [this, loadWorkspaceMenu] {
        loadWorkspaceMenu->clear();
        const QStringList names = workspaceNames();
        if (names.isEmpty())
        {
            QAction* empty = loadWorkspaceMenu->addAction(tr("(none)"));
            empty->setEnabled(false);
            return;
        }
        for (const QString& name : names)
        {
            QAction* action = loadWorkspaceMenu->addAction(name);
            connect(action, &QAction::triggered, this, [this, name] { loadWorkspace(name); });
        }
    });

    registerToolbarAction(QStringLiteral("back"), backAction);
    registerToolbarAction(QStringLiteral("forward"), forwardAction);
    registerToolbarAction(QStringLiteral("up"), upAction);
    registerToolbarAction(QStringLiteral("refresh"), refreshAction);
    registerToolbarAction(QStringLiteral("copy"), copyAction);
    registerToolbarAction(QStringLiteral("move"), moveAction);
    registerToolbarAction(QStringLiteral("delete"), deleteAction);
    registerToolbarAction(QStringLiteral("view"), viewAction);
    registerToolbarAction(QStringLiteral("settings"), settingsAction);
    rebuildToolbar();
    createViewMenu();
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    if (!m_primary)
    {
        QMainWindow::closeEvent(event);
        return;
    }
    Settings& settings = Settings::instance();
    settings.setValue(QStringLiteral("window/geometry"), saveGeometry());
    settings.setValue(QStringLiteral("window/splitter"), m_outerSplitter->saveState());
    settings.setValue(QStringLiteral("window/state"), saveState(1));

    for (int index = 0; index < static_cast<int>(m_panes.size()); ++index)
    {
        const PanelTabs* pane = m_panes[static_cast<std::size_t>(index)];
        if (pane == nullptr)
        {
            continue;
        }
        const QString prefix = QStringLiteral("session/pane%1").arg(index);
        settings.setValue(prefix + QStringLiteral("Tabs"), pane->tabPaths().join(u'\n'));
        settings.setValue(prefix + QStringLiteral("Active"), pane->currentIndex());
    }
    settings.setValue(QStringLiteral("session/activePane"), paneIndexOf(m_activeTabs));
    settings.setValue(QStringLiteral("layout/paneCount"), m_paneCount);

    if (m_activePanel)
    {
        m_activePanel->saveViewState();
    }
    settings.sync();

    QMainWindow::closeEvent(event);
}

void MainWindow::restoreSession()
{
    if (!m_primary)
    {
        // Extra windows start fresh and never overwrite the main session.
        m_panes[0]->addTab(QDir::homePath());
        m_panes[1]->addTab(QDir::homePath());
        if (PanelWidget* panel = m_panes[0]->currentPanel())
        {
            panel->focusView();
        }
        return;
    }
    Settings& settings = Settings::instance();
    const QByteArray geometry = settings.value(QStringLiteral("window/geometry")).toByteArray();
    if (!geometry.isEmpty())
    {
        restoreGeometry(geometry);
    }
    const QByteArray splitterState = settings.value(QStringLiteral("window/splitter")).toByteArray();
    if (!splitterState.isEmpty())
    {
        m_outerSplitter->restoreState(splitterState);
    }
    const QByteArray windowState = settings.value(QStringLiteral("window/state")).toByteArray();
    if (!windowState.isEmpty())
    {
        restoreState(windowState, 1); // docks and toolbars
    }
    const auto orientation = static_cast<Qt::Orientation>(
        settings.value(QStringLiteral("layout/orientation"), static_cast<int>(Qt::Horizontal)).toInt());
    m_outerSplitter->setOrientation(orientation);

    setPaneCount(settings.value(QStringLiteral("layout/paneCount"), 2).toInt());
    for (int index = 0; index < static_cast<int>(m_panes.size()); ++index)
    {
        PanelTabs* pane = m_panes[static_cast<std::size_t>(index)];
        if (pane == nullptr)
        {
            continue;
        }
        const QString prefix = QStringLiteral("session/pane%1").arg(index);
        const QStringList paths =
            settings.value(prefix + QStringLiteral("Tabs")).toString().split(u'\n', Qt::SkipEmptyParts);
        const int active = settings.value(prefix + QStringLiteral("Active"), 0).toInt();
        if (paths.isEmpty())
        {
            if (pane->currentPanel() == nullptr)
            {
                pane->addTab(QDir::homePath());
            }
        }
        else
        {
            pane->resetTabs(paths, active);
        }
    }

    const int activePane =
        std::clamp(settings.value(QStringLiteral("session/activePane"), 0).toInt(), 0, m_paneCount - 1);
    if (PanelWidget* panel = m_panes[static_cast<std::size_t>(activePane)]->currentPanel())
    {
        panel->focusView();
    }
}

void MainWindow::toggleSplitOrientation()
{
    const Qt::Orientation orientation =
        m_outerSplitter->orientation() == Qt::Horizontal ? Qt::Vertical : Qt::Horizontal;
    m_outerSplitter->setOrientation(orientation);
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
    for (PanelTabs* pane : m_panes)
    {
        if (pane == nullptr)
        {
            continue;
        }
        for (PanelWidget* panel : pane->panels())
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
