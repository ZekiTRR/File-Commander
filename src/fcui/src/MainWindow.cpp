#include "fcui/MainWindow.h"
#include "AppearanceRuntime.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fcops/Operation.h"
#include "fcops/OperationQueue.h"
#include "fcsearch/FileIndex.h"
#include "fcui/ActionIcons.h"
#include "fcui/AttributesDialog.h"
#include "fcui/ConflictDialog.h"
#include "fcui/ContextMenuItems.h"
#include "fcui/CreateShortcutDialog.h"
#include "fcui/DialogTabBarController.h"
#include "fcui/DialogTabBarOverlay.h"
#include "fcui/FindDialog.h"
#include "fcui/FindPanel.h"
#include "fcui/DiskAnalyzerDialog.h"
#include "fcui/DiskToolsDialog.h"
#include "fcui/FolderIntelligenceDialog.h"
#include "fcui/GitHistoryDialog.h"
#include "fcui/SmartWorkspace.h"
#include "fcui/ToolbarDefinitions.h"
#include "fcui/ToolbarEditorDialog.h"
#include "fcui/ToolbarHost.h"
#include "fcui/PerfMonitorDialog.h"
#include "fcui/SyncDialog.h"
#include "fcui/TreeExportDialog.h"
#include "fcui/CompareDialog.h"
#include "fcui/DeveloperToolsDialog.h"
#include "fcui/FileCompareDialog.h"
#include "fcui/ArchiveDialog.h"
#include "fcui/CommandLineBar.h"
#include "fcui/ColumnBrowserWidget.h"
#include "fcui/VirtualFolders.h"
#include "fcui/HashDialog.h"
#include "fcui/IconService.h"
#include "fcui/IconResolver.h"
#include "fcui/ImageConverterDialog.h"
#include "fcui/LanTransferDialog.h"
#include "fcui/LuaScriptEngine.h"
#include "fcui/FileColorsDialog.h"
#include "fcui/Formatting.h"
#include "fpfs/ArchivePath.h"
#include "fcui/NetworkConnectDialog.h"
#include "fpfs/ArchiveProvider.h"
#include "fcui/FileTags.h"
#include "fcui/FileTableModel.h"
#include "fcui/GitStatusService.h"
#include "fcui/MultiRenameDialog.h"
#include "fcui/OperationHistoryDialog.h"
#include "fcui/OperationsPanel.h"
#include "fcui/PanelTabs.h"
#include "fcui/PanelWidget.h"
#include "fcui/ProfileDialog.h"
#include "fcui/QuickAccessPanel.h"
#include "fcui/SettingsDialog.h"
#include "fcui/SystemMonitorBar.h"
#include "fcui/TerminalWidget.h"
#include "fcui/VfsCredentialsDialog.h"
#include "fcui/ThemeManager.h"
#include "fcui/ViewerWindow.h"
#include "fcwin/ClipboardFiles.h"
#include "fcwin/DirectoryChangeWatcher.h"
#include "fcwin/ExplorerIntegration.h"
#include "fcwin/FileDialogNavigator.h"
#include "fcwin/IconLibrary.h"
#include "fcwin/FileLocks.h"
#include "fcwin/JumpList.h"
#include "fcwin/LinkCreator.h"
#include "fcwin/SendToItems.h"
#include "fcwin/VolumeWatcher.h"
#include "fcwin/VfsProvider.h"
#include "fcwin/MasterPasswordStore.h"
#include "fcwin/FileOps.h"
#include "fcwin/ShellActions.h"
#include "fcwin/ShellContextMenu.h"
#include "fcwin/ShellShortcut.h"
#include "fcwin/WinKeyHook.h"

#include <QAction>
#include <QActionGroup>
#include <QBoxLayout>
#include <QStyle>
#include <QApplication>
#include <QPointer>
#include <array>
#include <QClipboard>
#include <QCoreApplication>
#include <QDebug>
#include <QDesktopServices>
#include <QCloseEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QDockWidget>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QEventLoop>
#include <QFutureWatcher>
#include <QHash>
#include <QSet>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QIcon>
#include <QColorDialog>
#include <QInputDialog>
#include <QPainter>
#include <QPixmap>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QKeyEvent>
#include <QComboBox>
#include <QLineEdit>
#include <QListWidget>
#include <QTextEdit>
#include <QMenu>
#include <QMenuBar>
#include <QContextMenuEvent>
#include <QCursor>
#include <QMessageBox>
#include <QMimeData>
#include <QStorageInfo>
#include <QUrl>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSettings>
#include <QFont>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QResource>
#include <QShortcut>
#include <QWheelEvent>
#include <QScreen>
#include <QSplitter>
#include <QTimer>
#include <QStandardPaths>
#include <QStatusBar>
#include <QSystemTrayIcon>
#include <QTableWidget>
#include <QToolBar>
#include <QToolButton>
#include <QFileIconProvider>
#include <QFrame>
#include <atomic>
#include <memory>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <QFutureWatcher>

#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#undef CreateDirectory

#include <algorithm>
#include <expected>
#include <functional>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace fc {
namespace {

QString toolbarScriptFallbackDirectory()
{
    const QString appData = qEnvironmentVariable("APPDATA");
    if (!appData.isEmpty())
    {
        return QDir(appData).filePath(QStringLiteral("FileCommander/scripts"));
    }
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
        .filePath(QStringLiteral("scripts"));
}

QString resolveToolbarScriptPath(const QString& path)
{
    if (path.trimmed().isEmpty())
    {
        return {};
    }
    QString expandedEnvironment = path.trimmed();
    const QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    static const QRegularExpression environmentVariable(QStringLiteral("%([^%]+)%"));
    QRegularExpressionMatchIterator matches = environmentVariable.globalMatch(expandedEnvironment);
    QList<QRegularExpressionMatch> replacements;
    while (matches.hasNext())
    {
        replacements.append(matches.next());
    }
    for (auto it = replacements.crbegin(); it != replacements.crend(); ++it)
    {
        const QString name = it->captured(1);
        for (const QString& key : environment.keys())
        {
            if (key.compare(name, Qt::CaseInsensitive) == 0)
            {
                expandedEnvironment.replace(it->capturedStart(), it->capturedLength(), environment.value(key));
                break;
            }
        }
    }
    if (QFileInfo(expandedEnvironment).isAbsolute())
    {
        return IconResolver::resolvePath(expandedEnvironment, {});
    }

    const QStringList bases{Settings::dataDirectory(),
                            QFileInfo(ToolbarDefinitions::filePath()).absolutePath(),
                            toolbarScriptFallbackDirectory()};
    QString firstCandidate;
    for (const QString& base : bases)
    {
        const QString candidate = IconResolver::resolvePath(path, base);
        if (firstCandidate.isEmpty())
        {
            firstCandidate = candidate;
        }
        if (QFileInfo::exists(candidate))
        {
            return candidate;
        }
    }
    return firstCandidate;
}

QString resolvedWorkingDirectory(const QString& rawDirectory, const placeholders::Context& snapshot,
                                 const QString& fallback)
{
    if (rawDirectory.trimmed().isEmpty())
    {
        return fallback;
    }
    const QString expanded = placeholders::expand(rawDirectory, snapshot).text.trimmed();
    if (expanded.isEmpty())
    {
        return fallback;
    }
    return IconResolver::resolvePath(expanded, snapshot.activeDirectory);
}

void closeLuaProgress(QList<std::function<void()>>& closers)
{
    const auto pending = std::exchange(closers, {});
    for (const auto& close : pending)
    {
        if (close)
        {
            close();
        }
    }
}

QPointer<SettingsDialog> settingsDialog;

struct IconSnapshot
{
    QPointer<PanelWidget> panel;
    std::optional<int> original;
    int lastApplied;
};

// The dialog connections own the snapshots. Tabs opened during preview inherit
// the global size until a user changes their size independently.
std::weak_ptr<QList<IconSnapshot>> activeIconSnapshots;

// An automatic Gallery/Thumbnails size and an explicit 48 px both report 48.
int panelIconOverride(PanelWidget* panel)
{
    return panel->iconPixelSize() == 48 && panel->property("fcAutomaticIconSize").toBool()
        ? -1 : panel->iconPixelSize();
}

void setPanelIconOverride(PanelWidget* panel, int pixels)
{
    panel->setProperty("fcAutomaticIconSize", pixels < 0);
    if (pixels < 0)
    {
        panel->resetIconPixelSize();
    }
    else
    {
        panel->setIconPixelSize(pixels);
    }
}

QFont interfaceFont(int percent)
{
    QFont font = fcappearance::effectiveFont(QStringLiteral("interface"));
    if (font.pixelSize() > 0)
    {
        font.setPixelSize(std::max(1, qRound(font.pixelSize() * percent / 100.0)));
    }
    else if (font.pointSizeF() > 0)
    {
        font.setPointSizeF(std::max(6.0, font.pointSizeF() * percent / 100.0));
    }
    return font;
}

ConflictPolicy defaultConflictPolicyFromSettings()
{
    const QString value =
        Settings::instance().value(QStringLiteral("operations/defaultConflictPolicy"), QStringLiteral("ask")).toString();
    if (value == QLatin1String("overwrite"))
    {
        return ConflictPolicy::Overwrite;
    }
    if (value == QLatin1String("skip"))
    {
        return ConflictPolicy::Skip;
    }
    if (value == QLatin1String("rename"))
    {
        return ConflictPolicy::AutoRename;
    }
    if (value == QLatin1String("newer"))
    {
        return ConflictPolicy::Newer;
    }
    if (value == QLatin1String("older"))
    {
        return ConflictPolicy::Older;
    }
    return ConflictPolicy::Ask;
}

// Best-effort total size for the conflict dialog's free-space hint. The
// engine re-checks authoritatively before starting; here we stop after a
// bounded number of entries so a huge tree cannot freeze the UI. Runs on a
// background thread (see prepareCopyOrMoveConflicts) and gives up as soon as
// the dialog is closed.
std::uint64_t estimateTransferBytes(const QStringList& sources, const std::atomic_bool* cancelled)
{
    std::uint64_t total = 0;
    qsizetype visited = 0;
    constexpr qsizetype maxVisited = 200000;
    const auto isCancelled = [cancelled] {
        return cancelled != nullptr && cancelled->load(std::memory_order_relaxed);
    };
    for (const QString& source : sources)
    {
        if (isCancelled())
        {
            return total;
        }
        const QFileInfo info(source);
        if (info.isFile())
        {
            total += static_cast<std::uint64_t>(std::max<qint64>(info.size(), 0));
            continue;
        }
        if (!info.isDir())
        {
            continue;
        }
        QDirIterator iterator(source, QDirIterator::Subdirectories);
        while (iterator.hasNext() && visited < maxVisited)
        {
            if ((visited & 0x3ff) == 0 && isCancelled())
            {
                return total;
            }
            iterator.next();
            ++visited;
            const QFileInfo entry = iterator.fileInfo();
            if (entry.isFile())
            {
                total += static_cast<std::uint64_t>(std::max<qint64>(entry.size(), 0));
            }
        }
        if (visited >= maxVisited)
        {
            break;
        }
    }
    return total;
}

// Mirrors ConflictDialog's size formatting for its free-space hint.
QString formatByteSize(std::uint64_t bytes)
{
    constexpr const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit + 1 < 5)
    {
        value /= 1024.0;
        ++unit;
    }
    return QStringLiteral("%1 %2").arg(QString::number(value, 'f', 1), QLatin1String(units[unit]));
}

// ConflictDialog owns its free-space hint label privately and is outside this
// change's scope. It is the only QLabel placed directly in the dialog's main
// layout, so locate it structurally (its text is empty when free space is
// unknown, which rules out matching on text).
QLabel* conflictSpaceLabel(ConflictDialog& dialog)
{
    auto* layout = qobject_cast<QVBoxLayout*>(dialog.layout());
    if (layout == nullptr)
    {
        return nullptr;
    }
    for (int index = 0; index < layout->count(); ++index)
    {
        if (auto* label = qobject_cast<QLabel*>(layout->itemAt(index)->widget()))
        {
            return label;
        }
    }
    return nullptr;
}

// Sane windowed size/position for when there is no usable saved geometry
// (first run, monitor disconnected, or a saved wide-short "strip"): three
// quarters of the available screen area, centered - a normal-aspect window
// like Total Commander's, never a strip and never larger than the screen.
QRect defaultWindowRect(const QRect& available)
{
    const int maxWidth = std::max(available.width() - 8, 1);
    const int maxHeight = std::max(available.height() - 8, 1);
    const int width = std::clamp(available.width() * 3 / 4, std::min(640, maxWidth), maxWidth);
    const int height = std::clamp(available.height() * 3 / 4, std::min(480, maxHeight), maxHeight);
    const QPoint topLeft = available.center() - QPoint(width / 2, height / 2);
    return {topLeft, QSize(width, height)};
}

// Text-like extensions opened in the editor by F4 when no editor command
// is configured; everything else goes to the system default application.
bool isTextLikeFile(const QString& path)
{
    static const QSet<QString> extensions = {
        QStringLiteral("txt"),   QStringLiteral("log"),  QStringLiteral("md"),   QStringLiteral("rst"),
        QStringLiteral("ini"),   QStringLiteral("cfg"),  QStringLiteral("conf"), QStringLiteral("json"),
        QStringLiteral("xml"),   QStringLiteral("html"), QStringLiteral("htm"),  QStringLiteral("css"),
        QStringLiteral("js"),    QStringLiteral("ts"),   QStringLiteral("py"),   QStringLiteral("rb"),
        QStringLiteral("pl"),    QStringLiteral("java"), QStringLiteral("c"),    QStringLiteral("h"),
        QStringLiteral("cpp"),   QStringLiteral("hpp"),  QStringLiteral("cs"),   QStringLiteral("go"),
        QStringLiteral("rs"),    QStringLiteral("sh"),   QStringLiteral("ps1"),  QStringLiteral("bat"),
        QStringLiteral("cmd"),   QStringLiteral("sql"),  QStringLiteral("csv"),  QStringLiteral("tsv"),
        QStringLiteral("yaml"),  QStringLiteral("yml"),  QStringLiteral("toml"), QStringLiteral("php"),
        QStringLiteral("lua"),   QStringLiteral("vim"),  QStringLiteral("asm"),  QStringLiteral("s"),
    };
    return extensions.contains(QFileInfo(path).suffix().toLower());
}

QLineEdit* focusedLineEdit()
{
    return qobject_cast<QLineEdit*>(QApplication::focusWidget());
}

// Menu/action caption without mnemonics ("&&" becomes a literal '&').
QString paletteDisplayText(const QString& raw)
{
    QString text = raw;
    text.replace(QStringLiteral("&&"), QChar(u'\x01'));
    text.remove(u'&');
    text.replace(QChar(u'\x01'), u'&');
    return text.trimmed();
}

// All key sequences bound to the action, joined with ", ".
QString actionShortcutsText(const QAction* action)
{
    if (action == nullptr)
    {
        return {};
    }
    QStringList parts;
    for (const QKeySequence& sequence : action->shortcuts())
    {
        const QString text = sequence.toString(QKeySequence::NativeText);
        if (!text.isEmpty() && !parts.contains(text))
        {
            parts.append(text);
        }
    }
    return parts.join(QStringLiteral(", "));
}

// Compares two panel locations: local paths are cleaned and case-folded
// (Windows); scheme paths (archive://, VFS, virtual folders) are compared
// verbatim because QDir::cleanPath would collapse their scheme.
bool sameLocation(const QString& left, const QString& right)
{
    QString a = left.trimmed();
    QString b = right.trimmed();
    if (a.isEmpty() || b.isEmpty())
    {
        return false;
    }
    const auto isSchemePath = [](const QString& path) {
        return path.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive) || win::isVfsPath(path)
               || isVirtualFolderPath(path);
    };
    if (isSchemePath(a) || isSchemePath(b))
    {
        while (a.size() > 1 && a.endsWith(u'/'))
        {
            a.chop(1);
        }
        while (b.size() > 1 && b.endsWith(u'/'))
        {
            b.chop(1);
        }
        return a.compare(b, Qt::CaseInsensitive) == 0;
    }
    a = QDir::cleanPath(QDir::fromNativeSeparators(a));
    b = QDir::cleanPath(QDir::fromNativeSeparators(b));
    return a.compare(b, Qt::CaseInsensitive) == 0;
}

} // namespace

MainWindow::MainWindow(bool primary, QWidget* parent)
    : QMainWindow(parent)
    , m_primary(primary)
{
    // Explicit per-window icon: the taskbar button takes its icon from the
    // window itself (WM_SETICON), and the QApplication icon alone is not
    // transferred to the HWND (the shared Qt window class keeps the
    // default icon), leaving the taskbar with the generic icon.
    // Q_INIT_RESOURCE keeps the fcui rcc object linked in from the static
    // library (nothing else references its symbols).
    Q_INIT_RESOURCE(resources);
    setWindowIcon(QIcon(QStringLiteral(":/resources/file_commander.png")));
    // Layout option ported from Total Commander ([Layout] StatusBar).
    const auto applyStatusBarVisibility = [this] {
        statusBar()->setVisible(
            Settings::instance().value(QStringLiteral("layout/statusBar"), true).toBool());
    };
    applyStatusBarVisibility();
    statusBar()->setProperty("fcAppearanceId", QStringLiteral("main.statusBar"));
    connect(&Settings::instance(), &Settings::changed, this, [applyStatusBarVisibility](const QString& key) {
        if (key == QStringLiteral("layout/statusBar"))
        {
            applyStatusBarVisibility();
        }
    });
    // Permanent status-bar widgets: temporary showMessage() text occupies the
    // area to their left, so the item count stays visible during messages.
    m_itemCountLabel = new QLabel(statusBar());
    m_itemCountLabel->setObjectName(QStringLiteral("fcItemCountLabel"));
    m_itemCountLabel->setAccessibleName(tr("Item count"));
    m_itemCountLabel->setToolTip(tr("Items in the active panel"));
    m_itemCountLabel->setText(fc::formatCount(0, tr("item"), tr("items")));
    statusBar()->addPermanentWidget(m_itemCountLabel);

    m_operationStatusButton = new QToolButton(statusBar());
    m_operationStatusButton->setObjectName(QStringLiteral("fcOperationStatus"));
    m_operationStatusButton->setAutoRaise(true);
    m_operationStatusButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_operationStatusButton->setAccessibleName(tr("Operation status"));
    m_operationStatusButton->setToolTip(tr("Show Operations (Alt+Shift+O)"));
    statusBar()->addPermanentWidget(m_operationStatusButton);
    m_operationStatusButton->setVisible(false);
    connect(m_operationStatusButton, &QToolButton::clicked, this, [this] {
        if (m_operationsDock != nullptr)
        {
            m_operationsDock->show();
            m_operationsDock->raise();
        }
        m_failedOperationNotices = 0;
        m_lastFailedOperationTitle.clear();
        updateOperationStatus();
    });
    {
        // Remember the icon size already in effect: applySettings() must
        // only push it when it actually changed, otherwise it marks every
        // panel as "user set" and replaces natural Thumbnails/Gallery sizes.
        const QVariant initialIconSize = Settings::instance().value(QStringLiteral("view/iconSizePx"));
        m_lastAppliedIconSize = initialIconSize.isValid() ? std::clamp(initialIconSize.toInt(), 16, 256) : -1;
    }
    m_icons = new IconService(this);
    m_queue = new OperationQueue(this);
    // The snapshot is written in the background; a failure must not stay
    // silent (the queue also logs it and emits the signal).
    connect(m_queue, &OperationQueue::queueSnapshotSaveFailed, this, [this](const QString& error) {
        statusBar()->showMessage(tr("Could not save the operation queue: %1").arg(error), 8000);
    });
    // Global live index: one long-lived index + one tree watcher, created
    // before any panel exists so early pathChanged/setActivePanel calls
    // during session restore already find them. Only roots that already
    // have an index DB (built in FindDialog) are ever opened/watched.
    m_liveIndex = new FileIndex(this);
    m_liveIndexWatcher = new win::DirectoryChangeWatcher(this);
    connect(m_liveIndexWatcher, &win::DirectoryChangeWatcher::changesDetected, this, [this](const QString&) {
        if (m_liveIndex == nullptr || m_liveIndexRoot.isEmpty())
        {
            return;
        }
        if (!Settings::instance().value(QLatin1String(settingsKey::behaviorIndexFiles), true).toBool())
        {
            stopLiveIndex();
            return;
        }
        if (m_liveIndex->isBusy())
        {
            m_liveIndexDirtyWhileBusy = true; // retry once the running update ends
            return;
        }
        m_liveIndex->updateAsync();
    });
    connect(m_liveIndex, &FileIndex::updateFinished, this, [this](int, bool) { handleLiveIndexFinished(); });
    connect(m_liveIndex, &FileIndex::rebuildFinished, this, [this](int, bool) { handleLiveIndexFinished(); });
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key != QLatin1String(settingsKey::behaviorIndexFiles))
        {
            return;
        }
        if (!Settings::instance().value(QLatin1String(settingsKey::behaviorIndexFiles), true).toBool())
        {
            stopLiveIndex();
            return;
        }
        if (m_activePanel != nullptr)
        {
            updateLiveIndexForPath(m_activePanel->currentPath());
        }
    });
    // Ctrl+wheel zoom over this window's panels/Places (separate dialog
    // windows are excluded by the window() check in eventFilter).
    qApp->installEventFilter(this);
    m_fontZoom = std::clamp(Settings::instance().value(QStringLiteral("view/fontZoom"), 100).toInt(), 50, 250);
    m_zoomSyncState = Settings::instance().value(QStringLiteral("view/synchronizeZoom"), false).toBool();
    setFont(interfaceFont(m_fontZoom));
    setDockOptions(QMainWindow::AnimatedDocks | QMainWindow::AllowNestedDocks | QMainWindow::AllowTabbedDocks |
                   QMainWindow::GroupedDragging);
    // Flat TC-like top: no bright separator line under the toolbars.
    setStyleSheet(QStringLiteral("QToolBar { border: none; }"));
    if (!m_primary)
    {
        m_queue->setQueueSnapshotPath(QString()); // secondary windows do not own the snapshot
    }
    createOperationsDock();
    createTerminalDock();
    createFindDock();
    if (m_primary)
    {
        // After the operations dock exists, so restored operations appear in it.
        const int restored = m_queue->restoreQueueSnapshot();
        if (restored > 0)
        {
            statusBar()->showMessage(
                tr("Restored %n unfinished operation(s) from the previous session (paused)", nullptr, restored),
                6000);
        }
    }

    // Visible toolbars come from toolbars.json via ToolbarHost (created in
    // createActions()). There is deliberately no second built-in toolbar:
    // a hidden QToolBar child would still appear in the window's
    // right-click toolbar menu as a duplicate "Main" entry.

    m_outerSplitter = new QSplitter(Qt::Horizontal, this);
    // The left container owns the left column plus the middle strip at
    // its trailing edge, so the strip is visually part of the left
    // pane (its "+" button sits over the strip column) rather than a
    // separate panel in the outer splitter. fixMiddleSplitter() flips
    // the container direction with the splitter orientation.
    m_leftContainer = new QWidget(m_outerSplitter);
    m_leftContainerLayout = new QBoxLayout(QBoxLayout::LeftToRight, m_leftContainer);
    m_leftContainerLayout->setContentsMargins(0, 0, 0, 0);
    m_leftContainerLayout->setSpacing(0);
    m_leftColumn = new QSplitter(Qt::Vertical, m_leftContainer);
    m_rightColumn = new QSplitter(Qt::Vertical, m_outerSplitter);
    m_middleHost = new QWidget(m_leftContainer);
    // Side-by-side panels (the default) get a vertical strip; ToolbarHost
    // re-syncs this direction when the splitter orientation changes.
    m_middleLayout = new QBoxLayout(QBoxLayout::TopToBottom, m_middleHost);
    m_middleLayout->setContentsMargins(0, 0, 0, 0);
    m_middleLayout->setSpacing(0);
    m_middleHost->setObjectName(QStringLiteral("middleBarHost"));
    m_middleHost->setMinimumWidth(kMiddleBarThickness);
    m_middleHost->setMinimumHeight(kMiddleBarThickness);
    m_middleHost->setStyleSheet(
        QStringLiteral("QWidget#middleBarHost { border-left: 1px solid palette(mid); }"));
    m_middleHost->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_middleHost, &QWidget::customContextMenuRequested, this,
            [this](const QPoint& pos) { showMiddleBarContextMenu(m_middleHost->mapToGlobal(pos)); });
    m_middleHost->setVisible(false);

    m_leftContainerLayout->addWidget(m_leftColumn, 1);
    m_leftContainerLayout->addWidget(m_middleHost);
    m_outerSplitter->addWidget(m_leftContainer);
    m_outerSplitter->addWidget(m_rightColumn);
    m_outerSplitter->setChildrenCollapsible(false);
    m_leftColumn->setChildrenCollapsible(false);
    m_rightColumn->setChildrenCollapsible(false);
    m_outerSplitter->setHandleWidth(6);
    m_leftColumn->setHandleWidth(6);
    m_rightColumn->setHandleWidth(6);
    m_outerSplitter->setSizes({600, 600});

    m_panes[0] = new PanelTabs(m_icons, m_leftColumn);
    m_leftColumn->addWidget(m_panes[0]);
    m_panes[1] = new PanelTabs(m_icons, m_rightColumn);
    m_rightColumn->addWidget(m_panes[1]);
    connectPane(m_panes[0]);
    connectPane(m_panes[1]);

    // Layout option ported from Total Commander ([Layout] TabHeader).
    const auto applyTabHeaderVisibility = [this] {
        const bool visible = Settings::instance().value(QStringLiteral("layout/tabHeader"), true).toBool();
        for (PanelTabs* pane : m_panes)
        {
            if (pane != nullptr)
            {
                pane->setTabHeaderVisible(visible);
            }
        }
        if (m_columnTabs != nullptr)
        {
            m_columnTabs->setTabHeaderVisible(visible);
        }
    };
    applyTabHeaderVisibility();
    connect(&Settings::instance(), &Settings::changed, this, [applyTabHeaderVisibility](const QString& key) {
        if (key == QStringLiteral("layout/tabHeader"))
        {
            applyTabHeaderVisibility();
        }
    });

    // Panel command line under the panes: external commands run in the
    // active panel folder through cmd.exe, `cd <path>` navigates the panel.
    auto* central = new QWidget(this);
    auto* centralLayout = new QVBoxLayout(central);
    centralLayout->setContentsMargins(0, 0, 0, 0);
    centralLayout->setSpacing(0);
    // One continuous separator line under the top toolbars, spanning the
    // whole central width (panes and middle strip alike). The tab bars
    // keep their own top spacing below it, so tabs never touch the line.
    // NOTE: palette(mid) is invisible in the dark theme (== background),
    // so the grey is computed from the live palette instead (see
    // updateTopRuleStyle) and refreshed on palette changes.
    m_topRule = new QWidget(central);
    m_topRule->setObjectName(QStringLiteral("fcTopRule"));
    m_topRule->setFixedHeight(1);
    updateTopRuleStyle();
    centralLayout->addWidget(m_topRule);
    centralLayout->addWidget(m_outerSplitter, 1);
    // Visible command line under the panes (expanded %f/%p/%t on Enter).
    // Created before the backing QLineEdit below so that lookups by the
    // shared "Command line" accessible name find the bar's edit first.
    m_commandLineBar = new CommandLineBar(central);
    m_commandLineBar->setProperty("fcAppearanceId", QStringLiteral("main.commandLine"));
    m_commandLineBar->setVisible(
        Settings::instance().value(QStringLiteral("behavior/showCommandLine"), true).toBool());
    connect(m_commandLineBar, &CommandLineBar::commandEntered, this, [this](const QString& expandedText) {
        // Already expanded by the bar -- do not expand again. Reuse the
        // existing panel command runner (cd/cls navigate or clear, anything
        // else runs detached through cmd.exe in the active panel folder).
        if (m_commandLineEdit == nullptr)
        {
            return;
        }
        m_commandLineEdit->setText(expandedText);
        runPanelCommand();
    });
    connect(m_commandLineBar, &CommandLineBar::textChanged, this,
            [this](const QString&) { updateCommandLineContext(); });
    centralLayout->addWidget(m_commandLineBar);
    updateCommandLineContext();
    m_centralLayout = centralLayout;
    // System monitor strip (CPU/RAM/GPU load). Placement comes from
    // monitor/position (top, bottom or window title); the bar re-reads its
    // monitor/* configuration itself on Settings::changed.
    m_systemMonitorBar = new SystemMonitorBar(central);
    applySystemMonitorPlacement();
    connect(m_systemMonitorBar, &SystemMonitorBar::updated, this, [this] {
        if (Settings::instance()
                .value(QStringLiteral("monitor/position"), QStringLiteral("bottom"))
                .toString()
                .trimmed()
                .toLower()
            == QLatin1String("title"))
        {
            updateWindowTitle();
        }
    });
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key.startsWith(QStringLiteral("monitor/")))
        {
            // The bar reloads its own config first (connected in its
            // constructor), so visibility here sees the updated metrics.
            applySystemMonitorPlacement();
        }
    });
    // Hidden backing store for runPanelCommand()/applySettings() history
    // compat; commands arrive here via commandEntered above.
    m_commandLineEdit = new QLineEdit(central);
    m_commandLineEdit->setPlaceholderText(tr("Command line (runs in the active panel folder; cd <path> navigates)"));
    m_commandLineEdit->setToolTip(tr("Command line (Ctrl+K)"));
    m_commandLineEdit->setAccessibleName(tr("Command line"));
    m_commandLineEdit->setVisible(false);
    connect(m_commandLineEdit, &QLineEdit::returnPressed, this, &MainWindow::runPanelCommand);
    m_commandLineEdit->installEventFilter(this);
    setCentralWidget(central);

    createActions();

    // The between-panels bar is a real "middle" toolbar def (see
    // migrateLegacyMiddleBar): toolbar rebuilds call refreshMiddleBar()
    // with the defs they just built, so no settings-key listener is needed.

    // Removable-drive arrival/removal refreshes drive lists and Places.
    m_volumeWatcher = new win::VolumeWatcher(this);
    m_volumeRefreshTimer = new QTimer(this);
    m_volumeRefreshTimer->setSingleShot(true);
    m_volumeRefreshTimer->setInterval(300);
    connect(m_volumeRefreshTimer, &QTimer::timeout, this, [this] {
        for (PanelTabs* tabs : m_panes)
        {
            if (tabs != nullptr && tabs->currentPanel() != nullptr)
            {
                tabs->currentPanel()->refreshDrives();
            }
        }
        if (m_quickAccess != nullptr)
        {
            m_quickAccess->refreshPlaces();
        }
        refreshAllPanes();
        refreshMiddleBar(ToolbarDefinitions::load()); // re-evaluate middle-bar visibility/size
    });
    connect(m_volumeWatcher, &win::VolumeWatcher::volumesChanged, this, [this] {
        m_volumeRefreshTimer->start();
    });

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

    if (const QScreen* screen = QGuiApplication::primaryScreen(); screen != nullptr)
    {
        const QRect rect = defaultWindowRect(screen->availableGeometry());
        resize(rect.size());
        move(rect.topLeft());
    }
    else
    {
        resize(1200, 800);
    }
    // Shared master-password vault (single process-wide instance, see
    // sharedMasterPasswordStore()): point this window at it and, for
    // the primary window only, unlock it before the session is
    // restored so restored VFS panels can use vault credentials
    // instead of prompting per authority.
    m_masterPasswordStore = &sharedMasterPasswordStore();
    unlockMasterPasswordAtStartup();
    restoreSession();
    // The restored splitter state may predate the middle bar (or carry a
    // stale middle size), and restoreSession() may have changed the
    // splitter orientation after createActions() synced the middle bar.
    // Only re-orient the existing middle bars here: rebuilding toolbars
    // while the restored window is being shown re-enters QtWidgets' layout
    // activation and crashes it (verified release/debug reproduced only in
    // the optimized build when a saved window/state was restored).
    if (m_toolbarHost != nullptr)
    {
        m_toolbarHost->applyMiddleBarOrientation(m_outerSplitter != nullptr
                                                && m_outerSplitter->orientation() == Qt::Vertical);
    }
    fixMiddleSplitter();

    if (m_primary
        && Settings::instance().value(QStringLiteral("behavior/smartWorkspaceRestore"), true).toBool())
    {
        m_smartWorkspaceTimer = new QTimer(this);
        m_smartWorkspaceTimer->setInterval(60'000);
        connect(m_smartWorkspaceTimer, &QTimer::timeout, this, [this] { saveSmartWorkspace(); });
        m_smartWorkspaceTimer->start();
    }
    updateTrayIcon();
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key == QLatin1String(settingsKey::navigationRecent))
        {
            updateJumpListFromSettings();
        }
    });
    updateJumpListFromSettings();
    if (m_primary)
    {
        // Primary-only Windows integration: the Win+E low-level hook and the
        // dialog tab-bar overlay controller, both owned by this window.
        m_winKeyHook = new win::WinKeyHook(this);
        connect(m_winKeyHook, &win::WinKeyHook::winEPressed, this, &MainWindow::onExplorerWinEPressed);
        m_dialogTabBarController = new DialogTabBarController(this);
        connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
            if (key == QLatin1String(settingsKey::explorerIntegration)
                || key == QLatin1String(settingsKey::dialogTabBar))
            {
                applyWindowsIntegrationSettings();
            }
        });
        applyWindowsIntegrationSettings();
        refreshDialogTabBar();
    }
}

void MainWindow::updateOperationStatus()
{
    if (m_operationStatusButton == nullptr || m_queue == nullptr)
    {
        return;
    }
    int activeCount = 0;
    Operation* singleActive = nullptr;
    double processedBytes = 0.0;
    double totalBytes = 0.0;
    for (Operation* operation : m_queue->operations())
    {
        if (operation == nullptr)
        {
            continue;
        }
        const OperationStatus status = operation->status();
        if (status != OperationStatus::Queued && status != OperationStatus::Running
            && status != OperationStatus::Paused)
        {
            continue;
        }
        ++activeCount;
        if (singleActive == nullptr)
        {
            singleActive = operation;
        }
        const std::uint64_t total = operation->totalBytes();
        const std::uint64_t processed = operation->processedBytes();
        totalBytes += static_cast<double>(total);
        processedBytes += static_cast<double>(total > 0 ? std::min(processed, total) : 0);
    }
    if (activeCount > 0)
    {
        if (m_operationStatusErrorStyle)
        {
            m_operationStatusButton->setStyleSheet(QString());
            m_operationStatusErrorStyle = false;
        }
        QString text;
        if (activeCount == 1 && singleActive != nullptr)
        {
            QString title = singleActive->title().trimmed();
            if (title.isEmpty())
            {
                title = tr("Operation");
            }
            const std::uint64_t total = singleActive->totalBytes();
            const std::uint64_t processed = singleActive->processedBytes();
            if (total > 0)
            {
                const int percent =
                    static_cast<int>(std::min<std::uint64_t>(100, processed * 100 / total));
                text = tr("%1… %2%").arg(title).arg(percent);
            }
            else
            {
                text = tr("%1…").arg(title);
            }
        }
        else if (totalBytes > 0.0)
        {
            const int percent = qBound(0, qRound(processedBytes * 100.0 / totalBytes), 100);
            text = tr("%1 operations… %2%").arg(activeCount).arg(percent);
        }
        else
        {
            text = tr("%1 operations…").arg(activeCount);
        }
        m_operationStatusButton->setText(text);
        m_operationStatusButton->setVisible(true);
        return;
    }
    if (m_failedOperationNotices > 0)
    {
        QString text;
        if (m_failedOperationNotices == 1 && !m_lastFailedOperationTitle.isEmpty())
        {
            text = tr("%1 failed — show Operations").arg(m_lastFailedOperationTitle);
        }
        else if (m_failedOperationNotices == 1)
        {
            text = tr("1 operation failed — show Operations");
        }
        else
        {
            text = tr("%1 operations failed — show Operations").arg(m_failedOperationNotices);
        }
        m_operationStatusButton->setText(text);
        const QString errorStyle =
            QStringLiteral("color: %1;").arg(fc::errorTextColor().name());
        if (!m_operationStatusErrorStyle || m_operationStatusButton->styleSheet() != errorStyle)
        {
            m_operationStatusButton->setStyleSheet(errorStyle);
            m_operationStatusErrorStyle = true;
        }
        m_operationStatusButton->setVisible(true);
        return;
    }
    if (m_operationStatusErrorStyle)
    {
        m_operationStatusButton->setStyleSheet(QString());
        m_operationStatusErrorStyle = false;
    }
    m_operationStatusButton->setText(QString());
    m_operationStatusButton->setVisible(false);
}

bool MainWindow::isValidActivePanel(PanelWidget* panel) const
{
    if (panel == nullptr || !isAncestorOf(panel))
    {
        return false;
    }
    if (m_columnModeActive)
    {
        return m_columnTabs != nullptr && tabsForPanel(panel) == m_columnTabs;
    }
    // A pane detached by Quick View (parent cleared, hidden) is not a valid
    // navigation target while the viewer replaced it.
    PanelTabs* tabs = tabsForPanel(panel);
    if (m_quickViewActive && tabs != nullptr && m_quickViewHiddenPanes.contains(tabs))
    {
        return false;
    }
    const int paneIndex = paneIndexOf(tabs);
    return paneIndex < 0 || paneIndex < m_paneCount;
}

PanelWidget* MainWindow::fallbackNavigationPanel() const
{
    if (m_columnModeActive && m_columnTabs != nullptr)
    {
        if (PanelWidget* lower = m_columnTabs->currentPanel())
        {
            return lower;
        }
    }
    PanelWidget* fallback = nullptr;
    for (int index = 0; index < static_cast<int>(m_panes.size()); ++index)
    {
        PanelTabs* pane = m_panes[static_cast<std::size_t>(index)];
        if (pane == nullptr)
        {
            continue;
        }
        if (m_quickViewActive && m_quickViewHiddenPanes.contains(pane))
        {
            continue;
        }
        PanelWidget* candidate = pane->currentPanel();
        if (candidate == nullptr)
        {
            continue;
        }
        if (index < m_paneCount && pane->isVisible())
        {
            return candidate;
        }
        if (fallback == nullptr)
        {
            fallback = candidate;
        }
    }
    return fallback;
}

void MainWindow::openPath(const QString& path, bool inOtherPanel, bool pathIsFolder)
{
    if (path.isEmpty())
    {
        return;
    }
    // A file path opens its containing folder with the file selected.
    // Scheme paths (archive://, VFS, virtual folders) are always folders and
    // pathIsFolder lets callers whose path was already resolved as a folder
    // (IPC / shell forwarding) skip the synchronous stat.
    if (!pathIsFolder && !path.contains(QStringLiteral("://")))
    {
        const QFileInfo info(path);
        if (info.exists() && info.isFile())
        {
            openPathSelecting(info.absolutePath(), info.absoluteFilePath(), inOtherPanel);
            return;
        }
    }
    PanelWidget* target = inOtherPanel ? otherPanel() : m_activePanel.data();
    if (!inOtherPanel && !isValidActivePanel(target))
    {
        target = fallbackNavigationPanel();
        if (target != nullptr)
        {
            setActivePanel(target);
        }
    }
    if (target == nullptr)
    {
        target = m_activePanel.data();
    }
    if (target != nullptr)
    {
        target->navigateTo(path);
    }
    else
    {
        // No panel exists yet (very early launch): open a tab instead of
        // dropping the path.
        openPathInNewTab(path, inOtherPanel, {}, true);
    }
}

void MainWindow::openPathSelecting(const QString& folder, const QString& selectPath, bool inOtherPanel)
{
    PanelWidget* target = inOtherPanel ? otherPanel() : m_activePanel.data();
    if (!inOtherPanel && !isValidActivePanel(target))
    {
        // The active panel can still be unset before the first focus event
        // (or detached by Quick View); resolve one so /select and legacy IPC
        // prompts are not lost.
        target = fallbackNavigationPanel();
        if (target != nullptr)
        {
            setActivePanel(target);
        }
    }
    if (target == nullptr)
    {
        target = m_activePanel.data();
    }
    if (target == nullptr)
    {
        target = fallbackNavigationPanel();
    }
    if (target == nullptr)
    {
        openPathInNewTab(folder.isEmpty() && !selectPath.isEmpty() && !selectPath.contains(QStringLiteral("://"))
                             ? QFileInfo(selectPath).absolutePath()
                             : folder,
                         inOtherPanel, selectPath, true);
        return;
    }
    QString targetFolder = folder;
    if (targetFolder.isEmpty() && !selectPath.isEmpty())
    {
        const QFileInfo selectInfo(selectPath);
        if (!selectPath.contains(QStringLiteral("://")))
        {
            targetFolder = selectInfo.absolutePath();
        }
    }
    if (targetFolder.isEmpty())
    {
        return;
    }
    if (!selectPath.isEmpty() && sameLocation(target->currentPath(), targetFolder))
    {
        // Panel already shows the folder: select immediately when loaded,
        // otherwise queue for the in-flight load (queueSelectPath handles both).
        target->queueSelectPath(selectPath);
        target->focusView();
        return;
    }
    target->navigateTo(targetFolder);
    // A locked tab refuses the navigation: do not leave a pending selection
    // behind for a folder that never opened.
    if (!selectPath.isEmpty() && sameLocation(target->currentPath(), targetFolder))
    {
        target->queueSelectPath(selectPath);
        target->focusView();
    }
}

void MainWindow::createOperationsDock()
{
    auto* dock = new QDockWidget(tr("Operations"), this);
    dock->setObjectName(QStringLiteral("operationsDock"));
    dock->setProperty("fcAppearanceId", QStringLiteral("main.operationsDock"));
    auto* operationsPanel = new OperationsPanel(m_queue, dock);
    connect(operationsPanel, &OperationsPanel::undoRequested, this, &MainWindow::undoLastOperation);
    connect(operationsPanel, &OperationsPanel::redoRequested, this, &MainWindow::redoLastOperation);
    dock->setWidget(operationsPanel);
    addDockWidget(Qt::BottomDockWidgetArea, dock);
    // Fresh profiles start with panels filling the window (TC/DC-style);
    // restoreSession()'s restoreState re-shows the dock for users whose
    // saved window state had it open.
    dock->hide();
    m_operationsDock = dock;

    // Status-bar operation feedback lives in its own connections so the
    // coalesced pane-refresh handler below can keep its early return.
    connect(m_queue, &OperationQueue::operationAdded, this, [this](Operation*) {
        m_failedOperationNotices = 0;
        m_lastFailedOperationTitle.clear();
        updateOperationStatus();
    });
    connect(m_queue, &OperationQueue::operationUpdated, this, [this](Operation*) { updateOperationStatus(); });
    connect(m_queue, &OperationQueue::operationFinished, this, [this](Operation* operation) {
        if (operation == nullptr)
        {
            return;
        }
        const QString title = operation->title().trimmed().isEmpty()
                                  ? tr("Operation")
                                  : operation->title().trimmed();
        const QStringList errors = operation->errors();
        if (!errors.isEmpty())
        {
            ++m_failedOperationNotices;
            m_lastFailedOperationTitle = title;
            statusBar()->showMessage(tr("%1 failed: %2").arg(title, errors.first()), 10000);
        }
        else if (operation->status() == OperationStatus::Cancelled)
        {
            statusBar()->showMessage(tr("%1 cancelled").arg(title), 5000);
        }
        else
        {
            statusBar()->showMessage(tr("%1 finished").arg(title), 5000);
        }
        updateOperationStatus();
    });
    connect(m_queue, &OperationQueue::operationsCleared, this, [this] {
        m_failedOperationNotices = 0;
        m_lastFailedOperationTitle.clear();
        updateOperationStatus();
    });

    // A burst of finished operations must not reload the panes once per
    // operation: coalesce them into one deferred refresh. Only the active tab
    // of each visible pane reloads; the other tabs are marked stale and
    // reload when activated, and hidden panes are left alone. The pending
    // flag lives in a dynamic property because MainWindow's header is not
    // part of this change.
    connect(m_queue, &OperationQueue::operationFinished, this, [this](Operation*) {
        if (property("paneRefreshPending").toBool())
        {
            return;
        }
        setProperty("paneRefreshPending", true);
        QTimer::singleShot(200, this, [this] {
            setProperty("paneRefreshPending", false);
            for (PanelTabs* pane : m_panes)
            {
                if (pane == nullptr)
                {
                    continue;
                }
                if (pane->isVisible())
                {
                    pane->refreshActive();
                    pane->markStale();
                }
                else
                {
                    // No reloads for off-screen panes; the tabs (including the
                    // current one) are reloaded when the pane is shown again
                    // (PanelTabs::showEvent) or a tab is activated.
                    pane->markStale(true);
                }
            }
        });
    });

    auto* stagingDock = new QDockWidget(tr("Staging"), this);
    stagingDock->setObjectName(QStringLiteral("stagingDock"));
    auto* stagingWidget = new QWidget(stagingDock);
    m_stagingList = new QListWidget(stagingWidget);
    auto* addButton = new QPushButton(tr("Add Selection"), stagingWidget);
    addButton->setAccessibleName(tr("Add Selection"));
    auto* copyButton = new QPushButton(tr("Copy to Other Panel"), stagingWidget);
    copyButton->setAccessibleName(tr("Copy to Other Panel"));
    auto* moveButton = new QPushButton(tr("Move to Other Panel"), stagingWidget);
    moveButton->setAccessibleName(tr("Move to Other Panel"));
    auto* clearButton = new QPushButton(tr("Clear"), stagingWidget);
    clearButton->setAccessibleName(tr("Clear"));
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
    stagingDock->hide(); // see Operations dock: hidden on fresh profiles
    m_stagingDock = stagingDock;

    auto* quickAccessDock = new QDockWidget(tr("Quick Access"), this);
    quickAccessDock->setObjectName(QStringLiteral("quickAccessDock"));
    m_quickAccessDock = quickAccessDock;
    m_quickAccess = new QuickAccessPanel(m_icons, quickAccessDock);
    auto* quickAccess = m_quickAccess;
    connect(quickAccess, &QuickAccessPanel::pathRequested, this, [this](const QString& path) {
        if (m_activePanel)
        {
            m_activePanel->navigateTo(path);
        }
    });
    connect(quickAccess, &QuickAccessPanel::emptyRecycleBinRequested, this,
            &MainWindow::emptyRecycleBinInteractive);
    quickAccessDock->setWidget(quickAccess);
    addDockWidget(Qt::LeftDockWidgetArea, quickAccessDock);
    quickAccessDock->hide(); // see Operations dock: hidden on fresh profiles
    // While hidden the panel is not fed the active directory (see
    // connectPanel); catch up as soon as the dock is shown again.
    connect(quickAccessDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible && m_quickAccess != nullptr && m_activePanel)
        {
            m_quickAccess->setActiveDirectory(m_activePanel->currentPath());
        }
    });
}

QMenu* MainWindow::buildFileTagsMenu(const QStringList& paths, int dataOffset)
{
    auto* menu = new QMenu(this);
    const QList<TagDefinition> definitions = FileTags::definitions();
    for (int i = 0; i < definitions.size(); ++i)
    {
        const TagDefinition& definition = definitions.at(i);
        QAction* action = menu->addAction(definition.name);
        action->setCheckable(true);
        action->setChecked(FileTags::hasTag(paths, definition.name));
        action->setData(dataOffset + i);
        if (definition.color.isValid())
        {
            QPixmap pixmap(14, 14);
            pixmap.fill(Qt::transparent);
            QPainter painter(&pixmap);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setBrush(definition.color);
            painter.setPen(Qt::NoPen);
            painter.drawEllipse(QRectF(2, 2, 10, 10));
            action->setIcon(QIcon(pixmap));
        }
    }
    menu->addSeparator();
    QAction* newTagAction = menu->addAction(tr("New Tag..."));
    newTagAction->setData(dataOffset + definitions.size());
    return menu;
}

void MainWindow::applyFileTagChoice(int index, const QStringList& paths, PanelWidget* panel)
{
    const QList<TagDefinition> definitions = FileTags::definitions();
    if (index < 0 || index > definitions.size())
    {
        return;
    }
    QString tagName;
    if (index == definitions.size())
    {
        const QString name = QInputDialog::getText(this, tr("New Tag"), tr("Tag name:")).trimmed();
        if (name.isEmpty())
        {
            return;
        }
        const QColor color = QColorDialog::getColor(QColor(QStringLiteral("#8a8f98")), this, tr("Tag Color"));
        if (!color.isValid())
        {
            return;
        }
        tagName = FileTags::addDefinition(name, color).name;
    }
    else
    {
        tagName = definitions.at(index).name;
    }
    FileTags::toggleTag(paths, tagName);
    if (panel != nullptr)
    {
        panel->refresh();
    }
}

void MainWindow::showFileTagsMenu(const QPoint& position, const QStringList& paths, PanelWidget* panel)
{
    QMenu* menu = buildFileTagsMenu(paths, 0);
    if (QAction* picked = menu->exec(position); picked != nullptr && picked->data().isValid())
    {
        applyFileTagChoice(picked->data().toInt(), paths, panel);
    }
    delete menu;
}

namespace {

QStringList imageNavigationPaths(PanelWidget* panel, const QString& selectedPath, int* indexOut);

// Locates git-bash.exe (PATH, next to git.exe, standard install dirs)
// or returns an empty string when Git for Windows is not installed.
QString findGitBashExecutable()
{
    QString exe = QStandardPaths::findExecutable(QStringLiteral("git-bash.exe"));
    if (!exe.isEmpty())
    {
        return exe;
    }
    const QString gitExe = QStandardPaths::findExecutable(QStringLiteral("git.exe"));
    if (!gitExe.isEmpty())
    {
        // <root>/bin/git.exe or <root>/cmd/git.exe -> <root>/git-bash.exe
        const QString candidate =
            QFileInfo(QFileInfo(gitExe).absolutePath()).absolutePath() + QStringLiteral("/git-bash.exe");
        if (QFileInfo::exists(candidate))
        {
            return candidate;
        }
    }
    const QStringList candidates = {
        QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
            + QStringLiteral("/Programs/Git/git-bash.exe"),
        QStringLiteral("C:/Program Files/Git/git-bash.exe"),
        QStringLiteral("C:/Program Files (x86)/Git/git-bash.exe"),
    };
    for (const QString& candidate : candidates)
    {
        if (QFileInfo::exists(candidate))
        {
            return candidate;
        }
    }
    return {};
}

} // namespace

void MainWindow::connectPanel(PanelWidget* panel)
{
    const bool automatic = !Settings::instance().value(QStringLiteral("view/iconSizePx")).isValid();
    panel->setProperty("fcAutomaticIconSize", automatic);
    if (const auto icons = activeIconSnapshots.lock())
    {
        icons->append(IconSnapshot{panel, std::nullopt, panelIconOverride(panel)});
    }
    panel->refreshAppearance();
    panel->model()->setShowHidden(
        Settings::instance().value(QLatin1String(settingsKey::behaviorShowHidden), false).toBool());
    panel->model()->setCutPaths(m_clipboardIsMove ? m_clipboardPaths : QStringList{});
    // Git mutating operations run by this panel's GitStatusService
    // (fetch/pull/push/checkout): surface the result in the status bar and
    // refresh the badges/folder on success. The service already drops its
    // cached scan on success, so the refresh also rescans via the model.
    if (GitStatusService* git = panel->gitStatusService(); git != nullptr)
    {
        connect(git, &GitStatusService::operationFinished, this,
                [this, panel](GitStatusService::GitOperation operation, const QString& directory, bool success,
                              const QString& message) {
                    QString operationName;
                    switch (operation)
                    {
                    case GitStatusService::GitOperation::Fetch:
                        operationName = tr("Fetch");
                        break;
                    case GitStatusService::GitOperation::Pull:
                        operationName = tr("Pull");
                        break;
                    case GitStatusService::GitOperation::Push:
                        operationName = tr("Push");
                        break;
                    case GitStatusService::GitOperation::Checkout:
                        operationName = tr("Checkout");
                        break;
                    }
                    const QString detail = message.trimmed();
                    statusBar()->showMessage(
                        detail.isEmpty()
                            ? (success ? tr("Git %1 finished").arg(operationName)
                                       : tr("Git %1 failed").arg(operationName))
                            : (success ? tr("Git %1 finished: %2").arg(operationName, detail)
                                       : tr("Git %1 failed: %2").arg(operationName, detail)),
                        8000);
                    if (success)
                    {
                        if (panel->currentPath() == directory)
                        {
                            panel->refresh();
                        }
                        else
                        {
                            refreshAllPanes();
                        }
                    }
                });
    }
    connect(panel, &PanelWidget::pathChanged, this, [this, panel](const QString& path, int count) {
        m_panelItemCounts.insert(panel, count);
        updateCommandLineContext();
        if (m_columnModeActive && !m_columnModeSyncing && m_columnTabs != nullptr
            && m_columnTabs->currentPanel() == panel && m_columnBrowser != nullptr)
        {
            // Navigation inside the lower column-mode pane drives the
            // column browser (single clicks in the browser drive the pane
            // through the guard, so this never loops).
            m_columnModeSyncing = true;
            m_columnBrowser->setCurrentPath(path);
            m_columnModeSyncing = false;
        }
        if (m_columnModeActive && m_columnTabs != nullptr && m_columnTabs->currentPanel() == panel)
        {
            // A new folder starts without a row selected: drop the preview of
            // the old folder's file until currentFileChanged fires again.
            updateColumnPreview(panel, panel->currentItemPath());
        }
        if (panel == m_activePanel)
        {
            updateItemCountLabel();
            updateWindowTitle();
            syncTerminalToPanel(panel);
            updateLiveIndexForPath(path);
            if (m_findPanel != nullptr)
            {
                m_findPanel->setActivePanelPath(path);
            }
            // The panel only tracks the path while it is on screen; a hidden
            // dock catches up when shown (see the visibilityChanged hook).
            if (m_quickAccess != nullptr && m_quickAccess->isVisible())
            {
                m_quickAccess->setActiveDirectory(panel->currentPath());
            }
        }
    });
    // Live name filter edits originating inside the panel (navigation
    // clearing the filter, failed-navigation rollback) keep the Find panel's
    // Name field in sync.
    connect(panel, &PanelWidget::nameFilterChanged, this, [this, panel](const QString&) {
        if (panel == m_activePanel && m_findPanel != nullptr && m_findDock != nullptr
            && m_findDock->isVisible() && !m_findPanelClearing)
        {
            m_findPanel->syncNameFilter(panel->nameFilter());
        }
    });
    connect(panel, &PanelWidget::navigationStarted, this, [this, panel](const QString& path) {
        if (panel == m_activePanel && m_quickAccess != nullptr && m_quickAccess->isVisible())
        {
            m_quickAccess->setActiveDirectory(path);
        }
    });
    // Ctrl+Q quick view follows the cursor in the active panel.
    connect(panel, &PanelWidget::currentFileChanged, this, [this, panel](const QString& path) {
        if (panel == m_activePanel)
        {
            updateCommandLineContext();
        }
        if (m_columnModeActive && panel == m_activePanel && m_columnTabs != nullptr
            && m_columnTabs->currentPanel() == panel)
        {
            updateColumnPreview(panel, path);
        }
        if (panel != m_activePanel || m_quickView == nullptr)
        {
            return;
        }
        int navIndex = -1;
        m_quickView->setNavigationContext(imageNavigationPaths(panel, path, &navIndex), navIndex);
        m_quickView->setPath(path);
    });
    // In-panel navigation gestures on a locked tab: ask once, unlock and
    // retry the same navigation a single time. PanelTabs::navigateTo has
    // its own callback (see connectPane); after unlocking here the retry
    // cannot re-emit this signal.
    connect(panel, &PanelWidget::lockedNavigationRefused, this,
            [this, panel](const QString& requestedPath) {
                PanelTabs* tabs = tabsForPanel(panel);
                if (tabs == nullptr)
                {
                    return;
                }
                const int index = tabs->panels().indexOf(panel);
                if (index < 0 || !tabs->isTabLocked(index))
                {
                    return;
                }
                const QString shownPath =
                    requestedPath.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive)
                        ? requestedPath
                        : QDir::toNativeSeparators(requestedPath);
                if (QMessageBox::question(this, tr("Locked Tab"),
                                          tr("This tab is locked. Unlock it and go to %1?").arg(shownPath),
                                          QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
                    != QMessageBox::Yes)
                {
                    return;
                }
                tabs->setTabLocked(index, false);
                panel->navigateTo(requestedPath);
            });
    connect(panel, &PanelWidget::switchPanelRequested, this, [this, panel] { switchPanel(panel); });
    connect(panel, &PanelWidget::switchPanelBackRequested, this, [this] { cyclePanelFocus(-1); });
    connect(panel, &PanelWidget::dropRequested, this, &MainWindow::handleDrop);
    connect(panel, &PanelWidget::dropLinkRequested, this, &MainWindow::handleDropLink);
    connect(panel, &PanelWidget::contextMenuRequested, this,
            [this, panel](const QPoint& globalPosition, const QStringList& clickedPaths,
                          const QString& directoryPath) {
                if (directoryPath.compare(recycleBinPath(), Qt::CaseInsensitive) == 0)
                {
                    QMenu recycleMenu(this);
                    QList<win::RecycledItem> selectedRecycled = panel->selectedRecycledItems();
                    QStringList parsingNames;
                    for (const win::RecycledItem& item : selectedRecycled)
                    {
                        if (!item.parsingName.isEmpty())
                        {
                            parsingNames.append(item.parsingName);
                        }
                    }
                    QAction* restoreAction = recycleMenu.addAction(tr("Restore"));
                    restoreAction->setEnabled(!selectedRecycled.isEmpty());
                    connect(restoreAction, &QAction::triggered, this,
                            [this, parsingNames] { restoreRecycledItemsInteractive(parsingNames); });
                    recycleMenu.addSeparator();
                    QAction* emptyAction = recycleMenu.addAction(tr("Empty Recycle Bin..."));
                    connect(emptyAction, &QAction::triggered, this,
                            &MainWindow::emptyRecycleBinInteractive);
                    recycleMenu.exec(globalPosition);
                    return;
                }
                // Native Explorer menu with the user's own items inserted
                // into the same popup; falls back to a Qt menu with only
                // the custom items where no shell menu exists (archives,
                // virtual folders).
                const QList<ContextMenuCustomItem> matching =
                    matchingContextMenuItems(loadContextMenuCustomItems(), clickedPaths, directoryPath);
                QList<win::ShellContextMenuCustomItem> shellItems;
                shellItems.reserve(matching.size());
                for (const ContextMenuCustomItem& item : matching)
                {
                    shellItems.append(win::ShellContextMenuCustomItem{item.name, item.separatorBefore});
                }
                const bool tagsAvailable =
                    !clickedPaths.isEmpty()
                    && std::all_of(clickedPaths.cbegin(), clickedPaths.cend(), [](const QString& path) {
                           return !win::isVfsPath(path)
                                  && !path.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive);
                       });
                // FileCommander's own creation/terminal entries ride
                // along in the native menu (as reserved-id custom
                // items) so they work even where the shell's own New >
                // submenu verbs do not. They create in directoryPath
                // regardless of what was clicked, which also covers
                // full folders with no empty background area.
                const bool localContextDirectory =
                    !directoryPath.isEmpty() && !win::isVfsPath(directoryPath)
                    && !isVirtualFolderPath(directoryPath)
                    && !directoryPath.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive);
                const int builtinBase = matching.size();
                int builtinCount = 0;
                if (localContextDirectory)
                {
                    shellItems.append(win::ShellContextMenuCustomItem{tr("New Folder"), true});
                    shellItems.append(win::ShellContextMenuCustomItem{tr("New File"), false});
                    shellItems.append(win::ShellContextMenuCustomItem{tr("Open Terminal Here"), false});
                    if (!findGitBashExecutable().isEmpty())
                    {
                        shellItems.append(win::ShellContextMenuCustomItem{tr("Open Git Bash Here"), false});
                    }
                    builtinCount = static_cast<int>(shellItems.size()) - builtinBase;
                }
                const int tagsPseudoIndex = tagsAvailable ? matching.size() + builtinCount : -1;
                if (tagsAvailable)
                {
                    shellItems.append(win::ShellContextMenuCustomItem{tr("Tags..."), true});
                }
                const bool insertAtTop =
                    Settings::instance().value(QStringLiteral("contextMenu/customPosition"),
                                               QStringLiteral("top"))
                        .toString()
                    != QStringLiteral("bottom");
                const win::ShellContextMenuOutcome outcome = win::showShellContextMenuWithCustomItems(
                    reinterpret_cast<void*>(winId()), globalPosition, clickedPaths, directoryPath, shellItems,
                    insertAtTop);

                int chosen = outcome.customIndex;
                if (!outcome.menuShown)
                {
                    // No shell menu (archive/virtual paths): fall back to
                    // FileCommander's own actions plus the custom items.
                    // Builtin actions fire during exec() and act on the
                    // active panel, so activate the clicked panel first.
                    if (panel != m_activePanel)
                    {
                        setActivePanel(panel);
                    }
                    // Creation/terminal actions bind to the clicked
                    // folder (or clicked file's parent), not the panel
                    // root -- relevant in tree-list and Flat views.
                    const QString fallbackTargetDirectory =
                        clickedPaths.isEmpty()
                            ? directoryPath
                            : (QFileInfo(clickedPaths.first()).isDir()
                                   ? clickedPaths.first()
                                   : QFileInfo(clickedPaths.first()).absolutePath());
                    const bool localTargetDirectory =
                        !fallbackTargetDirectory.isEmpty() && !win::isVfsPath(fallbackTargetDirectory)
                        && !isVirtualFolderPath(fallbackTargetDirectory)
                        && !fallbackTargetDirectory.startsWith(QStringLiteral("archive://"),
                                                               Qt::CaseInsensitive);
                    QMenu fallbackMenu(this);
                    const bool archiveContext =
                        directoryPath.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive)
                        && parseArchivePath(directoryPath).isArchive;
                    const auto addBuiltin = [&fallbackMenu, this](const char* id) {
                        QAction* action = m_toolbarActions.value(QString::fromLatin1(id));
                        if (action == nullptr)
                        {
                            action = m_hotkeyActions.value(QString::fromLatin1(id));
                        }
                        if (action != nullptr)
                        {
                            fallbackMenu.addAction(action);
                        }
                    };
                    const auto addCreationActions = [&fallbackMenu, this, &fallbackTargetDirectory]() {
                        auto* newFolder = fallbackMenu.addAction(tr("New Folder"));
                        connect(newFolder, &QAction::triggered, this,
                                [this, fallbackTargetDirectory] { createFolderIn(fallbackTargetDirectory); });
                        auto* newFile = fallbackMenu.addAction(tr("New File"));
                        connect(newFile, &QAction::triggered, this, [this, fallbackTargetDirectory] {
                            createFileIn(fallbackTargetDirectory);
                        });
                        auto* terminal = fallbackMenu.addAction(tr("Open Terminal Here"));
                        connect(terminal, &QAction::triggered, this,
                                [this, fallbackTargetDirectory] { openTerminalIn(fallbackTargetDirectory); });
                        if (!findGitBashExecutable().isEmpty())
                        {
                            auto* gitBash = fallbackMenu.addAction(tr("Open Git Bash Here"));
                            connect(gitBash, &QAction::triggered, this,
                                    [this, fallbackTargetDirectory] { openGitBashIn(fallbackTargetDirectory); });
                        }
                    };
                    if (clickedPaths.isEmpty())
                    {
                        addBuiltin("pastefiles");
                        if (archiveContext)
                        {
                            addBuiltin("addFilesToArchive");
                        }
                        if (localTargetDirectory)
                        {
                            addCreationActions();
                        }
                    }
                    else
                    {
                        addBuiltin("view");
                        fallbackMenu.addSeparator();
                        addBuiltin("copy");
                        addBuiltin("move");
                        addBuiltin("duplicate");
                        fallbackMenu.addSeparator();
                        addBuiltin("copyfiles");
                        addBuiltin("cutfiles");
                        addBuiltin("pastefiles");
                        if (archiveContext)
                        {
                            addBuiltin("addFilesToArchive");
                            addBuiltin("renameInArchive");
                            addBuiltin("replaceInArchive");
                            fallbackMenu.addSeparator();
                            addBuiltin("deleteFromArchive");
                        }
                        else
                        {
                            addBuiltin("rename");
                            addBuiltin("replaceInArchive");
                            fallbackMenu.addSeparator();
                            addBuiltin("delete");
                        }
                        addBuiltin("attributes");
                        addBuiltin("runas");
                        addBuiltin("shortcut");
                        if (localTargetDirectory)
                        {
                            fallbackMenu.addSeparator();
                            addCreationActions();
                        }
                    }
                    QMenu* tagsMenu = nullptr;
                    const int tagCount = FileTags::definitions().size() + 1; // incl. "New Tag..."
                    if (tagsAvailable)
                    {
                        // Negative data namespace (custom items use >= 0):
                        // tag actions encode -tagCount + i, decoded below.
                        tagsMenu = buildFileTagsMenu(clickedPaths, -tagCount);
                        tagsMenu->setTitle(tr("Tags"));
                        fallbackMenu.addMenu(tagsMenu);
                    }
                    if (!matching.isEmpty() && !fallbackMenu.isEmpty())
                    {
                        fallbackMenu.addSeparator();
                    }
                    for (int i = 0; i < matching.size(); ++i)
                    {
                        const ContextMenuCustomItem& item = matching.at(i);
                        if (item.separatorBefore)
                        {
                            fallbackMenu.addSeparator();
                        }
                        QAction* action = fallbackMenu.addAction(item.name);
                        action->setData(i);
                        if (!item.iconPath.isEmpty())
                        {
                            const QIcon icon = win::loadLibraryIcon(item.iconPath, item.iconIndex, 16);
                            if (!icon.isNull())
                            {
                                action->setIcon(icon);
                            }
                        }
                    }
                    QAction* picked = fallbackMenu.exec(globalPosition);
                    int pickedTagIndex = -1;
                    if (picked != nullptr && picked->data().isValid())
                    {
                        const int pickedData = picked->data().toInt();
                        if (pickedData < 0)
                        {
                            pickedTagIndex = pickedData + tagCount;
                        }
                        else
                        {
                            chosen = pickedData;
                        }
                    }
                    delete tagsMenu;
                    if (pickedTagIndex >= 0)
                    {
                        applyFileTagChoice(pickedTagIndex, clickedPaths, panel);
                    }
                }

                // Creation/terminal actions target the clicked folder
                // (or the clicked file's parent), not necessarily the
                // panel root — relevant in tree-list and Flat views.
                const QString targetDirectory =
                    clickedPaths.isEmpty()
                        ? directoryPath
                        : (QFileInfo(clickedPaths.first()).isDir()
                               ? clickedPaths.first()
                               : QFileInfo(clickedPaths.first()).absolutePath());

                if (outcome.createFolderRequested)
                {
                    if (panel != m_activePanel)
                    {
                        setActivePanel(panel);
                    }
                    createFolderIn(targetDirectory);
                }
                else if (!outcome.shellVerb.isEmpty())
                {
                    // Shell verbs FileCommander performs itself (see
                    // ShellContextMenu): run the equivalent panel actions.
                    if (panel != m_activePanel)
                    {
                        setActivePanel(panel);
                    }
                    const QString& verb = outcome.shellVerb;
                    if (verb.startsWith(u'.'))
                    {
                        if (verb == QStringLiteral(".lnk"))
                        {
                            createShortcutSelected();
                        }
                        else
                        {
                            createTemplatedFileIn(targetDirectory, verb);
                        }
                    }
                    else if (verb == QStringLiteral("link"))
                    {
                        createShortcutSelected();
                    }
                    else if (verb == QStringLiteral("rename"))
                    {
                        renameSelected();
                    }
                    else if (verb == QStringLiteral("delete"))
                    {
                        deleteSelected(false);
                    }
                    else
                    {
                        const QString actionId = verb == QStringLiteral("cut")      ? QStringLiteral("cutfiles")
                                                 : verb == QStringLiteral("copy")  ? QStringLiteral("copyfiles")
                                                 : verb == QStringLiteral("paste") ? QStringLiteral("pastefiles")
                                                                                   : QString{};
                        if (QAction* action = m_toolbarActions.value(actionId); action != nullptr)
                        {
                            action->trigger();
                        }
                    }
                }
                else if (chosen >= builtinBase && chosen < builtinBase + builtinCount)
                {
                    if (panel != m_activePanel)
                    {
                        setActivePanel(panel);
                    }
                    switch (chosen - builtinBase)
                    {
                    case 0:
                        createFolderIn(targetDirectory);
                        break;
                    case 1:
                        createFileIn(targetDirectory);
                        break;
                    case 2:
                        openTerminalIn(targetDirectory);
                        break;
                    case 3:
                        openGitBashIn(targetDirectory);
                        break;
                    default:
                        break;
                    }
                }
                else if (tagsAvailable && outcome.menuShown && chosen == tagsPseudoIndex)
                {
                    showFileTagsMenu(globalPosition, clickedPaths, panel);
                }
                else if (chosen >= 0 && chosen < matching.size())
                {
                    const placeholders::Context ctx = placeholderContextForPanel(
                        panel, clickedPaths, clickedPaths.isEmpty() ? directoryPath : QString{});
                    runContextMenuCustomItem(matching.at(chosen), ctx, this);
                }
                if (outcome.invokeFailed)
                {
                    statusBar()->showMessage(tr("The shell command could not be completed"), 5000);
                }
                panel->refresh(); // the menu may have renamed, moved or deleted files
            });
    // Keep the dialog tab-bar overlay in sync with completed path changes and
    // tab titles (both are resolved lazily by refreshDialogTabBar()).
    // Deliberately not navigationStarted: it fires before the load, and a
    // failed/rolled-back navigation has no inverse signal, so the overlay
    // would keep a stale path with the old title.
    connect(panel, &PanelWidget::pathChanged, this, &MainWindow::refreshDialogTabBar);
}

void MainWindow::createTerminalDock()
{
    m_terminalDock = new QDockWidget(tr("Terminal"), this);
    m_terminalDock->setObjectName(QStringLiteral("terminalDock"));
    m_terminalDock->setAllowedAreas(Qt::BottomDockWidgetArea | Qt::TopDockWidgetArea);
    m_terminalDock->hide();
    addDockWidget(Qt::BottomDockWidgetArea, m_terminalDock);
}

void MainWindow::toggleTerminalDock()
{
    if (m_terminalDock != nullptr && m_terminalDock->isVisible())
    {
        m_terminalDock->hide();
        return;
    }
    if (m_terminalWidget == nullptr)
    {
        m_terminalWidget = new TerminalWidget(m_terminalDock);
        m_terminalDock->setWidget(m_terminalWidget);
        connect(m_terminalWidget, &TerminalWidget::started, this,
                [this] { statusBar()->showMessage(tr("Terminal started"), 2000); });
        // Tracked-shell-directory sync (display only): the initial
        // directoryChanged after start equals the panel directory the
        // shell was started in, and later typed `cd` lines must not yank
        // the panel away from the user, so only the dock title follows.
        // The panel -> terminal direction is synced from the existing
        // pathChanged/setActivePanel points via changeDirectory().
        connect(m_terminalWidget, &TerminalWidget::directoryChanged, this,
                [this](const QString& directory) {
                    if (m_terminalDock != nullptr && !directory.isEmpty())
                    {
                        m_terminalDock->setWindowTitle(
                            tr("Terminal — %1").arg(QDir::toNativeSeparators(directory)));
                    }
                });
        connect(m_terminalWidget, &TerminalWidget::processExited, this, [this](int exitCode) {
            if (m_terminalDock != nullptr)
            {
                m_terminalDock->setWindowTitle(tr("Terminal (exited %1)").arg(exitCode));
            }
            statusBar()->showMessage(tr("Terminal exited (code %1)").arg(exitCode), 3000);
            if (m_terminalWidget != nullptr)
            {
                m_terminalWidget->deleteLater();
                m_terminalWidget = nullptr;
            }
        });
        const QString directory =
            (m_activePanel != nullptr && !m_activePanel->isArchivePath()) ? m_activePanel->currentPath()
                                                                           : QDir::homePath();
        m_terminalDock->show();
        m_terminalDock->raise();
        if (!m_terminalWidget->startInDirectory(directory))
        {
            statusBar()->showMessage(tr("Could not start terminal"), 3000);
        }
        return;
    }
    m_terminalDock->show();
    m_terminalDock->raise();
}

void MainWindow::syncTerminalToPanel(PanelWidget* panel)
{
    if (panel == nullptr || m_terminalWidget == nullptr || !m_terminalWidget->isRunning())
    {
        return;
    }
    const QString path = panel->currentPath();
    if (path.isEmpty() || panel->isArchivePath() || win::isVfsPath(path) || !QFileInfo(path).isDir())
    {
        return;
    }
    const QString cleaned = QDir::cleanPath(path);
    if (cleaned.compare(QDir::cleanPath(m_terminalWidget->currentDirectory()), Qt::CaseInsensitive) == 0)
    {
        return;
    }
    m_terminalWidget->changeDirectory(cleaned);
}

void MainWindow::changeEvent(QEvent* event)
{
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
    {
        updateTopRuleStyle();
        updateOperationStatus();
        if (m_columnBrowser != nullptr)
        {
            m_columnBrowser->refreshStyle();
        }
    }
}

void MainWindow::updateItemCountLabel()
{
    if (m_itemCountLabel == nullptr)
    {
        return;
    }
    const int count = m_activePanel != nullptr ? m_panelItemCounts.value(m_activePanel.data(), 0) : 0;
    m_itemCountLabel->setText(fc::formatCount(count, tr("item"), tr("items")));
}

void MainWindow::updateTopRuleStyle()
{
    if (m_topRule == nullptr)
    {
        return;
    }
    // Visible mid-grey in both themes: blend WindowText into Base and
    // desaturate (the same separator relationship the tab borders use).
    // palette(mid) cannot be used here: in the dark theme it equals the
    // background, which made the rule invisible.
    const QPalette pal = palette();
    const QColor text = pal.color(QPalette::WindowText);
    const QColor base = pal.color(QPalette::Base);
    const int gray = qGray(QColor((text.red() * 35 + base.red() * 65) / 100,
                                  (text.green() * 35 + base.green() * 65) / 100,
                                  (text.blue() * 35 + base.blue() * 65) / 100)
                            .rgb());
    m_topRule->setStyleSheet(
        QStringLiteral("QWidget#fcTopRule { background: %1; }").arg(QColor(gray, gray, gray).name()));
}

void MainWindow::setActivePanel(PanelWidget* panel)
{
    if (panel == nullptr)
    {
        return;
    }
    // Focus changes are delivered application-wide; ignore panels that do
    // not belong to this window (other windows, floating viewers, or the
    // column-mode pane already scheduled for deletion after leaving).
    if (!isAncestorOf(panel))
    {
        return;
    }
    const bool panelChanged = m_activePanel.data() != panel;
    m_activePanel = panel;
    m_activeTabs = tabsForPanel(panel);
    // Visual active-pane state: tinted header + full-strength selection on
    // the active panel, muted selection elsewhere (PanelWidget/FileItemDelegate).
    for (PanelTabs* tabs : m_panes)
    {
        if (tabs == nullptr)
        {
            continue;
        }
        // Gray tabs in the non-focused panes (TC), blue tabs in the active one.
        tabs->setPaneActive(tabs == m_activeTabs);
        for (PanelWidget* panePanel : tabs->panels())
        {
            panePanel->setPanelActive(panePanel == panel);
        }
    }
    if (m_columnTabs != nullptr)
    {
        m_columnTabs->setPaneActive(m_activeTabs == m_columnTabs);
        for (PanelWidget* panePanel : m_columnTabs->panels())
        {
            panePanel->setPanelActive(panePanel == panel);
        }
    }
    updateWindowTitle();
    updateItemCountLabel();
    if (m_quickAccess != nullptr && panel != nullptr && m_quickAccess->isVisible())
    {
        m_quickAccess->setActiveDirectory(panel->currentPath());
    }
    if (m_findPanel != nullptr)
    {
        m_findPanel->setActivePanelPath(panel->currentPath());
        if (m_findDock != nullptr && m_findDock->isVisible())
        {
            m_findPanel->syncNameFilter(panel->nameFilter());
        }
    }
    if (panelChanged)
    {
        // Follows pane focus: the newly active panel's root becomes the
        // live-index root (no-op for the frequent same-panel focus changes,
        // which would otherwise re-trigger an update on every click).
        updateLiveIndexForPath(panel->currentPath());
        syncTerminalToPanel(panel);
        updateCommandLineContext();
    }
    refreshDialogTabBar();
}

void MainWindow::updateLiveIndexForPath(const QString& path)
{
    if (m_liveIndex == nullptr || m_liveIndexWatcher == nullptr)
    {
        return;
    }
    if (!Settings::instance().value(QLatin1String(settingsKey::behaviorIndexFiles), true).toBool())
    {
        stopLiveIndex();
        return;
    }
    const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(path.trimmed()));
    // Only existing local directories that already have an index DB are
    // maintained live; FindDialog remains the place that builds indexes.
    // The index DB lives under the executable's data directory, so checking
    // it first avoids stat'ing slow network folders on every navigation.
    if (cleaned.isEmpty() || cleaned == QStringLiteral(".") || cleaned.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive)
        || win::isVfsPath(cleaned) || isVirtualFolderPath(cleaned))
    {
        stopLiveIndex();
        return;
    }
    const QString databasePath = FileIndex::databasePathForRoot(cleaned);
    if (databasePath.isEmpty() || !QFileInfo::exists(databasePath) || !QFileInfo(cleaned).isDir())
    {
        stopLiveIndex();
        return;
    }
    if (!m_liveIndexRoot.isEmpty() && cleaned.compare(m_liveIndexRoot, Qt::CaseInsensitive) == 0)
    {
        m_pendingLiveIndexRoot.clear();
        if (!m_liveIndexWatcher->isWatching()
            || m_liveIndexWatcher->watchedPath().compare(m_liveIndexRoot, Qt::CaseInsensitive) != 0)
        {
            if (!m_liveIndexWatcher->startWatching(m_liveIndexRoot))
            {
                stopLiveIndex();
                return;
            }
        }
        if (m_liveIndex->isBusy())
        {
            m_liveIndexDirtyWhileBusy = true;
        }
        else
        {
            m_liveIndex->updateAsync();
        }
        return;
    }
    if (m_liveIndex->isBusy())
    {
        // Never switch roots under a running worker (open() would cancel
        // and wait); handleLiveIndexFinished() applies the switch.
        m_pendingLiveIndexRoot = cleaned;
        return;
    }
    m_pendingLiveIndexRoot.clear();
    m_liveIndexDirtyWhileBusy = false;
    if (!m_liveIndex->open(cleaned))
    {
        stopLiveIndex();
        return;
    }
    m_liveIndexRoot = m_liveIndex->rootPath();
    if (!m_liveIndexWatcher->startWatching(m_liveIndexRoot))
    {
        stopLiveIndex();
        return;
    }
    m_liveIndex->updateAsync();
}

void MainWindow::stopLiveIndex()
{
    if (m_liveIndexWatcher != nullptr)
    {
        m_liveIndexWatcher->stopWatching();
    }
    m_liveIndexRoot.clear();
    m_pendingLiveIndexRoot.clear();
    m_liveIndexDirtyWhileBusy = false;
}

void MainWindow::handleLiveIndexFinished()
{
    if (m_liveIndex == nullptr || m_liveIndexWatcher == nullptr)
    {
        return;
    }
    if (!Settings::instance().value(QLatin1String(settingsKey::behaviorIndexFiles), true).toBool())
    {
        stopLiveIndex();
        return;
    }
    if (!m_pendingLiveIndexRoot.isEmpty())
    {
        const QString pending = m_pendingLiveIndexRoot;
        m_pendingLiveIndexRoot.clear();
        m_liveIndexDirtyWhileBusy = false; // the pending switch supersedes the old root
        updateLiveIndexForPath(pending);
        return;
    }
    if (!m_liveIndexDirtyWhileBusy)
    {
        return;
    }
    m_liveIndexDirtyWhileBusy = false;
    if (m_liveIndexRoot.isEmpty() || m_liveIndex->isBusy())
    {
        return;
    }
    m_liveIndex->updateAsync();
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

void MainWindow::applyDetachedTabState(MainWindow* target, const TabSessionState& state) const
{
    if (target == nullptr)
    {
        return;
    }
    // The secondary window's active pane holds exactly one tab (secondary
    // windows never restore the primary session), and openPath() already
    // navigated it to the detached path -- which is what
    // PanelTabs::applyTabSessionStates matches on (state count + path).
    PanelTabs* targetPane = target->tabsForPanel(target->m_activePanel.data());
    if (targetPane == nullptr)
    {
        targetPane = target->m_panes[0];
    }
    if (targetPane == nullptr || targetPane->tabCount() != 1)
    {
        return;
    }
    if (!state.path.isEmpty() && targetPane->tabPathAt(0) != state.path)
    {
        // Normalized differently by navigation: point the (still unlocked)
        // tab at the detached path so the apply precondition holds.
        if (PanelWidget* panel = targetPane->currentPanel())
        {
            panel->navigateTo(state.path);
        }
    }
    targetPane->applyTabSessionStates({state});
}

void MainWindow::connectPane(PanelTabs* pane)
{
    const int paneIndex = paneIndexOf(pane);
    pane->setProperty("fcAppearanceScope",
                      paneIndex >= 0 ? QStringLiteral("pane.%1").arg(paneIndex)
                                     : QStringLiteral("pane.column"));
    for (PanelWidget* panel : pane->panels())
    {
        panel->refreshAppearance();
    }

    // PanelTabs::navigateTo() consults this before refusing a locked tab;
    // approving unlocks the tab there and navigates. Gestures inside the
    // panel arrive via PanelWidget::lockedNavigationRefused (connectPanel).
    pane->setLockedNavigationCallback(
        [this](int, const QString&, const QString& requestedPath) {
            const QString shownPath =
                requestedPath.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive)
                    ? requestedPath
                    : QDir::toNativeSeparators(requestedPath);
            return QMessageBox::question(this, tr("Locked Tab"),
                                         tr("This tab is locked. Unlock it and go to %1?").arg(shownPath),
                                         QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
                   == QMessageBox::Yes;
        });
    connect(pane, &PanelTabs::currentPanelChanged, this, &MainWindow::setActivePanel);
    // Detach ("tear off" to a new window). PanelTabs::detachTab() emits
    // detachTabRequested(path) and then detachTabRequestedWithState(path,
    // state) back to back, so the two handlers below share one pending
    // slot per pane: the path-only handler creates the secondary window
    // (its original behaviour, kept working on its own), and the
    // WithState handler reuses that just-created window -- instead of
    // opening a second one -- and transfers the tab's full state
    // (path/pin/lock/color/group/prefix/id) onto its single tab. A
    // WithState signal arriving without a preceding path-only one creates
    // its own secondary window the same way.
    struct PendingDetachWindow
    {
        QPointer<MainWindow> window;
        QString path;
    };
    auto pendingDetach = std::make_shared<PendingDetachWindow>();
    connect(pane, &PanelTabs::detachTabRequested, this, [this, pendingDetach](const QString& path) {
        auto* secondary = new MainWindow(false, this);
        secondary->setAttribute(Qt::WA_DeleteOnClose);
        secondary->show();
        secondary->openPath(path);
        pendingDetach->window = secondary;
        pendingDetach->path = path;
    });
    connect(pane, &PanelTabs::detachTabRequestedWithState, this,
            [this, pendingDetach](const QString& path, const TabSessionState& state) {
                MainWindow* secondary = nullptr;
                if (pendingDetach->window != nullptr && pendingDetach->path == path)
                {
                    secondary = pendingDetach->window;
                    pendingDetach->window = nullptr;
                    pendingDetach->path.clear();
                }
                else
                {
                    secondary = new MainWindow(false, this);
                    secondary->setAttribute(Qt::WA_DeleteOnClose);
                    secondary->show();
                    secondary->openPath(path);
                }
                applyDetachedTabState(secondary, state);
            });
    connect(pane, &PanelTabs::panelAdded, this, &MainWindow::connectPanel);
    connect(pane, &PanelTabs::switchPanelRequested, this, &MainWindow::switchPanel);
    // Tab collection/title/active-tab changes refresh the dialog tab bar.
    // currentPanelChanged is already routed through setActivePanel above.
    connect(pane, &PanelTabs::tabsChanged, this, &MainWindow::refreshDialogTabBar);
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
    // Changing the pane layout leaves the OneCommander column mode first so
    // the saved active panel belongs to a visible pane again.
    if (m_columnModeActive)
    {
        leaveColumnMode();
    }
    if (m_quickViewActive)
    {
        closeQuickView();
        if (m_quickViewActive)
        {
            return; // viewer has unsaved changes: keep the current layout
        }
    }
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
    if (m_columnModeAction != nullptr)
    {
        const QSignalBlocker blocker(m_columnModeAction);
        m_columnModeAction->setChecked(false);
    }
    if (m_activePanel == nullptr || m_activeTabs == nullptr || paneIndexOf(m_activeTabs) >= m_paneCount)
    {
        if (PanelWidget* panel = m_panes[0]->currentPanel())
        {
            panel->focusView();
        }
    }
    // The visible pane set changed (m_paneCount was updated after the pane
    // tabs were added/hidden), so re-sync the overlay list.
    refreshDialogTabBar();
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
    if (m_columnTabs != nullptr && m_columnTabs->isVisible())
    {
        m_columnTabs->refreshAll();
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

void MainWindow::cyclePanelFocus(int direction)
{
    if (m_columnModeActive)
    {
        // The column mode has a single working pane: nothing to cycle to.
        if (m_columnTabs != nullptr)
        {
            if (PanelWidget* lower = m_columnTabs->currentPanel())
            {
                lower->focusView();
            }
        }
        return;
    }
    QList<PanelTabs*> visiblePanes;
    for (int index = 0; index < m_paneCount; ++index)
    {
        PanelTabs* pane = m_panes[static_cast<std::size_t>(index)];
        if (pane != nullptr && !pane->isHidden() && pane->currentPanel() != nullptr)
        {
            visiblePanes.append(pane);
        }
    }
    if (visiblePanes.size() < 2)
    {
        return;
    }
    int current = visiblePanes.indexOf(m_activeTabs);
    if (current < 0 && m_activePanel != nullptr)
    {
        current = visiblePanes.indexOf(tabsForPanel(m_activePanel.data()));
    }
    const int next =
        current < 0 ? 0 : static_cast<int>((current + direction) % visiblePanes.size());
    const int target = next < 0 ? next + visiblePanes.size() : next;
    visiblePanes.at(target)->currentPanel()->focusView();
}

void MainWindow::applySystemMonitorPlacement()
{
    if (m_systemMonitorBar == nullptr || m_centralLayout == nullptr)
    {
        return;
    }
    QString position = Settings::instance()
                           .value(QStringLiteral("monitor/position"), QStringLiteral("bottom"))
                           .toString()
                           .trimmed()
                           .toLower();
    if (position != QLatin1String("top") && position != QLatin1String("title"))
    {
        position = QStringLiteral("bottom");
    }
    // Always detach first: switching between top/bottom/title must never
    // leave a stale layout entry behind, and "title" keeps the widget out
    // of the layout entirely (hidden only).
    m_centralLayout->removeWidget(m_systemMonitorBar);
    const bool anyEnabled = m_systemMonitorBar->isMetricEnabled(QStringLiteral("cpu"))
                            || m_systemMonitorBar->isMetricEnabled(QStringLiteral("ram"))
                            || m_systemMonitorBar->isMetricEnabled(QStringLiteral("gpu"));
    bool inLayout = false;
    if (position == QLatin1String("top"))
    {
        m_centralLayout->insertWidget(0, m_systemMonitorBar); // above m_topRule
        inLayout = true;
    }
    else if (position == QLatin1String("bottom"))
    {
        m_centralLayout->addWidget(m_systemMonitorBar); // below m_commandLineBar
        inLayout = true;
    }
    m_systemMonitorBar->setVisible(inLayout && !m_compactMode && anyEnabled);
    updateWindowTitle();
}

void MainWindow::updateWindowTitle()
{
    const QString path = m_activePanel ? m_activePanel->currentPath() : QString();
    const QString nativePath = QDir::toNativeSeparators(path);
    if (m_systemMonitorBar != nullptr)
    {
        const QString position = Settings::instance()
                                     .value(QStringLiteral("monitor/position"), QStringLiteral("bottom"))
                                     .toString()
                                     .trimmed()
                                     .toLower();
        if (position == QLatin1String("title"))
        {
            const QString suffix = m_systemMonitorBar->titleText();
            if (!suffix.isEmpty())
            {
                setWindowTitle(tr("%1 - FileCommander — %2").arg(nativePath, suffix));
                return;
            }
        }
    }
    setWindowTitle(tr("%1 - FileCommander").arg(nativePath));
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
    const QStringList sources = m_activePanel->selectedOrCursorPaths();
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
    if (m_activePanel->isArchivePath())
    {
        if (target->isArchivePath())
        {
            statusBar()->showMessage(tr("Cannot extract from one archive into another"), 2500);
            return;
        }
        const QString targetPath = target->currentPath();
        if (targetPath.isEmpty() || win::isVfsPath(targetPath) || isVirtualFolderPath(targetPath))
        {
            statusBar()->showMessage(tr("Extraction needs a local folder in the other panel"), 2500);
            return;
        }
        extractArchiveEntries(sources, targetPath);
        return;
    }
    enqueueCopyOrMove(sources, target->currentPath(), false);
}

void MainWindow::copyToMultipleTargets()
{
    if (!m_activePanel || !ensureLocalPanel())
    {
        return;
    }
    const QStringList sources = m_activePanel->selectedOrCursorPaths();
    if (sources.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    for (const QString& source : sources)
    {
        if (win::isVfsPath(source))
        {
            statusBar()->showMessage(tr("Copying to multiple targets is available for local folders only"), 2500);
            return;
        }
    }

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Copy to Multiple Targets"));
    dialog.setModal(true);
    auto* hint = new QLabel(tr("Each selected item will be copied to every target folder below."), &dialog);
    hint->setWordWrap(true);
    auto* list = new QListWidget(&dialog);
    if (PanelWidget* target = otherPanel();
        target != nullptr && !target->isArchivePath() && !win::isVfsPath(target->currentPath()))
    {
        list->addItem(QDir::toNativeSeparators(target->currentPath()));
    }
    auto* addButton = new QPushButton(tr("Add..."), &dialog);
    addButton->setAccessibleName(tr("Add target folder"));
    connect(addButton, &QPushButton::clicked, &dialog, [&dialog, list] {
        const QString start = list->count() > 0 ? list->item(list->count() - 1)->text() : QDir::homePath();
        const QString chosen = QFileDialog::getExistingDirectory(&dialog, tr("Choose Target Folder"), start);
        if (!chosen.isEmpty())
        {
            const QString native = QDir::toNativeSeparators(QDir::cleanPath(chosen));
            for (int i = 0; i < list->count(); ++i)
            {
                if (list->item(i)->text().compare(native, Qt::CaseInsensitive) == 0)
                {
                    return;
                }
            }
            list->addItem(native);
        }
    });
    auto* removeButton = new QPushButton(tr("Remove"), &dialog);
    removeButton->setAccessibleName(tr("Remove target folder"));
    connect(removeButton, &QPushButton::clicked, list, [list] { delete list->currentItem(); });
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    for (QAbstractButton* button : buttons->buttons())
    {
        button->setAccessibleName(button->text().remove(u'&'));
    }
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto* buttonRow = new QHBoxLayout();
    buttonRow->addWidget(addButton);
    buttonRow->addWidget(removeButton);
    buttonRow->addStretch(1);
    auto* layout = new QVBoxLayout(&dialog);
    layout->addWidget(hint);
    layout->addWidget(list, 1);
    layout->addLayout(buttonRow);
    layout->addWidget(buttons);
    dialog.resize(520, 360);
    if (dialog.exec() != QDialog::Accepted)
    {
        return;
    }

    QStringList targets;
    for (int i = 0; i < list->count(); ++i)
    {
        const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(list->item(i)->text().trimmed()));
        if (!cleaned.isEmpty() && !targets.contains(cleaned, Qt::CaseInsensitive)
            && !win::isVfsPath(cleaned) && !cleaned.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive))
        {
            targets.append(cleaned);
        }
    }
    if (targets.isEmpty())
    {
        statusBar()->showMessage(tr("Select at least one local target folder"), 2500);
        return;
    }

    OperationRequest request;
    request.type = OperationType::Copy;
    request.sources = sources;
    request.targetDirectory = targets.first();
    if (targets.size() > 1)
    {
        request.targetDirectories = targets;
    }
    if (!prepareCopyOrMoveConflicts(request))
    {
        return; // user cancelled in the conflict dialog
    }
    m_queue->enqueue(std::move(request));
}

void MainWindow::moveSelected()
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList sources = m_activePanel->selectedOrCursorPaths();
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
    if (m_activePanel->isArchivePath())
    {
        // Moving out does not delete the entries from the archive (a
        // partially warned extraction must never silently lose them):
        // extract with Copy (F5), then remove the entries explicitly.
        statusBar()->showMessage(
            tr("Files cannot be moved out of an archive; use Copy (F5) to extract, then Delete from Archive"),
            3500);
        return;
    }
    enqueueCopyOrMove(sources, target->currentPath(), true);
}

namespace {

// Image files of the panel in display order (for viewer folder
// navigation); indexOut receives selectedPath's position, or -1.
QStringList imageNavigationPaths(PanelWidget* panel, const QString& selectedPath, int* indexOut)
{
    QStringList paths;
    int index = -1;
    if (panel != nullptr && panel->model() != nullptr)
    {
        FileTableModel* model = panel->model();
        const QString directory = panel->currentPath();
        for (int row = 0; row < model->rowCount(); ++row)
        {
            const QModelIndex idx = model->index(row, FileTableModel::NameColumn);
            const Entry* entry = model->entryAt(idx);
            if (entry == nullptr || entry->isDirectory())
            {
                continue;
            }
            const QString path = joinPath(directory, model->nameView(idx).toString());
            if (!ViewerWindow::isImagePath(path))
            {
                continue;
            }
            if (path.compare(selectedPath, Qt::CaseInsensitive) == 0)
            {
                index = paths.size();
            }
            paths.append(path);
        }
    }
    if (indexOut != nullptr)
    {
        *indexOut = index;
    }
    return paths;
}

} // namespace

void MainWindow::viewSelected()
{
    // F3 toggles (TC/DC): pressing it while the floating F3 viewer is open
    // closes that viewer instead of opening another one. The viewer's own
    // internal F3 shortcut closes it while the viewer window has focus.
    if (m_viewViewer != nullptr)
    {
        m_viewViewer->close();
        return;
    }
    if (!m_activePanel)
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedOrCursorPaths();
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
    m_viewViewer = viewer;
    connect(viewer, &ViewerWindow::closedByUser, this, [this, viewer] {
        if (m_viewViewer == viewer)
        {
            m_viewViewer = nullptr;
        }
    });
    int navIndex = -1;
    viewer->setNavigationContext(imageNavigationPaths(m_activePanel.data(), paths.first(), &navIndex), navIndex);
    viewer->show();
}

bool MainWindow::launchExternalEditor(const QString& path, const QString& commandTemplate)
{
    const QStringList parts = QProcess::splitCommand(commandTemplate);
    if (parts.isEmpty())
    {
        statusBar()->showMessage(tr("Editor command is empty"), 3000);
        return false;
    }
    const placeholders::Context ctx =
        placeholderContextForPanel(m_activePanel.data(), QStringList{path}, path);
    if (placeholders::containsPerItemVariables(parts))
    {
        placeholders::LaunchOptions options;
        options.parent = this;
        QString error;
        if (placeholders::launch(parts.first(), parts.mid(1), options, ctx, &error))
        {
            return true;
        }
        statusBar()->showMessage(tr("Could not launch editor: %1").arg(error), 5000);
        return false;
    }
    // The template names no file: expand its tokens, then append the path
    // as one raw argument (never re-expanded, so % in file names is safe).
    QStringList tempFiles;
    const auto expandCollect = [&ctx, &tempFiles](const QString& token) {
        auto result = placeholders::expand(token, ctx);
        tempFiles.append(result.tempFiles);
        return result.text;
    };
    const QString program = expandCollect(parts.first());
    QStringList arguments;
    for (int i = 1; i < parts.size(); ++i)
    {
        arguments.append(expandCollect(parts.at(i)));
    }
    arguments.append(path);
    const QString workingDir = m_activePanel != nullptr ? m_activePanel->currentPath() : QString();
    const bool ok = QProcess::startDetached(program, arguments, workingDir);
    for (const QString& tempFile : tempFiles)
    {
        QFile::remove(tempFile);
    }
    if (!ok)
    {
        statusBar()->showMessage(tr("Could not launch editor: %1").arg(program), 5000);
    }
    return ok;
}

void MainWindow::editSelected()
{
    // F4 toggles like F3: with the floating edit viewer open, close it.
    // (An external editor is not ours to close; each F4 press launches it.)
    if (m_editViewer != nullptr)
    {
        m_editViewer->close();
        return;
    }
    if (!m_activePanel)
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedOrCursorPaths();
    if (paths.size() != 1)
    {
        statusBar()->showMessage(tr("Select exactly one item to edit"), 2000);
        return;
    }
    if (QFileInfo(paths.first()).isDir())
    {
        statusBar()->showMessage(tr("Select a file to edit"), 2000);
        return;
    }
    if (m_activePanel->isArchivePath())
    {
        m_activePanel->openArchiveEntry(paths.first());
        return;
    }
    // External editor routing (Settings > Preview > Editor command):
    // an explicitly configured command (empty = built-in viewer) is used
    // for every file. With no configured command, text-like files go to
    // notepad and everything else to the system default application for
    // its extension (images/PDF/media open their associated viewer,
    // not the text editor).
    const QVariant storedCommand =
        Settings::instance().value(QLatin1String(settingsKey::editorCommand));
    if (storedCommand.isValid())
    {
        const QString editorTemplate = storedCommand.toString().trimmed();
        if (!editorTemplate.isEmpty() && launchExternalEditor(paths.first(), editorTemplate))
        {
            return;
        }
    }
    else if (isTextLikeFile(paths.first()))
    {
        if (launchExternalEditor(paths.first(), QStringLiteral("notepad.exe %f")))
        {
            return;
        }
    }
    else if (QDesktopServices::openUrl(QUrl::fromLocalFile(paths.first())))
    {
        return;
    }
    // Built-in editor: the viewer in edit mode (text editable, hex
    // writable, image transforms enabled; F3/quick view stay read-only).
    auto* viewer = new ViewerWindow(paths.first(), this);
    m_editViewer = viewer;
    connect(viewer, &ViewerWindow::closedByUser, this, [this, viewer] {
        if (m_editViewer == viewer)
        {
            m_editViewer = nullptr;
        }
    });
    // F4 inside the edit viewer closes it: the MainWindow WindowShortcut
    // does not fire while the separate viewer window has focus.
    auto* closeOnF4 = new QShortcut(QKeySequence(Qt::Key_F4), viewer);
    closeOnF4->setContext(Qt::WidgetWithChildrenShortcut);
    connect(closeOnF4, &QShortcut::activated, viewer, [viewer] { viewer->close(); });
    viewer->openForEditing();
    viewer->show();
}

void MainWindow::unpackSelectedArchive()
{
    if (!m_activePanel)
    {
        return;
    }
    PanelWidget* target = otherPanel();
    if (target == nullptr || target->isArchivePath())
    {
        statusBar()->showMessage(tr("Unpacking needs a local folder in the other panel"), 2500);
        return;
    }
    const QString targetPath = target->currentPath();
    if (targetPath.isEmpty() || win::isVfsPath(targetPath) || isVirtualFolderPath(targetPath))
    {
        statusBar()->showMessage(tr("Unpacking needs a local folder in the other panel"), 2500);
        return;
    }
    QStringList sources;
    for (const QString& path : m_activePanel->selectedOrCursorPaths())
    {
        if (QFileInfo(path).isFile())
        {
            sources.append(makeArchivePath(path, {}));
        }
    }
    if (sources.isEmpty())
    {
        statusBar()->showMessage(tr("Select an archive file to unpack"), 2500);
        return;
    }
    extractArchiveEntries(sources, targetPath);
}

void MainWindow::openNetworkConnect()
{
    NetworkConnectDialog dialog(this);
    if (dialog.exec() != QDialog::Accepted)
    {
        return;
    }
    const QString authority = dialog.authority();
    const win::VfsCredentials credentials = dialog.credentials();
    win::cacheVfsCredentials(authority, credentials);
    Settings& settings = Settings::instance();
    QStringList connections = settings.value(QStringLiteral("network/connections")).toStringList();
    const QString url = dialog.url();
    if (!connections.contains(url))
    {
        connections.append(url);
        settings.setValue(QStringLiteral("network/connections"), connections);
    }
    if (dialog.remember())
    {
        win::storeCredential(authority, credentials);
    }
    if (m_activePanel != nullptr)
    {
        m_activePanel->navigateTo(url);
    }
}

void MainWindow::toggleViewer()
{
    if (m_columnModeActive)
    {
        toggleColumnPreview();
        return;
    }
    if (m_quickViewActive)
    {
        closeQuickView();
        return;
    }
    if (!m_activePanel)
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedOrCursorPaths();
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
    if (win::isVfsPath(paths.first()))
    {
        m_activePanel->openVfsEntry(paths.first());
        return;
    }
    if (QFileInfo(paths.first()).isDir())
    {
        statusBar()->showMessage(tr("Select a file to view"), 2000);
        return;
    }
    showQuickView(paths.first());
}

// Total Commander-style quick view: the pane(s) opposite the active one are
// replaced by a viewer. With four panes both panes of the opposite column are
// hidden and a single viewer spans that whole column; toggling back restores
// them with their previous sizes.
void MainWindow::showQuickView(const QString& path)
{
    if (m_activeTabs == nullptr)
    {
        return;
    }
    const int activeIndex = paneIndexOf(m_activeTabs);
    if (activeIndex < 0)
    {
        return;
    }
    QSplitter* column = (activeIndex % 2 == 0) ? m_rightColumn : m_leftColumn;
    if (column == nullptr)
    {
        return;
    }
    QList<PanelTabs*> opposite;
    for (int index = 0; index < m_paneCount; ++index)
    {
        PanelTabs* pane = m_panes[static_cast<std::size_t>(index)];
        if (pane != nullptr && (index % 2) != (activeIndex % 2))
        {
            opposite.append(pane);
        }
    }
    if (opposite.isEmpty())
    {
        return;
    }

    m_quickViewColumn = column;
    m_quickViewColumnSizes = column->sizes();
    m_quickViewHiddenPanes = opposite;
    for (PanelTabs* pane : opposite)
    {
        pane->hide();
        pane->setParent(nullptr); // detached from the splitter, kept alive
    }

    auto* viewer = new ViewerWindow(path, column);
    // QMainWindow defaults to a top-level window; clear the window flag so it
    // really embeds into the splitter instead of floating above the panes.
    viewer->setWindowFlags(Qt::Widget);
    // The viewer's own F3/Ctrl+Q shortcuts close it directly; restore the
    // panes afterwards instead of leaving a hidden viewer in the splitter.
    connect(viewer, &ViewerWindow::closedByUser, this, [this] {
        QTimer::singleShot(0, this, [this] {
            if (m_quickViewActive)
            {
                closeQuickView();
            }
        });
    });
    int navigationIndex = -1;
    viewer->setNavigationContext(imageNavigationPaths(m_activePanel.data(), path, &navigationIndex),
                                 navigationIndex);
    column->addWidget(viewer);
    column->setSizes({1});
    viewer->show();
    m_quickView = viewer;
    m_quickViewActive = true;
}

void MainWindow::closeQuickView()
{
    if (!m_quickViewActive)
    {
        return;
    }
    if (m_quickView != nullptr && !m_quickView->close())
    {
        return; // e.g. unsaved edits and the user cancelled
    }
    if (ViewerWindow* viewer = m_quickView.data())
    {
        m_quickView = nullptr;
        viewer->hide();
        viewer->setParent(nullptr);
        viewer->deleteLater();
    }
    restoreQuickViewLayout();
}

void MainWindow::restoreQuickViewLayout()
{
    if (!m_quickViewActive)
    {
        return;
    }
    m_quickViewActive = false;
    if (m_quickViewColumn != nullptr)
    {
        for (PanelTabs* pane : m_quickViewHiddenPanes)
        {
            if (pane != nullptr)
            {
                m_quickViewColumn->addWidget(pane);
                pane->show();
            }
        }
        if (!m_quickViewColumnSizes.isEmpty())
        {
            m_quickViewColumn->setSizes(m_quickViewColumnSizes);
        }
    }
    m_quickViewHiddenPanes.clear();
    m_quickViewColumn = nullptr;
    m_quickViewColumnSizes.clear();
}

void MainWindow::deleteSelected(bool permanent)
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList sources = m_activePanel->selectedOrCursorPaths();
    if (sources.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    if (m_activePanel->isArchivePath())
    {
        // Entries inside an archive are removed by rewriting the archive
        // (no Recycle Bin); permanent/recycle makes no difference here.
        deleteSelectedFromArchive();
        return;
    }
    // Total Commander's UseTrash: when disabled, a normal delete goes
    // straight to permanent deletion (the confirmation below still runs).
    if (!permanent
        && !Settings::instance().value(QStringLiteral("operations/useRecycleBin"), true).toBool())
    {
        permanent = true;
    }
    const bool anyRemote = std::any_of(sources.cbegin(), sources.cend(),
                                       [](const QString& path) { return win::isVfsPath(path); });
    if (!permanent && anyRemote)
    {
        // Remote panels have no Recycle Bin: this "recycle" would delete
        // permanently, so it needs the same explicit confirmation.
        const auto answer = QMessageBox::question(
            this,
            tr("Remote Files Cannot Be Recycled"),
            tr("Remote files cannot be moved to the Recycle Bin and will be deleted permanently. Continue?"),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (answer != QMessageBox::Yes)
        {
            return;
        }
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

namespace {

// Validates a user-entered new file/folder name. Returns the cleaned
// name, or an empty string with errorOut set to the rejection reason.
QString validatedNewItemName(const QString& raw, QString* errorOut)
{
    QString name = raw.trimmed();
    while (name.endsWith(u'.') || name.endsWith(u' '))
    {
        name.chop(1);
    }
    if (name.isEmpty())
    {
        *errorOut = QCoreApplication::translate("MainWindow", "Name cannot be empty.");
        return {};
    }
    if (name == QStringLiteral(".") || name == QStringLiteral(".."))
    {
        *errorOut = QCoreApplication::translate("MainWindow", "Name must not be \".\" or \"..\".");
        return {};
    }
    if (name.contains(u'/') || name.contains(u'\\'))
    {
        *errorOut = QCoreApplication::translate("MainWindow", "Name must not contain path separators.");
        return {};
    }
    for (const QChar ch : name)
    {
        if (ch.unicode() < 32 || QStringLiteral("<>:\"|?*").contains(ch))
        {
            *errorOut = QCoreApplication::translate("MainWindow", "Name contains invalid characters.");
            return {};
        }
    }
    return name;
}

// Length of the basename before the last extension (".gitignore" and names
// without a dot keep the full length, "a.tar.gz" selects "a.tar").
int baseNameLength(const QString& fileName)
{
    const int dot = fileName.lastIndexOf(u'.');
    return dot > 0 ? dot : fileName.size();
}

// Focuses the dialog's line edit once it is shown and selects [start, length).
void preselectDialogText(QInputDialog* dialog, int start, int length)
{
    QTimer::singleShot(0, dialog, [dialog, start, length] {
        if (dialog == nullptr)
        {
            return;
        }
        if (QLineEdit* edit = dialog->findChild<QLineEdit*>())
        {
            edit->setFocus(Qt::OtherFocusReason);
            edit->setSelection(start, length);
        }
    });
}

// Asks for a new item name, re-prompting with the reason on invalid
// input. Returns an empty string when cancelled.
QString promptNewItemName(QWidget* parent, const QString& title, const QString& defaultName,
                          bool selectBaseName)
{
    QString entered = defaultName;
    while (true)
    {
        QInputDialog dialog(parent);
        dialog.setWindowTitle(title);
        dialog.setLabelText(QCoreApplication::translate("MainWindow", "Name:"));
        dialog.setTextEchoMode(QLineEdit::Normal);
        dialog.setTextValue(entered);
        // Twice the default dialog size: the stock QInputDialog is
        // cramped for long file/folder names.
        dialog.adjustSize();
        dialog.resize(dialog.width() * 2, dialog.height() * 2);
        const int selectionLength = selectBaseName ? baseNameLength(entered) : entered.size();
        preselectDialogText(&dialog, 0, selectionLength);
        const bool accepted = dialog.exec() == QDialog::Accepted;
        const QString raw = dialog.textValue();
        if (!accepted)
        {
            return {};
        }
        QString error;
        const QString cleaned = validatedNewItemName(raw, &error);
        if (!cleaned.isEmpty())
        {
            return cleaned;
        }
        QMessageBox::warning(parent, title, error);
        entered = raw;
    }
}

} // namespace

void MainWindow::createFolder()
{
    if (m_activePanel != nullptr)
    {
        createFolderIn(m_activePanel->currentPath());
    }
}

void MainWindow::createFolderIn(const QString& directory)
{
    if (directory.isEmpty())
    {
        return;
    }
    if (directory.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive))
    {
        statusBar()->showMessage(
            tr("Cannot create a folder inside an archive; use \"Add files to archive\" instead"), 3000);
        return;
    }
    const QString name = promptNewItemName(this, tr("New Folder"), tr("New folder"), false);
    if (name.isEmpty())
    {
        return;
    }
    const bool vfs = win::isVfsPath(directory);
    const QString target = vfs ? joinPath(directory, name) : QDir::cleanPath(directory + u'/' + name);
    if (!vfs && QFileInfo::exists(target))
    {
        QMessageBox::warning(this, tr("New Folder"),
                             tr("Already exists:\n%1").arg(QDir::toNativeSeparators(target)));
        return;
    }
    OperationRequest request;
    request.type = OperationType::CreateDirectory;
    request.sources = {target};
    m_queue->enqueue(std::move(request));
}

void MainWindow::renameSelected()
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedOrCursorPaths();
    if (paths.size() != 1)
    {
        statusBar()->showMessage(tr("Select exactly one item to rename"), 2000);
        return;
    }
    if (m_activePanel->isArchivePath())
    {
        renameSelectedInArchive();
        return;
    }
    const QFileInfo info(paths.first());
    const QString currentName = info.fileName();
    QInputDialog dialog(this);
    dialog.setWindowTitle(tr("Rename"));
    dialog.setLabelText(tr("New name:"));
    dialog.setTextEchoMode(QLineEdit::Normal);
    dialog.setTextValue(currentName);
    const int selectionLength = info.isDir() ? currentName.size() : baseNameLength(currentName);
    preselectDialogText(&dialog, 0, selectionLength);
    const bool accepted = dialog.exec() == QDialog::Accepted;
    const QString newName = dialog.textValue();
    if (!accepted || newName.isEmpty() || newName == currentName)
    {
        return;
    }
    if (win::isVfsPath(paths.first()))
    {
        const auto [authority, remainder] = win::splitVfsPath(paths.first());
        Q_UNUSED(authority);
        const QString parent = remainder.left(remainder.lastIndexOf(u'/'));
        const QString targetRemainder = (parent.isEmpty() ? QStringLiteral("/") : parent + u'/') + newName;
        std::shared_ptr<win::VfsProvider> provider = m_activePanel->currentVfsProvider();
        const QString sourcePath = paths.first();
        auto* watcher = new QFutureWatcher<std::expected<void, QString>>(this);
        connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
            const std::expected<void, QString> result = watcher->result();
            watcher->deleteLater();
            if (!result)
            {
                QMessageBox::warning(this, tr("Rename"), result.error());
                return;
            }
            refreshAllPanes();
        });
        watcher->setFuture(QtConcurrent::run(
            [provider, sourcePath, remainder, targetRemainder]() -> std::expected<void, QString> {
                std::shared_ptr<win::VfsProvider> active = provider;
                if (active == nullptr)
                {
                    auto opened = win::openVfsProvider(
                        sourcePath, [](const QString&) { return std::optional<win::VfsCredentials>{}; });
                    if (!opened)
                    {
                        return std::unexpected(opened.error());
                    }
                    active = std::shared_ptr<win::VfsProvider>(std::move(*opened));
                }
                return active->renamePath(remainder, targetRemainder);
            }));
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
    if (m_activePanel != nullptr)
    {
        createFileIn(m_activePanel->currentPath());
    }
}

void MainWindow::createFileIn(const QString& directory)
{
    if (directory.isEmpty() || m_activePanel == nullptr)
    {
        return;
    }
    if (directory.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive))
    {
        statusBar()->showMessage(
            tr("Cannot create a file inside an archive; use \"Add files to archive\" instead"), 3000);
        return;
    }
    const QString name = promptNewItemName(this, tr("New File"), tr("New file.txt"), true);
    if (name.isEmpty())
    {
        return;
    }
    if (win::isVfsPath(directory))
    {
        const QString vfsPath = joinPath(directory, name);
        const auto [authority, remainder] = win::splitVfsPath(vfsPath);
        Q_UNUSED(authority);
        std::shared_ptr<win::VfsProvider> provider = m_activePanel->currentVfsProvider();
        auto* watcher = new QFutureWatcher<std::expected<void, QString>>(this);
        connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
            const std::expected<void, QString> result = watcher->result();
            watcher->deleteLater();
            if (!result)
            {
                QMessageBox::warning(this, tr("New File"), result.error());
                return;
            }
            refreshAllPanes();
        });
        watcher->setFuture(QtConcurrent::run(
            [provider, vfsPath, remainder]() -> std::expected<void, QString> {
                std::shared_ptr<win::VfsProvider> active = provider;
                if (active == nullptr)
                {
                    auto opened = win::openVfsProvider(
                        vfsPath, [](const QString&) { return std::optional<win::VfsCredentials>{}; });
                    if (!opened)
                    {
                        return std::unexpected(opened.error());
                    }
                    active = std::shared_ptr<win::VfsProvider>(std::move(*opened));
                }
                return active->writeFile(remainder, QByteArray{});
            }));
        return;
    }
    const QString path = QDir::cleanPath(directory + u'/' + name);
    if (QFileInfo::exists(path))
    {
        QMessageBox::warning(
            this, tr("New File"), tr("Already exists:\n%1").arg(QDir::toNativeSeparators(path)));
        return;
    }
    QFile file(path);
    // NewOnly: never truncate an existing file that appeared meanwhile.
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
    {
        QMessageBox::warning(
            this, tr("New File"), tr("Could not create:\n%1").arg(QDir::toNativeSeparators(path)));
        return;
    }
    file.close();
    m_activePanel->queueSelectPath(path);
    m_activePanel->refresh();
}

void MainWindow::createTemplatedFileIn(const QString& directory, const QString& extension)
{
    if (directory.isEmpty() || m_activePanel == nullptr)
    {
        return;
    }
    if (win::isVfsPath(directory) || directory.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive))
    {
        statusBar()->showMessage(tr("New files are only available in local folders"), 3000);
        return;
    }
    QString defaultName = tr("New file") + extension;
    if (extension == QStringLiteral(".txt"))
    {
        defaultName = tr("New text document.txt");
    }
    const QString name = promptNewItemName(this, tr("New File"), defaultName, true);
    if (name.isEmpty())
    {
        return;
    }
    const QString path = QDir::cleanPath(directory + u'/' + name);
    if (QFileInfo::exists(path))
    {
        QMessageBox::warning(
            this, tr("New File"), tr("Already exists:\n%1").arg(QDir::toNativeSeparators(path)));
        return;
    }
    // ShellNew content by the standard priority FileName > Data >
    // NullFile, probed at HKCR\<ext>\ShellNew first and then at
    // HKCR\<ProgID>\ShellNew (the extension key's default value,
    // e.g. txtfilelegacy on Windows 11).
    QByteArray content;
    const auto readRegistryValue = [](HKEY root, const QString& subKey, const wchar_t* valueName, DWORD* typeOut,
                                      QByteArray* bytesOut) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(root, reinterpret_cast<PCWSTR>(subKey.utf16()), 0, KEY_QUERY_VALUE, &key)
            != ERROR_SUCCESS)
        {
            return false;
        }
        DWORD type = 0;
        DWORD bytes = 0;
        LONG ok = RegQueryValueExW(key, valueName, nullptr, &type, nullptr, &bytes);
        if (ok != ERROR_SUCCESS)
        {
            RegCloseKey(key);
            return false;
        }
        QByteArray buffer;
        buffer.resize(static_cast<qsizetype>(bytes));
        ok = RegQueryValueExW(key, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buffer.data()), &bytes);
        RegCloseKey(key);
        if (ok != ERROR_SUCCESS)
        {
            return false;
        }
        buffer.resize(static_cast<qsizetype>(bytes));
        *typeOut = type;
        *bytesOut = buffer;
        return true;
    };
    const auto readRegistryString = [&readRegistryValue](const QString& subKey, const wchar_t* valueName) {
        DWORD type = 0;
        QByteArray bytes;
        if (!readRegistryValue(HKEY_CLASSES_ROOT, subKey, valueName, &type, &bytes)
            || (type != REG_SZ && type != REG_EXPAND_SZ))
        {
            return QString{};
        }
        return QString::fromWCharArray(reinterpret_cast<const wchar_t*>(bytes.constData()),
                                        bytes.size() / static_cast<qsizetype>(sizeof(wchar_t)));
    };
    const auto expandEnvVars = [](QString text) {
        static const QRegularExpression envVarPattern(QStringLiteral("%([^%]+)%"));
        const QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        QString expanded;
        int pos = 0;
        while (true)
        {
            const QRegularExpressionMatch match = envVarPattern.match(text, pos);
            if (!match.hasMatch())
            {
                expanded += text.mid(pos);
                break;
            }
            expanded += text.mid(pos, match.capturedStart() - pos);
            expanded += environment.value(match.captured(1));
            pos = match.capturedEnd();
        }
        return expanded;
    };
    QStringList probeKeys = {extension + QStringLiteral("\\ShellNew")};
    const QString progId = readRegistryString(extension, nullptr);
    if (!progId.isEmpty() && progId.compare(extension, Qt::CaseInsensitive) != 0)
    {
        probeKeys.append(progId + QStringLiteral("\\ShellNew"));
    }
    const QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    bool resolved = false;
    for (const QString& key : probeKeys)
    {
        const QString fileName = readRegistryString(key, L"FileName");
        if (!fileName.isEmpty())
        {
            const QString expanded = expandEnvVars(fileName);
            QStringList candidates;
            if (QFileInfo(expanded).isAbsolute())
            {
                candidates.append(expanded);
            }
            else
            {
                const QStringList searchDirs = {
                    environment.value(QStringLiteral("USERPROFILE")) + QStringLiteral("/Templates"),
                    environment.value(QStringLiteral("ALLUSERSPROFILE")) + QStringLiteral("/Templates"),
                    environment.value(QStringLiteral("SystemRoot")) + QStringLiteral("/ShellNew"),
                };
                for (const QString& dir : searchDirs)
                {
                    if (!dir.isEmpty())
                    {
                        candidates.append(dir + u'/' + expanded);
                        candidates.append(dir + u'/' + QFileInfo(expanded).fileName());
                    }
                }
            }
            for (const QString& candidate : candidates)
            {
                QFile templateFile(QDir::toNativeSeparators(candidate));
                if (templateFile.open(QIODevice::ReadOnly) && templateFile.size() <= 16 * 1024 * 1024)
                {
                    content = templateFile.readAll();
                    resolved = true;
                    break;
                }
            }
            if (resolved)
            {
                break;
            }
        }
        DWORD dataType = 0;
        QByteArray dataBytes;
        if (readRegistryValue(HKEY_CLASSES_ROOT, key, L"Data", &dataType, &dataBytes) && dataType == REG_BINARY)
        {
            content = dataBytes;
            resolved = true;
            break;
        }
        if (readRegistryValue(HKEY_CLASSES_ROOT, key, L"NullFile", &dataType, &dataBytes))
        {
            content.clear();
            resolved = true;
            break;
        }
    }
    Q_UNUSED(resolved); // unresolved ShellNew types create an empty file
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly) || file.write(content) != content.size())
    {
        QMessageBox::warning(
            this, tr("New File"), tr("Could not create:\n%1").arg(QDir::toNativeSeparators(path)));
        return;
    }
    file.close();
    m_activePanel->queueSelectPath(path);
    m_activePanel->refresh();
}

void MainWindow::openWithSelected()
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedOrCursorPaths();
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
    const QStringList paths = m_activePanel->selectedOrCursorPaths();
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

void MainWindow::selectByRegex()
{
    if (!m_activePanel)
    {
        return;
    }
    bool accepted = false;
    const QString pattern = QInputDialog::getText(
        this, tr("Select by Regular Expression"), tr("Regular expression (matches file names):"), QLineEdit::Normal,
        QStringLiteral(".*\\.txt$"), &accepted);
    if (!accepted || pattern.isEmpty())
    {
        return;
    }
    const QRegularExpression expression(pattern);
    if (!expression.isValid())
    {
        QMessageBox::warning(this, tr("Select by Regular Expression"),
                             tr("Invalid regular expression: %1").arg(expression.errorString()));
        return;
    }
    m_activePanel->selectByRegex(pattern);
}

void MainWindow::invertSelection()
{
    if (m_activePanel)
    {
        m_activePanel->invertSelection();
    }
}

void MainWindow::setFontZoomAll(int percent)
{
    m_fontZoom = std::clamp(percent, 50, 250);
    Settings::instance().setValue(QStringLiteral("view/fontZoom"), m_fontZoom);
    setFont(interfaceFont(m_fontZoom));
    for (PanelTabs* pane : m_panes)
    {
        if (pane != nullptr)
        {
            for (PanelWidget* panel : pane->panels())
            {
                panel->setFontZoomPercent(m_fontZoom);
            }
        }
    }
    if (m_toolbarHost != nullptr && m_activePanel != nullptr)
    {
        // Deferred: rebuilding toolbars synchronously while the dock layout
        // is being restored/zoomed corrupts it (crash at first show()).
        QTimer::singleShot(0, this, [this] {
            if (m_toolbarHost != nullptr)
            {
                const QList<ToolbarDef> defs = ToolbarDefinitions::load();
                m_toolbarHost->rebuild(this, defs);
                refreshMiddleBar(defs);
            }
        });
    }
}

void MainWindow::applyZoomStep(PanelWidget* target, int direction)
{
    if (target == nullptr)
    {
        setFontZoomAll(m_fontZoom + direction * 10);
        return;
    }
    const bool synchronizeZoom =
        Settings::instance().value(QStringLiteral("view/synchronizeZoom"), false).toBool();
    const int mode = target->currentViewMode();
    const bool iconMode = mode >= PanelWidget::IconsMode && mode <= PanelWidget::CompactMode;
    if (iconMode)
    {
        // Icon size is per-panel unless zoom synchronization is enabled.
        const int next =
            std::clamp(qRound(target->iconPixelSize() * (direction > 0 ? 1.25 : 0.8)), 16, 256);
        if (synchronizeZoom)
        {
            for (PanelTabs* pane : m_panes)
            {
                if (pane != nullptr)
                {
                    for (PanelWidget* panel : pane->panels())
                    {
                        setPanelIconOverride(panel, next);
                    }
                }
            }
        }
        else
        {
            setPanelIconOverride(target, next);
        }
        // The setter persists the size even for an independent wheel step.
        m_lastAppliedIconSize = next;
        if (m_toolbarHost != nullptr)
        {
            QTimer::singleShot(0, this, [this] {
                if (m_toolbarHost != nullptr)
                {
                    const QList<ToolbarDef> defs = ToolbarDefinitions::load();
                    m_toolbarHost->rebuild(this, defs);
                    refreshMiddleBar(defs);
                }
            });
        }
        return;
    }
    if (synchronizeZoom)
    {
        setFontZoomAll(std::clamp(target->fontZoomPercent() + direction * 10, 50, 250));
        return;
    }
    // Font zoom is per-panel too (persisted per pane index); the global
    // zoom remains the default for panels without an override.
    const int nextZoom = std::clamp(target->fontZoomPercent() + direction * 10, 50, 250);
    target->setFontZoomPercent(nextZoom);
    if (PanelTabs* tabs = tabsForPanel(target))
    {
        const int paneIndex = paneIndexOf(tabs);
        if (paneIndex >= 0)
        {
            Settings::instance().setValue(QStringLiteral("view/fontZoomPane%1").arg(paneIndex), nextZoom);
        }
    }
}

bool MainWindow::columnBrowserHasFocusOrPointer() const
{
    if (!m_columnModeActive || m_columnBrowser == nullptr)
    {
        return false;
    }
    if (QWidget* focus = QApplication::focusWidget())
    {
        if (focus == m_columnBrowser || m_columnBrowser->isAncestorOf(focus))
        {
            return true;
        }
    }
    if (m_columnBrowser->isVisible())
    {
        const QPoint local = m_columnBrowser->mapFromGlobal(QCursor::pos());
        if (m_columnBrowser->rect().contains(local))
        {
            return true;
        }
    }
    return false;
}

void MainWindow::zoomIn()
{
    if (columnBrowserHasFocusOrPointer())
    {
        m_columnBrowser->zoomActiveColumn(1);
        return;
    }
    applyZoomStep(m_activePanel, 1);
}

void MainWindow::zoomOut()
{
    if (columnBrowserHasFocusOrPointer())
    {
        m_columnBrowser->zoomActiveColumn(-1);
        return;
    }
    applyZoomStep(m_activePanel, -1);
}

void MainWindow::zoomReset()
{
    if (columnBrowserHasFocusOrPointer())
    {
        m_columnBrowser->resetActiveColumnZoom();
        return;
    }
    const bool synchronizeZoom =
        Settings::instance().value(QStringLiteral("view/synchronizeZoom"), false).toBool();
    if (synchronizeZoom)
    {
        for (PanelTabs* pane : m_panes)
        {
            if (pane != nullptr)
            {
                for (PanelWidget* panel : pane->panels())
                {
                    setPanelIconOverride(panel, -1);
                }
            }
        }
        Settings::instance().remove(QStringLiteral("view/iconSizePx"));
        m_lastAppliedIconSize = -1;
        for (int index = 0; index < static_cast<int>(m_panes.size()); ++index)
        {
            Settings::instance().remove(QStringLiteral("view/fontZoomPane%1").arg(index));
        }
        setFontZoomAll(100);
        return;
    }
    PanelWidget* target = m_activePanel;
    if (target != nullptr)
    {
        const int mode = target->currentViewMode();
        if (mode >= PanelWidget::IconsMode && mode <= PanelWidget::CompactMode)
        {
            setPanelIconOverride(target, -1);
            Settings::instance().remove(QStringLiteral("view/iconSizePx"));
            m_lastAppliedIconSize = -1;
            return;
        }
        target->setFontZoomPercent(100);
        if (PanelTabs* tabs = tabsForPanel(target))
        {
            const int paneIndex = paneIndexOf(tabs);
            if (paneIndex >= 0)
            {
                Settings::instance().remove(QStringLiteral("view/fontZoomPane%1").arg(paneIndex));
            }
        }
        return;
    }
    setFontZoomAll(100);
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
    // Window-wide file shortcuts (Delete, Ctrl+A/Z/Y/X/C/V file clipboard)
    // must not steal editing keys from text fields: when focus is in a
    // line/text edit, ignore the ShortcutOverride so the key press is
    // delivered to the field instead of triggering the QAction.
    if (event->type() == QEvent::ShortcutOverride)
    {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        QWidget* focus = QApplication::focusWidget();
        const auto* combo = qobject_cast<const QComboBox*>(focus);
        const bool textFocus = qobject_cast<const QLineEdit*>(focus) != nullptr
            || qobject_cast<const QTextEdit*>(focus) != nullptr
            || qobject_cast<const QPlainTextEdit*>(focus) != nullptr
            || (combo != nullptr && combo->isEditable());
        if (textFocus)
        {
            const int key = keyEvent->key();
            const bool ctrl = (keyEvent->modifiers() & Qt::ControlModifier) != 0;
            const bool editingKey = key == Qt::Key_Delete
                || (ctrl && (key == Qt::Key_A || key == Qt::Key_C || key == Qt::Key_V
                             || key == Qt::Key_X || key == Qt::Key_Y || key == Qt::Key_Z));
            if (editingKey)
            {
                event->ignore();
                return false;
            }
        }
    }
    // Right-click in the between-panels gutter (splitter handle region,
    // also when the middle bar is hidden at zero width): offer the
    // Show Middle Bar / Customize menu. This filter is installed
    // application-wide in the constructor, so the splitter handle child
    // widget also arrives here (its parent is m_outerSplitter).
    if (event->type() == QEvent::ContextMenu && m_middleHost != nullptr
        && m_outerSplitter != nullptr
        && (watched == m_outerSplitter
            || (watched->parent() == m_outerSplitter && watched->inherits("QSplitterHandle"))))
    {
        auto* contextEvent = static_cast<QContextMenuEvent*>(event);
        const QPoint splitterPos = m_outerSplitter->mapFromGlobal(contextEvent->globalPos());
        if (isMiddleBarGapPosition(splitterPos))
        {
            showMiddleBarContextMenu(contextEvent->globalPos());
            return true;
        }
    }
    if (watched == m_commandLineEdit && event->type() == QEvent::KeyPress)
    {
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Up)
        {
            if (!m_commandHistory.isEmpty())
            {
                if (m_commandHistoryIndex < 0)
                {
                    m_commandHistoryIndex = m_commandHistory.size();
                }
                m_commandHistoryIndex = qMax(0, m_commandHistoryIndex - 1);
                m_commandLineEdit->setText(m_commandHistory.at(m_commandHistoryIndex));
            }
            return true;
        }
        if (key->key() == Qt::Key_Down)
        {
            if (m_commandHistoryIndex >= 0)
            {
                ++m_commandHistoryIndex;
                if (m_commandHistoryIndex >= m_commandHistory.size())
                {
                    m_commandHistoryIndex = -1;
                    m_commandLineEdit->setText(QString());
                }
                else
                {
                    m_commandLineEdit->setText(m_commandHistory.at(m_commandHistoryIndex));
                }
            }
            return true;
        }
    }
    if (event->type() == QEvent::Wheel)
    {
        auto* wheel = static_cast<QWheelEvent*>(event);
        if ((wheel->modifiers() & Qt::ControlModifier) != 0)
        {
            auto* widget = qobject_cast<QWidget*>(watched);
            if (widget != nullptr && widget->window() == this)
            {
                if (m_columnBrowser != nullptr
                    && (widget == m_columnBrowser || m_columnBrowser->isAncestorOf(widget)))
                {
                    // ColumnBrowserWidget handles Ctrl+wheel itself (per-column
                    // zoom) across its whole area; never fall through to the
                    // global/panel font zoom.
                    return false;
                }
                m_wheelZoomAccum += wheel->angleDelta().y();
                if (std::abs(m_wheelZoomAccum) >= 120)
                {
                    const int direction = m_wheelZoomAccum > 0 ? 1 : -1;
                    m_wheelZoomAccum = 0;
                    for (QWidget* ancestor = widget; ancestor != nullptr; ancestor = ancestor->parentWidget())
                    {
                        if (auto* panel = qobject_cast<PanelWidget*>(ancestor))
                        {
                            applyZoomStep(panel, direction);
                            return true;
                        }
                        if (auto* places = qobject_cast<QuickAccessPanel*>(ancestor); places != nullptr)
                        {
                            const int nextZoom = std::clamp(places->zoomPercent() + direction * 10, 50, 250);
                            places->setZoomPercent(nextZoom);
                            Settings::instance().setValue(QStringLiteral("view/placesFontZoom"), nextZoom);
                            return true;
                        }
                    }
                }
                else
                {
                    return true; // swallow partial precise-wheel ticks
                }
            }
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::handleDrop(const QStringList& sources, const QString& targetDirectory, bool move)
{
    // Dropping items back onto their own folder does nothing (explicit
    // duplication in place is what Copy/Paste is for), and a folder can
    // never be dropped onto itself or into one of its own subfolders: the
    // copy+delete fallback would otherwise copy the tree into itself and
    // then delete the source (losing the whole folder).
    QStringList effective;
    bool droppedIntoSelf = false;
    for (const QString& source : sources)
    {
        const QString parent = parentDirectory(source);
        if (!parent.isEmpty()
            && QDir::cleanPath(parent).compare(QDir::cleanPath(targetDirectory), Qt::CaseInsensitive) == 0)
        {
            continue;
        }
        if (fc::isPathInsideOrEqual(targetDirectory, source))
        {
            droppedIntoSelf = true;
            continue;
        }
        effective.append(source);
    }
    if (effective.isEmpty())
    {
        statusBar()->showMessage(droppedIntoSelf ? tr("A folder cannot be dropped into itself")
                                                 : tr("The items are already in this folder"),
                                 2500);
        return;
    }
    enqueueCopyOrMove(effective, targetDirectory, move);
}

void MainWindow::handleDropLink(const QStringList& sources, const QString& targetDirectory)
{
    if (targetDirectory.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive))
    {
        statusBar()->showMessage(tr("Cannot create shortcuts inside an archive"), 2500);
        return;
    }
    if (isVirtualFolderPath(targetDirectory))
    {
        statusBar()->showMessage(tr("Use \"Add to Collection\" to put files into a virtual folder"), 2500);
        return;
    }
    int created = 0;
    QString firstError;
    for (const QString& source : sources)
    {
        if (!QFileInfo::exists(source))
        {
            continue;
        }
        QString baseName = QFileInfo(source).fileName();
        if (!baseName.endsWith(QStringLiteral(".lnk"), Qt::CaseInsensitive))
        {
            baseName += QStringLiteral(".lnk");
        }
        QString linkPath = joinPath(targetDirectory, baseName);
        for (int counter = 2; QFileInfo::exists(linkPath); ++counter)
        {
            const QString stem = baseName.left(baseName.size() - 4);
            linkPath = joinPath(targetDirectory, QStringLiteral("%1 (%2).lnk").arg(stem).arg(counter));
        }
        if (auto result = win::createShortcut(source, linkPath); result)
        {
            ++created;
        }
        else if (firstError.isEmpty())
        {
            firstError = result.error().message;
        }
    }
    if (created > 0)
    {
        statusBar()->showMessage(tr("Created %n shortcut(s)", nullptr, created), 3000);
        refreshAllPanes();
    }
    if (!firstError.isEmpty())
    {
        statusBar()->showMessage(tr("Could not create a shortcut: %1").arg(firstError), 4000);
    }
}

void MainWindow::enqueueCopyOrMove(const QStringList& sources, const QString& targetDirectory, bool move)
{
    if (sources.isEmpty())
    {
        return;
    }
    if (targetDirectory.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive))
    {
        // Copy/paste/drop/move into an open archive rewrites it through
        // ArchiveProvider::addFiles (explicit fpfs error for formats that
        // cannot be edited, e.g. RAR or encrypted/multi-volume sets).
        addLocalFilesToArchive(sources, targetDirectory, move);
        return;
    }
    if (isVirtualFolderPath(targetDirectory))
    {
        statusBar()->showMessage(tr("Use \"Add to Collection\" to put files into a virtual folder"), 2500);
        return;
    }
    // Final UI-level guard: never queue a tree copy/move into one of its own
    // descendants (paste, drop, staging and command paths all land here).
    // Equality is allowed: Copy duplicates in place via auto-rename and Move
    // is a no-op handled by the engine.
    QStringList effective;
    bool skippedSelf = false;
    for (const QString& source : sources)
    {
        if (fc::isPathInside(targetDirectory, source))
        {
            skippedSelf = true;
            continue;
        }
        effective.append(source);
    }
    if (effective.isEmpty())
    {
        statusBar()->showMessage(tr("A folder cannot be copied or moved into itself"), 2500);
        return;
    }
    if (skippedSelf)
    {
        statusBar()->showMessage(tr("Skipped folders that cannot be copied into themselves"), 2500);
    }
    OperationRequest request;
    request.type = move ? OperationType::Move : OperationType::Copy;
    request.sources = effective;
    request.targetDirectory = targetDirectory;
    if (!prepareCopyOrMoveConflicts(request))
    {
        return; // user cancelled in the conflict dialog
    }
    m_queue->enqueue(std::move(request));
}

bool MainWindow::prepareCopyOrMoveConflicts(OperationRequest& request)
{
    const ConflictPolicy defaultPolicy = defaultConflictPolicyFromSettings();
    QList<ConflictItem> conflicts;
    for (const QString& source : request.sources)
    {
        const QString candidate =
            QDir::cleanPath(request.targetDirectory + u'/' + QFileInfo(source).fileName());
        if (QDir::cleanPath(source) == candidate)
        {
            continue; // same place: engine auto-renames in place
        }
        const QFileInfo targetInfo(candidate);
        if (!targetInfo.exists())
        {
            continue;
        }
        const QFileInfo sourceInfo(source);
        ConflictItem item;
        item.source = source;
        item.targetPath = candidate;
        item.sourceSize = sourceInfo.isFile() ? static_cast<std::uint64_t>(std::max<qint64>(sourceInfo.size(), 0)) : 0;
        item.targetSize = targetInfo.isFile() ? static_cast<std::uint64_t>(std::max<qint64>(targetInfo.size(), 0)) : 0;
        item.sourceModified = sourceInfo.lastModified();
        item.targetModified = targetInfo.lastModified();
        conflicts.append(std::move(item));
    }

    if (conflicts.isEmpty())
    {
        request.conflictPolicy = defaultPolicy == ConflictPolicy::Ask ? ConflictPolicy::AutoRename : defaultPolicy;
        return true;
    }
    if (defaultPolicy != ConflictPolicy::Ask)
    {
        request.conflictPolicy = defaultPolicy;
        return true;
    }

    const QStorageInfo storage(request.targetDirectory);
    const qint64 freeBytes = storage.isValid() ? storage.bytesAvailable() : -1;
    // Open the dialog right away with an unknown size; walk the tree on a
    // background thread and fill the hint in when it finishes. Closing the
    // dialog cancels the (bounded) walk.
    ConflictDialog dialog(conflicts, 0, freeBytes, this);
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    QLabel* spaceLabel = conflictSpaceLabel(dialog);
    auto* estimateWatcher = new QFutureWatcher<std::uint64_t>(&dialog);
    connect(estimateWatcher, &QFutureWatcher<std::uint64_t>::finished, &dialog,
            [estimateWatcher, spaceLabel, freeBytes] {
                if (spaceLabel == nullptr || freeBytes < 0)
                {
                    return;
                }
                const std::uint64_t needed = estimateWatcher->result();
                QString text = tr("Free space on target drive: %1")
                                   .arg(formatByteSize(static_cast<std::uint64_t>(freeBytes)));
                if (needed > 0)
                {
                    text += tr(" — operation needs about %1.").arg(formatByteSize(needed));
                    if (static_cast<std::int64_t>(needed) > freeBytes)
                    {
                        text += tr(" Not enough free space; files may fail partway through.");
                        spaceLabel->setStyleSheet(
                            QStringLiteral("color: %1;").arg(fc::errorTextColor().name()));
                    }
                }
                spaceLabel->setText(text);
            });
    estimateWatcher->setFuture(QtConcurrent::run(
        [sources = request.sources, cancelled] { return estimateTransferBytes(sources, cancelled.get()); }));

    const int dialogResult = dialog.exec();
    // Cancel the walk and let it drain in the background instead of waiting
    // here: the task owns everything it touches (a copy of the source list and
    // the shared cancel token), so no result can reach the destroyed watcher
    // or dialog, and the UI is not blocked until the bounded walk notices the
    // flag (it may be stuck in one slow directory read).
    cancelled->store(true, std::memory_order_relaxed);
    if (dialogResult != QDialog::Accepted)
    {
        return false;
    }
    request.perSourcePolicies = dialog.decisions();
    request.conflictPolicy = dialog.innerPolicy();
    return true;
}

void MainWindow::duplicateSelected()
{
    if (!ensureLocalPanel())
    {
        return;
    }
    const QStringList sources = m_activePanel->selectedOrCursorPaths();
    if (sources.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    OperationRequest request;
    request.type = OperationType::Copy;
    request.sources = sources;
    request.targetDirectory = m_activePanel->currentPath();
    request.conflictPolicy = ConflictPolicy::AutoRename; // duplication always renames
    m_queue->enqueue(std::move(request));
}

void MainWindow::createShortcutSelected()
{
    if (!ensureLocalPanel())
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedOrCursorPaths();
    if (paths.size() != 1)
    {
        statusBar()->showMessage(tr("Select exactly one item to create a shortcut for"), 2500);
        return;
    }
    CreateShortcutDialog dialog(paths.first(), this);
    if (dialog.exec() != QDialog::Accepted)
    {
        return;
    }
    const auto result = win::createShortcut(paths.first(), dialog.shortcutPath(), dialog.options());
    if (!result)
    {
        QMessageBox::warning(this, tr("Create Shortcut"), result.error().message);
        return;
    }
    refreshAllPanes();
    statusBar()->showMessage(tr("Shortcut created"), 2500);
}

void MainWindow::changeAttributesSelected()
{
    if (!ensureLocalPanel())
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedOrCursorPaths();
    if (paths.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    AttributesDialog dialog(paths, this);
    if (dialog.exec() != QDialog::Accepted || !dialog.hasChanges())
    {
        return;
    }
    OperationRequest request;
    request.type = OperationType::SetAttributes;
    request.sources = paths;
    request.attributeSetMask = dialog.setMask();
    request.attributeClearMask = dialog.clearMask();
    request.times = dialog.times();
    m_queue->enqueue(std::move(request));
}

void MainWindow::runAsAdministratorSelected()
{
    if (!ensureLocalPanel())
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedOrCursorPaths();
    if (paths.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    const auto result = win::runAsAdministrator(reinterpret_cast<void*>(winId()), paths);
    if (!result)
    {
        if (result.error().code == 1223) // ERROR_CANCELLED
        {
            statusBar()->showMessage(tr("Run as administrator cancelled"), 2500);
        }
        else
        {
            QMessageBox::warning(this, tr("Run as Administrator"), result.error().message);
        }
    }
}

void MainWindow::copyFilesToClipboard(bool move)
{
    if (QLineEdit* edit = focusedLineEdit())
    {
        edit->copy();
        return;
    }
    if (!ensureLocalPanel())
    {
        return;
    }
    const QStringList sources = m_activePanel->selectedOrCursorPaths();
    if (sources.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    if (!win::setFileClipboardData(sources, move))
    {
        auto* mimeData = new QMimeData();
        QList<QUrl> urls;
        for (const QString& source : sources)
        {
            urls.append(QUrl::fromLocalFile(QDir::cleanPath(source)));
        }
        mimeData->setUrls(urls);
        QApplication::clipboard()->setMimeData(mimeData);
    }
    m_clipboardIsMove = move;
    m_clipboardPaths = sources;
    updateCutMarks();
    statusBar()->showMessage(
        move ? tr("Cut %n item(s) to clipboard", nullptr, static_cast<int>(sources.size()))
             : tr("Copied %n item(s) to clipboard", nullptr, static_cast<int>(sources.size())),
        2500);
}

void MainWindow::pasteFilesFromClipboard()
{
    if (QLineEdit* edit = focusedLineEdit())
    {
        edit->paste();
        return;
    }
    if (!m_activePanel)
    {
        return;
    }
    const QMimeData* mimeData = QApplication::clipboard()->mimeData();
    if (mimeData == nullptr || !mimeData->hasUrls())
    {
        statusBar()->showMessage(tr("Clipboard does not contain files"), 2500);
        return;
    }
    QStringList sources;
    for (const QUrl& url : mimeData->urls())
    {
        if (url.isLocalFile())
        {
            sources.append(QDir::cleanPath(QDir::fromNativeSeparators(url.toLocalFile())));
        }
    }
    if (sources.isEmpty())
    {
        statusBar()->showMessage(tr("Clipboard does not contain local files"), 2500);
        return;
    }

    bool move = false;
    if (m_clipboardIsMove)
    {
        QStringList ownPaths = m_clipboardPaths;
        for (QString& path : ownPaths)
        {
            path = QDir::cleanPath(path);
        }
        if (sources == ownPaths)
        {
            move = true;
        }
    }
    if (!move)
    {
        // Respect a Cut performed in Explorer when the shell told us so.
        move = win::clipboardPreferredEffectIsMove();
    }

    enqueueCopyOrMove(sources, m_activePanel->currentPath(), move);
    if (move)
    {
        m_clipboardIsMove = false;
        m_clipboardPaths.clear();
        updateCutMarks();
    }
}

void MainWindow::updateCutMarks()
{
    const QStringList cuts = m_clipboardIsMove ? m_clipboardPaths : QStringList{};
    for (PanelTabs* pane : m_panes)
    {
        if (pane != nullptr)
        {
            if (PanelWidget* panel = pane->currentPanel())
            {
                panel->model()->setCutPaths(cuts);
            }
        }
    }
}

void MainWindow::createFindDock()
{
    m_findDock = new QDockWidget(tr("Find"), this);
    m_findDock->setObjectName(QStringLiteral("findDock"));
    m_findDock->setProperty("fcAppearanceId", QStringLiteral("main.findDock"));
    m_findDock->setAllowedAreas(Qt::BottomDockWidgetArea | Qt::TopDockWidgetArea);
    m_findPanel = new FindPanel(m_findDock);
    m_findDock->setWidget(m_findPanel);
    m_findDock->hide();
    addDockWidget(Qt::BottomDockWidgetArea, m_findDock);

    connect(m_findPanel, &FindPanel::liveFilterChanged, this, [this](const NameFilter& filter) {
        if (m_activePanel != nullptr && !m_findPanelClearing)
        {
            m_activePanel->setNameFilter(filter);
        }
    });
    connect(m_findPanel, &FindPanel::resultActivated, this, &MainWindow::openSearchResult);
    connect(m_findPanel, &FindPanel::closeRequested, this, &MainWindow::hideFindPanel);
    connect(m_findPanel, &FindPanel::floatRequested, this, [this](bool floating) {
        if (m_findDock == nullptr)
        {
            return;
        }
        m_findDock->setFloating(floating);
        if (floating)
        {
            m_findDock->resize(1040, m_findPanel->sizeHint().height());
        }
    });
    connect(m_findPanel, &FindPanel::resultsVisibilityChanged, this, [this](bool visible) {
        if (m_findDock != nullptr && !m_findDock->isFloating() && visible)
        {
            resizeDocks({m_findDock}, {qMax(360, m_findPanel->sizeHint().height())}, Qt::Vertical);
        }
    });
    // Closing the dock with its title-bar button also drops the live filter
    // on the panels, exactly like Ctrl+F / Escape.
    connect(m_findDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible || m_findPanelClearing)
        {
            return;
        }
        m_findPanelClearing = true;
        for (PanelTabs* pane : m_panes)
        {
            if (pane == nullptr)
            {
                continue;
            }
            for (PanelWidget* panel : pane->panels())
            {
                if (panel != nullptr && !panel->nameFilter().isEmpty())
                {
                    panel->setNameFilter(NameFilter());
                }
            }
        }
        m_findPanelClearing = false;
    });
}

void MainWindow::showFindPanel()
{
    if (m_findDock == nullptr || m_findPanel == nullptr)
    {
        return;
    }
    if (m_activePanel != nullptr)
    {
        m_findPanel->setActivePanelPath(m_activePanel->currentPath());
        m_findPanel->ensureLocation(m_activePanel->currentPath());
        m_findPanel->syncNameFilter(m_activePanel->nameFilter());
    }
    const bool wasVisible = m_findDock->isVisible();
    m_findDock->show();
    m_findDock->raise();
    if (!m_findDock->isFloating() && !wasVisible)
    {
        resizeDocks({m_findDock}, {qMax(200, m_findPanel->sizeHint().height())}, Qt::Vertical);
    }
    m_findPanel->focusNameField();
}

void MainWindow::hideFindPanel()
{
    if (m_findDock == nullptr)
    {
        return;
    }
    m_findPanelClearing = true;
    for (PanelTabs* pane : m_panes)
    {
        if (pane == nullptr)
        {
            continue;
        }
        for (PanelWidget* panel : pane->panels())
        {
            if (panel != nullptr && !panel->nameFilter().isEmpty())
            {
                panel->setNameFilter(NameFilter());
            }
        }
    }
    if (m_findPanel != nullptr)
    {
        m_findPanel->syncNameFilter(NameFilter());
    }
    m_findDock->hide();
    m_findPanelClearing = false;
    if (m_activePanel != nullptr)
    {
        m_activePanel->focusView();
    }
}

void MainWindow::toggleFindPanel()
{
    if (m_findDock != nullptr && m_findDock->isVisible())
    {
        hideFindPanel();
    }
    else
    {
        showFindPanel();
    }
}

void MainWindow::openSearchResult(const QString& path)
{
    if (m_activePanel == nullptr || path.isEmpty())
    {
        return;
    }
    const QFileInfo info(path);
    if (info.isDir())
    {
        m_activePanel->navigateTo(info.absoluteFilePath());
        return;
    }
    const QString folder = info.absolutePath();
    if (QDir::cleanPath(m_activePanel->currentPath()).compare(QDir::cleanPath(folder), Qt::CaseInsensitive) == 0)
    {
        (void)m_activePanel->selectPaths({info.absoluteFilePath()}, false);
        m_activePanel->focusView();
        return;
    }
    m_activePanel->navigateTo(folder);
    m_activePanel->queueSelectPath(info.absoluteFilePath());
    m_activePanel->focusView();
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
    const QStringList paths = m_activePanel->selectedOrCursorPaths();
    if (paths.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    MultiRenameDialog dialog(paths, this);
    connect(&dialog, &MultiRenameDialog::renamed, this, [this] { refreshAllPanes(); });
    dialog.exec();
}

void MainWindow::createArchiveFromSelected()
{
    if (!m_activePanel)
    {
        return;
    }
    QStringList paths;
    for (const QString& path : m_activePanel->selectedPaths())
    {
        if (path.startsWith(QStringLiteral("archive://")) || win::isVfsPath(path))
        {
            continue; // archiving works on local files only
        }
        paths.append(path);
    }
    if (paths.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }

    QString suggestedBase = QStringLiteral("archive");
    if (paths.size() == 1 && QFileInfo(paths.first()).isDir())
    {
        suggestedBase = QFileInfo(paths.first()).fileName();
    }
    const QString suggested =
        QDir(m_activePanel->currentPath()).filePath(suggestedBase + QStringLiteral(".zip"));

    ArchiveDialog dialog(suggested, this);
    if (dialog.exec() != QDialog::Accepted)
    {
        return;
    }
    const QString target = dialog.archivePath();
    const CreateArchiveOptions options = dialog.options();

    auto* progress = new QProgressDialog(tr("Creating archive..."), {}, 0, 0, this);
    progress->setWindowModality(Qt::WindowModal);
    progress->setMinimumDuration(0);
    progress->setCancelButton(nullptr);
    progress->show();

    auto* watcher = new QFutureWatcher<std::expected<void, QString>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, progress, target] {
        const std::expected<void, QString> result = watcher->result();
        watcher->deleteLater();
        progress->deleteLater();
        if (!result)
        {
            QMessageBox::warning(this, tr("Create Archive"), result.error());
            return;
        }
        statusBar()->showMessage(tr("Archive created: %1").arg(QFileInfo(target).fileName()), 4000);
        refreshAllPanes();
    });
    watcher->setFuture(QtConcurrent::run(
        [target, paths, options] { return ArchiveProvider::createArchive(target, paths, options); }));
}

void MainWindow::addSelectedToCollection()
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

    QStringList choices;
    for (const FileCollectionDef& definition : loadCollections())
    {
        choices.append(definition.name);
    }
    const QString newEntry = tr("<New collection...>");
    choices.append(newEntry);

    bool accepted = false;
    const QString chosen = QInputDialog::getItem(this, tr("Add to Collection"),
                                                 tr("Collection:"), choices, 0, false, &accepted);
    if (!accepted || chosen.isEmpty())
    {
        return;
    }

    QString name = chosen;
    if (chosen == newEntry)
    {
        name = QInputDialog::getText(this, tr("New Collection"), tr("Name:"), QLineEdit::Normal, {},
                                      &accepted)
                   .trimmed();
        if (!accepted || name.isEmpty())
        {
            return;
        }
    }

    if (addPathsToCollection(name, paths))
    {
        statusBar()->showMessage(tr("Added %1 item(s) to collection \"%2\"").arg(paths.size()).arg(name), 3000);
    }
}

namespace {

std::shared_ptr<ArchiveProvider> openArchiveWithPasswordPrompt(const QString& path, QWidget* parent)
{
    auto opened = ArchiveProvider::open(path);
    if (!opened)
    {
        if (const std::optional<QString> password = promptArchivePassword(path, parent))
        {
            opened = ArchiveProvider::open(path, *password);
        }
    }
    if (opened && (*opened)->info().anyEncrypted)
    {
        if (const std::optional<QString> password = promptArchivePassword(path, parent))
        {
            if (auto unlocked = ArchiveProvider::open(path, *password))
            {
                opened = unlocked;
            }
        }
    }
    return opened ? std::shared_ptr<ArchiveProvider>(*opened) : nullptr;
}

QString singleSelectedArchivePath(PanelWidget* panel)
{
    if (panel == nullptr)
    {
        return {};
    }
    const QStringList paths = panel->selectedPaths();
    if (paths.size() != 1 || !ArchiveProvider::isSupportedArchive(paths.first())
        || paths.first().startsWith(QStringLiteral("archive://")))
    {
        return {};
    }
    return paths.first();
}

} // namespace

void MainWindow::testSelectedArchive()
{
    const QString path = singleSelectedArchivePath(m_activePanel);
    if (path.isEmpty())
    {
        statusBar()->showMessage(tr("Select a single archive file first"), 3000);
        return;
    }
    std::shared_ptr<ArchiveProvider> provider = openArchiveWithPasswordPrompt(path, this);
    if (provider == nullptr)
    {
        QMessageBox::warning(this, tr("Test Archive"), tr("Could not open the archive."));
        return;
    }
    auto* progress = new QProgressDialog(tr("Testing archive..."), tr("Cancel"), 0, 0, this);
    progress->setWindowModality(Qt::WindowModal);
    progress->setMinimumDuration(0);
    auto cancelSource = std::make_shared<CancelSource>();
    connect(progress, &QProgressDialog::canceled, this, [cancelSource] { cancelSource->cancel(); });
    progress->show();

    auto* watcher = new QFutureWatcher<std::expected<void, QString>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, progress, provider] {
        const std::expected<void, QString> result = watcher->result();
        watcher->deleteLater();
        progress->deleteLater();
        if (!result)
        {
            QMessageBox::warning(this, tr("Test Archive"), tr("Archive test failed:\n%1").arg(result.error()));
            return;
        }
        QMessageBox::information(this, tr("Test Archive"),
                                 tr("Archive is intact (%1 entries).").arg(provider->info().entryCount));
    });
    watcher->setFuture(QtConcurrent::run([provider, token = cancelSource->token()] { return provider->verify(token); }));
}

void MainWindow::showArchiveProperties()
{
    const QString path = singleSelectedArchivePath(m_activePanel);
    if (path.isEmpty())
    {
        statusBar()->showMessage(tr("Select a single archive file first"), 3000);
        return;
    }
    std::shared_ptr<ArchiveProvider> provider = openArchiveWithPasswordPrompt(path, this);
    if (provider == nullptr)
    {
        QMessageBox::warning(this, tr("Archive Properties"), tr("Could not open the archive."));
        return;
    }
    const ArchiveInfo info = provider->info();
    const QString ratio = info.totalUncompressed > 0
                              ? QString::number(100.0 * static_cast<double>(info.totalCompressed)
                                                    / static_cast<double>(info.totalUncompressed), 'f', 1)
                                    + QStringLiteral(" %")
                              : tr("unknown");
    QMessageBox::information(this, tr("Archive Properties"),
                             tr("File: %1\nFormat: %2\nEntries: %3\nUncompressed: %4 bytes\nCompressed: %5 bytes\n"
                                "Compression ratio: %6\nEncrypted: %7")
                                 .arg(QDir::toNativeSeparators(path), info.format)
                                 .arg(info.entryCount)
                                 .arg(info.totalUncompressed)
                                 .arg(info.totalCompressed)
                                 .arg(ratio, info.anyEncrypted ? tr("yes") : tr("no")));
}

void MainWindow::replaceInArchiveSelected()
{
    if (!m_activePanel || !m_activePanel->isArchivePath())
    {
        statusBar()->showMessage(tr("Select a single file inside an archive first"), 3000);
        return;
    }
    const QStringList selected = m_activePanel->selectedPaths();
    if (selected.size() != 1)
    {
        statusBar()->showMessage(tr("Select a single file inside the archive"), 3000);
        return;
    }
    const ArchiveLocation location = parseArchivePath(selected.first());
    if (!location.isArchive || location.inner.isEmpty())
    {
        statusBar()->showMessage(tr("Select a file inside the archive, not the archive itself"), 3000);
        return;
    }
    const QString replacement = QFileDialog::getOpenFileName(
        this, tr("Replacement File"), QFileInfo(location.archiveFile).absolutePath());
    if (replacement.isEmpty())
    {
        return;
    }
    if (QMessageBox::question(this, tr("Replace in Archive"),
                              tr("Replace '%1' inside %2 with:\n%3\n\nThe archive will be rebuilt.")
                                  .arg(location.inner, QDir::toNativeSeparators(location.archiveFile),
                                       QDir::toNativeSeparators(replacement)))
        != QMessageBox::Yes)
    {
        return;
    }

    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Repacking Archive"));
    dialog->resize(480, 160);
    auto* statusLabel = new QLabel(tr("Repacking %1...").arg(QDir::toNativeSeparators(location.archiveFile)), dialog);
    auto* closeButton = new QPushButton(tr("Close"), dialog);
    closeButton->setAccessibleName(tr("Close"));
    closeButton->setEnabled(false);
    connect(closeButton, &QPushButton::clicked, dialog, &QDialog::close);
    auto* layout = new QVBoxLayout(dialog);
    layout->addWidget(statusLabel);
    layout->addWidget(closeButton);
    dialog->show();

    PanelWidget* panel = m_activePanel;
    auto* watcher = new QFutureWatcher<std::expected<void, QString>>(dialog);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, panel, location, statusLabel, closeButton] {
        const auto result = watcher->result();
        watcher->deleteLater();
        closeButton->setEnabled(true);
        if (!result)
        {
            statusLabel->setText(tr("Repacking failed"));
            QMessageBox::warning(this, tr("Replace in Archive"), result.error());
            return;
        }
        statusLabel->setText(tr("Done: %1 replaced inside %2")
                                 .arg(location.inner, QDir::toNativeSeparators(location.archiveFile)));
        if (panel != nullptr)
        {
            panel->invalidateArchiveCache();
            panel->refresh();
        }
    });
    watcher->setFuture(QtConcurrent::run([archiveFile = location.archiveFile, inner = location.inner, replacement] {
        return ArchiveProvider::repackArchiveEntry(archiveFile, inner, replacement);
    }));
}

namespace {

// ZIP/TAR/TAR.GZ/7Z are the formats ArchiveProvider can rewrite in place
// (see addFiles/deleteEntries/renameEntry in fpfs/ArchiveProvider.h). Other
// formats are still handed to fpfs at the archive root (external archivers
// with an "add" command append there); fpfs reports an explicit error for
// the rest.
bool isEditableArchiveFile(const QString& archivePath)
{
    const QString lower = QDir::fromNativeSeparators(archivePath).toLower();
    return lower.endsWith(QStringLiteral(".zip")) || lower.endsWith(QStringLiteral(".tar"))
           || lower.endsWith(QStringLiteral(".tar.gz")) || lower.endsWith(QStringLiteral(".tgz"))
           || lower.endsWith(QStringLiteral(".7z"));
}

// True when innerPath is an entry itself or an (implicit) directory with
// entries below it.
bool archiveHasEntry(const ArchiveProvider& provider, const QString& innerPath)
{
    const QString prefix = innerPath + u'/';
    for (const ArchiveEntry& entry : provider.entries())
    {
        if (entry.path == innerPath || entry.path.startsWith(prefix))
        {
            return true;
        }
    }
    return false;
}

// Like openArchiveWithPasswordPrompt above, but keeps the fpfs error so the
// caller can show it instead of a generic "could not open".
std::shared_ptr<ArchiveProvider> openArchiveWithPasswordPromptDetailed(const QString& path, QWidget* parent,
                                                                        QString* error)
{
    auto opened = ArchiveProvider::open(path);
    if (!opened)
    {
        const QString openError = opened.error();
        if (const std::optional<QString> password = promptArchivePassword(path, parent))
        {
            opened = ArchiveProvider::open(path, *password);
            if (!opened)
            {
                *error = opened.error();
                return nullptr;
            }
        }
        else
        {
            *error = openError;
            return nullptr;
        }
    }
    if ((*opened)->info().anyEncrypted)
    {
        if (const std::optional<QString> password = promptArchivePassword(path, parent))
        {
            if (auto unlocked = ArchiveProvider::open(path, *password))
            {
                opened = unlocked;
            }
        }
    }
    return *opened;
}

bool archiveOperationWasCancelled(const QString& error)
{
    return error.contains(QStringLiteral("cancel"), Qt::CaseInsensitive);
}

struct ArchiveExtractGroup
{
    QString archiveFile;
    QStringList inners;
    std::shared_ptr<ArchiveProvider> provider;
};

} // namespace

ArchiveEditProgressCallback MainWindow::makeArchiveProgressCallback(QProgressDialog* progress)
{
    const QPointer<QProgressDialog> guard(progress);
    return [guard](const ArchiveProgress& snapshot) {
        // The callback runs on a QtConcurrent worker and may outlive the
        // window. Marshal through the application object (which outlives
        // every window) and only touch the dialog if it still exists.
        QCoreApplication* app = QCoreApplication::instance();
        if (app == nullptr)
        {
            return;
        }
        QMetaObject::invokeMethod(
            app,
            [guard, snapshot] {
                if (guard == nullptr)
                {
                    return;
                }
                constexpr std::uint64_t kMaxInt = 2147483647ULL;
                if (snapshot.bytesTotal > 0)
                {
                    guard->setMaximum(static_cast<int>(std::min(snapshot.bytesTotal, kMaxInt)));
                    guard->setValue(static_cast<int>(std::min(snapshot.bytesDone, kMaxInt)));
                }
                else
                {
                    guard->setMaximum(0);
                }
                if (!snapshot.currentPath.isEmpty())
                {
                    guard->setLabelText(snapshot.currentPath);
                }
            },
            Qt::QueuedConnection);
    };
}

void MainWindow::runArchiveEditOperation(const QString& title, const QString& failureTitle,
                                         ArchiveEditOperation operation, std::function<void()> onSuccess)
{
    auto* progress = new QProgressDialog(title, tr("Cancel"), 0, 0, this);
    progress->setWindowModality(Qt::WindowModal);
    progress->setMinimumDuration(0);
    progress->setAutoClose(false);
    progress->setAutoReset(false);
    auto cancelSource = std::make_shared<CancelSource>();
    connect(progress, &QProgressDialog::canceled, this, [cancelSource] { cancelSource->cancel(); });
    progress->show();
    const ArchiveEditProgressCallback progressCallback = makeArchiveProgressCallback(progress);

    auto* watcher = new QFutureWatcher<std::expected<void, QString>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, progress, failureTitle, onSuccess] {
                const std::expected<void, QString> result = watcher->result();
                watcher->deleteLater();
                progress->deleteLater();
                if (!result)
                {
                    if (archiveOperationWasCancelled(result.error()))
                    {
                        statusBar()->showMessage(tr("Operation cancelled"), 3000);
                    }
                    else
                    {
                        QMessageBox::warning(this, failureTitle, result.error());
                    }
                    return;
                }
                if (onSuccess)
                {
                    onSuccess();
                }
            });
    watcher->setFuture(QtConcurrent::run([operation = std::move(operation), token = cancelSource->token(),
                                          progressCallback]() -> std::expected<void, QString> {
        return operation(token, progressCallback);
    }));
}

void MainWindow::refreshArchivePanelsForFile(const QString& archiveFile)
{
    const QString cleaned = QDir::cleanPath(archiveFile);
    for (PanelTabs* pane : m_panes)
    {
        if (pane == nullptr)
        {
            continue;
        }
        PanelWidget* panel = pane->currentPanel();
        if (panel == nullptr || !panel->isArchivePath())
        {
            continue;
        }
        const ArchiveLocation location = parseArchivePath(panel->currentPath());
        if (location.isArchive && QDir::cleanPath(location.archiveFile).compare(cleaned, Qt::CaseInsensitive) == 0)
        {
            // The cached provider still describes the pre-edit archive.
            panel->invalidateArchiveCache();
            panel->refresh();
        }
    }
}

void MainWindow::extractArchiveEntries(const QStringList& sources, const QString& targetDirectory)
{
    // Group by archive file (one panel lists exactly one archive, but stay
    // correct if a mixed selection ever reaches here).
    QStringList archiveFiles;
    QHash<QString, QStringList> innersByArchive;
    for (const QString& source : sources)
    {
        const ArchiveLocation location = parseArchivePath(source);
        if (!location.isArchive)
        {
            statusBar()->showMessage(tr("Select files inside an archive to extract"), 2500);
            return;
        }
        if (!archiveFiles.contains(location.archiveFile, Qt::CaseInsensitive))
        {
            archiveFiles.append(location.archiveFile);
        }
        innersByArchive[location.archiveFile].append(location.inner);
    }

    std::vector<ArchiveExtractGroup> groups;
    for (const QString& archiveFile : archiveFiles)
    {
        std::shared_ptr<ArchiveProvider> provider;
        // Prefer the panel's already-opened provider: it may hold the
        // password the user entered to browse the archive.
        for (PanelTabs* pane : m_panes)
        {
            if (provider != nullptr || pane == nullptr)
            {
                continue;
            }
            PanelWidget* panel = pane->currentPanel();
            if (panel == nullptr || !panel->isArchivePath())
            {
                continue;
            }
            const ArchiveLocation panelLocation = parseArchivePath(panel->currentPath());
            if (panelLocation.isArchive
                && QDir::cleanPath(panelLocation.archiveFile).compare(QDir::cleanPath(archiveFile),
                                                                      Qt::CaseInsensitive)
                       == 0)
            {
                provider = panel->currentArchiveProvider();
            }
        }
        if (provider == nullptr)
        {
            QString error;
            provider = openArchiveWithPasswordPromptDetailed(archiveFile, this, &error);
            if (provider == nullptr)
            {
                QMessageBox::warning(
                    this, tr("Extract Archive"),
                    tr("Could not open the archive %1:\n%2").arg(QDir::toNativeSeparators(archiveFile), error));
                return;
            }
        }
        groups.push_back({archiveFile, innersByArchive.value(archiveFile), provider});
    }

    auto* progress = new QProgressDialog(tr("Extracting archive..."), tr("Cancel"), 0, 0, this);
    progress->setWindowModality(Qt::WindowModal);
    progress->setMinimumDuration(0);
    progress->setAutoClose(false);
    progress->setAutoReset(false);
    auto cancelSource = std::make_shared<CancelSource>();
    connect(progress, &QProgressDialog::canceled, this, [cancelSource] { cancelSource->cancel(); });
    progress->show();
    const ArchiveEditProgressCallback progressCallback = makeArchiveProgressCallback(progress);

    // Undo journal of this extraction, collected on the worker thread and
    // handed to the operation queue once the future finishes, so Ctrl+Z can
    // remove what was extracted and restore what was overwritten.
    struct ExtractUndoJournal
    {
        QStringList createdTargets;
        QStringList createdDirectories;
        QList<UndoBackupRecord> backups;
    };
    auto undoJournal = std::make_shared<ExtractUndoJournal>();

    auto* watcher = new QFutureWatcher<std::expected<ExtractReport, QString>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, progress, targetDirectory, undoJournal, sources] {
                const auto result = watcher->result();
                watcher->deleteLater();
                progress->deleteLater();
                if (!undoJournal->createdTargets.isEmpty() || !undoJournal->createdDirectories.isEmpty()
                    || !undoJournal->backups.isEmpty())
                {
                    OperationRequest undoRequest;
                    undoRequest.type = OperationType::Extract;
                    undoRequest.sources = sources;
                    undoRequest.targetDirectory = targetDirectory;
                    m_queue->adoptUndoRecord(std::move(undoRequest), undoJournal->createdTargets,
                                             undoJournal->createdDirectories, undoJournal->backups);
                }
                if (!result)
                {
                    if (archiveOperationWasCancelled(result.error()))
                    {
                        statusBar()->showMessage(tr("Extraction cancelled"), 3000);
                    }
                    else
                    {
                        QMessageBox::warning(this, tr("Extract Archive"), result.error());
                    }
                    return;
                }
                const ExtractReport& report = *result;
                refreshAllPanes();
                statusBar()->showMessage(
                    tr("Extracted %n file(s) to %1", nullptr, static_cast<int>(report.filesExtracted))
                        .arg(QDir::toNativeSeparators(targetDirectory)),
                    4000);
                if (report.warnings.empty() && report.skippedPaths.isEmpty())
                {
                    return;
                }
                // Never drop entries silently: list every warning and skip.
                QStringList lines;
                QStringList warnedPaths;
                for (const ArchiveWarning& warning : report.warnings)
                {
                    const QString line = warning.path.isEmpty()
                                             ? warning.reason
                                             : tr("%1: %2").arg(warning.path, warning.reason);
                    if (!lines.contains(line))
                    {
                        lines.append(line);
                    }
                    if (!warning.path.isEmpty() && !warnedPaths.contains(warning.path))
                    {
                        warnedPaths.append(warning.path);
                    }
                }
                const qsizetype warningCount = lines.size();
                for (const QString& skipped : report.skippedPaths)
                {
                    if (!warnedPaths.contains(skipped))
                    {
                        lines.append(tr("Skipped: %1").arg(skipped));
                    }
                }
                QDialog dialog(this);
                dialog.setWindowTitle(tr("Extraction Warnings"));
                dialog.setModal(true);
                auto* summary =
                    new QLabel(tr("Extraction finished with %1 warning(s) and %2 skipped item(s). "
                                   "Everything else was extracted to:\n%3")
                                   .arg(warningCount)
                                   .arg(report.skippedPaths.size())
                                   .arg(QDir::toNativeSeparators(targetDirectory)),
                               &dialog);
                summary->setWordWrap(true);
                auto* edit = new QPlainTextEdit(lines.join(u'\n'), &dialog);
                edit->setReadOnly(true);
                auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
                connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::accept);
                auto* layout = new QVBoxLayout(&dialog);
                layout->addWidget(summary);
                layout->addWidget(edit, 1);
                layout->addWidget(buttons);
                dialog.resize(560, 340);
                dialog.exec();
            });
    watcher->setFuture(QtConcurrent::run(
        [groups = std::move(groups), targetDirectory, token = cancelSource->token(), progressCallback,
         undoJournal]() -> std::expected<ExtractReport, QString> {
            ExtractReport total;
            for (const ArchiveExtractGroup& group : groups)
            {
                for (const QString& inner : group.inners)
                {
                    if (token.isCancelled())
                    {
                        return std::unexpected(QStringLiteral("Extraction cancelled"));
                    }
                    ExtractOptions options;
                    options.cancel = token;
                    options.progress = progressCallback;
                    options.journal = [undoJournal](const ExtractJournalEntry& entry) {
                        switch (entry.kind)
                        {
                        case ExtractJournalEntry::Kind::Created:
                            if (entry.isDirectory)
                            {
                                undoJournal->createdDirectories.append(entry.path);
                            }
                            else
                            {
                                undoJournal->createdTargets.append(entry.path);
                            }
                            break;
                        case ExtractJournalEntry::Kind::Replaced:
                            undoJournal->backups.append(UndoBackupRecord{entry.path, entry.backupPath});
                            break;
                        case ExtractJournalEntry::Kind::Restored:
                            for (qsizetype index = undoJournal->backups.size() - 1; index >= 0; --index)
                            {
                                if (undoJournal->backups.at(index).originalPath == entry.path)
                                {
                                    undoJournal->backups.removeAt(index);
                                    break;
                                }
                            }
                            break;
                        }
                    };
                    auto extracted = group.provider->extractWithReport(inner, targetDirectory, options);
                    if (!extracted)
                    {
                        return std::unexpected(extracted.error());
                    }
                    total.warnings.insert(total.warnings.end(), extracted->warnings.cbegin(),
                                          extracted->warnings.cend());
                    total.skippedPaths.append(extracted->skippedPaths);
                    total.entriesSkipped += extracted->entriesSkipped;
                    total.entriesReplaced += extracted->entriesReplaced;
                    total.filesExtracted += extracted->filesExtracted;
                    total.directoriesCreated += extracted->directoriesCreated;
                    total.symlinksCreated += extracted->symlinksCreated;
                    total.hardlinksCreated += extracted->hardlinksCreated;
                    total.bytesWritten += extracted->bytesWritten;
                }
            }
            return total;
        }));
}

void MainWindow::addLocalFilesToArchive(const QStringList& sources, const QString& targetDirectory, bool moveSources)
{
    const ArchiveLocation location = parseArchivePath(targetDirectory);
    if (!location.isArchive || location.archiveFile.isEmpty())
    {
        statusBar()->showMessage(tr("Cannot copy or move files into an archive"), 2500);
        return;
    }
    const QString archiveFile = QDir::cleanPath(location.archiveFile);

    QStringList localSources;
    for (const QString& source : sources)
    {
        if (source.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive) || win::isVfsPath(source)
            || isVirtualFolderPath(source))
        {
            QMessageBox::warning(this, tr("Add to Archive"),
                                 tr("Only local files can be added to an archive:\n%1").arg(source));
            return;
        }
        const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(source));
        const QFileInfo info(cleaned);
        if (!info.exists())
        {
            QMessageBox::warning(this, tr("Add to Archive"),
                                 tr("Source does not exist:\n%1").arg(QDir::toNativeSeparators(cleaned)));
            return;
        }
        if (cleaned.compare(archiveFile, Qt::CaseInsensitive) == 0
            || (info.isDir()
                && archiveFile.startsWith(cleaned.endsWith(u'/') ? cleaned : cleaned + u'/',
                                          Qt::CaseInsensitive)))
        {
            QMessageBox::warning(
                this, tr("Add to Archive"),
                tr("Cannot add a folder that contains the archive itself:\n%1").arg(QDir::toNativeSeparators(cleaned)));
            return;
        }
        localSources.append(cleaned);
    }
    if (localSources.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    // addFiles stores each source by file name at the archive root, so two
    // same-named sources would overwrite each other in the rewrite staging.
    QStringList seenNames;
    for (const QString& source : localSources)
    {
        const QString name = QFileInfo(source).fileName();
        if (seenNames.contains(name, Qt::CaseInsensitive))
        {
            QMessageBox::warning(
                this, tr("Add to Archive"),
                tr("Two selected items share the name \"%1\"; adding both would overwrite one inside the archive.")
                    .arg(name));
            return;
        }
        seenNames.append(name);
    }

    QString inner = QDir::cleanPath(location.inner);
    if (inner == QStringLiteral("."))
    {
        inner.clear();
    }
    inner.replace(u'\\', u'/');
    const QStringList innerParts = inner.split(u'/', Qt::SkipEmptyParts);
    inner = innerParts.join(u'/');
    if (!inner.isEmpty())
    {
        // addFiles has no destination-folder parameter: files land at the
        // archive root and are then renamed into the browsed subfolder
        // (renameEntry). That two-step rewrite is only safe for formats
        // fpfs can rewrite, and only when neither the root slot nor the
        // destination slot is taken (addFiles would otherwise replace the
        // root entry silently).
        if (!isEditableArchiveFile(archiveFile))
        {
            QMessageBox::warning(
                this, tr("Add to Archive"),
                tr("Adding files into a folder inside %1 is not supported. Open the archive "
                   "root to add files there instead; subfolders work for ZIP, TAR, TAR.GZ and 7Z archives.")
                    .arg(QFileInfo(archiveFile).fileName()));
            return;
        }
        std::shared_ptr<ArchiveProvider> provider;
        for (PanelTabs* pane : m_panes)
        {
            if (provider != nullptr || pane == nullptr)
            {
                continue;
            }
            PanelWidget* panel = pane->currentPanel();
            if (panel == nullptr || !panel->isArchivePath())
            {
                continue;
            }
            const ArchiveLocation panelLocation = parseArchivePath(panel->currentPath());
            if (panelLocation.isArchive
                && QDir::cleanPath(panelLocation.archiveFile).compare(archiveFile, Qt::CaseInsensitive) == 0)
            {
                provider = panel->currentArchiveProvider();
            }
        }
        if (provider == nullptr)
        {
            auto opened = ArchiveProvider::open(archiveFile);
            if (!opened)
            {
                QMessageBox::warning(this, tr("Add to Archive"), opened.error());
                return;
            }
            provider = *opened;
        }
        if (provider->info().anyEncrypted)
        {
            QMessageBox::warning(this, tr("Add to Archive"),
                                 tr("Editing encrypted archives is not supported: %1")
                                     .arg(QDir::toNativeSeparators(archiveFile)));
            return;
        }
        if (provider->info().isMultiVolume)
        {
            QMessageBox::warning(this, tr("Add to Archive"),
                                 tr("Editing multi-volume archives is not supported: %1")
                                     .arg(QDir::toNativeSeparators(archiveFile)));
            return;
        }
        for (const QString& source : localSources)
        {
            const QString name = QFileInfo(source).fileName();
            const QString destination = inner + u'/' + name;
            if (archiveHasEntry(*provider, destination))
            {
                QMessageBox::warning(this, tr("Add to Archive"),
                                     tr("\"%1\" already exists in that folder inside the archive.").arg(name));
                return;
            }
            if (archiveHasEntry(*provider, name))
            {
                QMessageBox::warning(this, tr("Add to Archive"),
                                     tr("An entry named \"%1\" already exists at the archive root; adding it "
                                        "into a subfolder would overwrite that entry.")
                                         .arg(name));
                return;
            }
        }
    }

    runArchiveEditOperation(
        moveSources ? tr("Moving files into archive...") : tr("Adding files to archive..."), tr("Add to Archive"),
        [archiveFile, localSources, inner](const CancelToken& token,
                                           const ArchiveEditProgressCallback& progressCallback)
            -> std::expected<void, QString> {
            auto added = ArchiveProvider::addFiles(archiveFile, localSources, token, progressCallback);
            if (!added)
            {
                return added;
            }
            if (inner.isEmpty())
            {
                return {};
            }
            for (const QString& source : localSources)
            {
                const QString name = QFileInfo(source).fileName();
                const QString destination = inner + u'/' + name;
                auto renamed = ArchiveProvider::renameEntry(archiveFile, name, destination, token, progressCallback);
                if (!renamed)
                {
                    return std::unexpected(
                        QStringLiteral("Added to the archive root but could not move '%1' into '%2': %3")
                            .arg(name, destination, renamed.error()));
                }
            }
            return {};
        },
        [this, archiveFile, localSources, moveSources] {
            refreshArchivePanelsForFile(archiveFile);
            statusBar()->showMessage(
                moveSources
                    ? tr("Moved %n item(s) into the archive", nullptr, static_cast<int>(localSources.size()))
                    : tr("Added %n item(s) to the archive", nullptr, static_cast<int>(localSources.size())),
                3000);
            if (moveSources)
            {
                // The move is complete inside the archive; remove the local
                // originals through the normal operation queue (its finish
                // also refreshes the panels).
                OperationRequest request;
                request.type = OperationType::Delete;
                request.sources = localSources;
                m_queue->enqueue(std::move(request));
            }
        });
}

void MainWindow::addFilesToCurrentArchive()
{
    if (!m_activePanel || !m_activePanel->isArchivePath())
    {
        statusBar()->showMessage(tr("Open an archive first, then add files to it"), 2500);
        return;
    }
    const ArchiveLocation location = parseArchivePath(m_activePanel->currentPath());
    if (!location.isArchive)
    {
        statusBar()->showMessage(tr("Open an archive first, then add files to it"), 2500);
        return;
    }
    const QStringList files = QFileDialog::getOpenFileNames(
        this, tr("Add files to archive"), QFileInfo(location.archiveFile).absolutePath());
    if (files.isEmpty())
    {
        return;
    }
    addLocalFilesToArchive(files, m_activePanel->currentPath(), false);
}

void MainWindow::deleteSelectedFromArchive()
{
    if (!m_activePanel || !m_activePanel->isArchivePath())
    {
        statusBar()->showMessage(tr("Delete from Archive needs an open archive panel"), 2500);
        return;
    }
    const QStringList selected = m_activePanel->selectedPaths();
    if (selected.isEmpty())
    {
        statusBar()->showMessage(tr("Nothing selected"), 2000);
        return;
    }
    QString archiveFile;
    QStringList inners;
    for (const QString& path : selected)
    {
        const ArchiveLocation location = parseArchivePath(path);
        if (!location.isArchive || location.inner.isEmpty())
        {
            statusBar()->showMessage(tr("Select items inside the archive to delete"), 2500);
            return;
        }
        if (archiveFile.isEmpty())
        {
            archiveFile = location.archiveFile;
        }
        else if (QDir::cleanPath(location.archiveFile).compare(QDir::cleanPath(archiveFile),
                                                               Qt::CaseInsensitive)
                 != 0)
        {
            statusBar()->showMessage(tr("Select items from a single archive"), 2500);
            return;
        }
        inners.append(location.inner);
    }
    const QString cleanedArchive = QDir::cleanPath(archiveFile);
    if (QMessageBox::question(this, tr("Delete from Archive"),
                              tr("Delete %n item(s) from %1?\nThe archive will be rebuilt; this cannot be undone.",
                                 nullptr, static_cast<int>(inners.size()))
                                  .arg(QDir::toNativeSeparators(cleanedArchive)),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
        != QMessageBox::Yes)
    {
        return;
    }
    runArchiveEditOperation(
        tr("Deleting from archive..."), tr("Delete from Archive"),
        [cleanedArchive, inners](const CancelToken& token,
                                 const ArchiveEditProgressCallback& progressCallback)
            -> std::expected<void, QString> {
            return ArchiveProvider::deleteEntries(cleanedArchive, inners, token, progressCallback);
        },
        [this, cleanedArchive, inners] {
            refreshArchivePanelsForFile(cleanedArchive);
            statusBar()->showMessage(
                tr("Deleted %n item(s) from the archive", nullptr, static_cast<int>(inners.size())), 3000);
        });
}

void MainWindow::renameSelectedInArchive()
{
    if (!m_activePanel || !m_activePanel->isArchivePath())
    {
        statusBar()->showMessage(tr("Rename in Archive needs an open archive panel"), 2500);
        return;
    }
    const QStringList selected = m_activePanel->selectedPaths();
    if (selected.size() != 1)
    {
        statusBar()->showMessage(tr("Select exactly one item to rename"), 2000);
        return;
    }
    const ArchiveLocation location = parseArchivePath(selected.first());
    if (!location.isArchive || location.inner.isEmpty())
    {
        statusBar()->showMessage(tr("Select an item inside the archive to rename"), 2500);
        return;
    }
    const QString currentName = location.inner.section(u'/', -1);
    bool accepted = false;
    const QString newName = QInputDialog::getText(this, tr("Rename in Archive"), tr("New name:"), QLineEdit::Normal,
                                                  currentName, &accepted)
                                .trimmed();
    if (!accepted || newName.isEmpty() || newName == currentName)
    {
        return;
    }
    if (newName.contains(u'/') || newName.contains(u'\\') || newName == QStringLiteral(".")
        || newName == QStringLiteral(".."))
    {
        QMessageBox::warning(this, tr("Rename in Archive"),
                             tr("The new name must not contain path separators."));
        return;
    }
    const qsizetype slash = location.inner.lastIndexOf(u'/');
    const QString newInner = slash < 0 ? newName : location.inner.left(slash) + u'/' + newName;
    const QString archiveFile = QDir::cleanPath(location.archiveFile);
    const QString oldInner = location.inner;
    runArchiveEditOperation(
        tr("Renaming inside archive..."), tr("Rename in Archive"),
        [archiveFile, oldInner, newInner](const CancelToken& token,
                                          const ArchiveEditProgressCallback& progressCallback)
            -> std::expected<void, QString> {
            return ArchiveProvider::renameEntry(archiveFile, oldInner, newInner, token, progressCallback);
        },
        [this, archiveFile, oldInner, newInner] {
            refreshArchivePanelsForFile(archiveFile);
            statusBar()->showMessage(
                tr("Renamed '%1' to '%2' inside the archive").arg(oldInner, newInner), 3000);
        });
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
    connect(dialog, &DiskAnalyzerDialog::recycleRequested, this, [this](const QStringList& paths) {
        OperationRequest request;
        request.type = OperationType::Recycle;
        request.sources = paths;
        m_queue->enqueue(std::move(request));
    });
    connect(dialog, &DiskAnalyzerDialog::terminalRequested, this, [this](const QString& directory) {
        openTerminalIn(directory);
    });
    connect(dialog, &DiskAnalyzerDialog::gitBashRequested, this, [this](const QString& directory) {
        openGitBashIn(directory);
    });
    dialog->show();
}

namespace {

QString localPanelPathOrHome(PanelWidget* panel)
{
    if (panel != nullptr && !panel->isArchivePath() && !win::isVfsPath(panel->currentPath()))
    {
        return panel->currentPath();
    }
    return QDir::homePath();
}

} // namespace

void MainWindow::openDiskTools()
{
    auto* dialog = new DiskToolsDialog(localPanelPathOrHome(m_activePanel), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &DiskToolsDialog::openPathRequested, this, [this](const QString& path) {
        if (m_activePanel != nullptr)
        {
            m_activePanel->navigateTo(path);
        }
    });
    dialog->show();
}

void MainWindow::openFolderIntelligence()
{
    auto* dialog = new FolderIntelligenceDialog(localPanelPathOrHome(m_activePanel), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &FolderIntelligenceDialog::openPathRequested, this, [this](const QString& path) {
        if (m_activePanel != nullptr)
        {
            m_activePanel->navigateTo(path);
        }
    });
    dialog->show();
}

namespace {

QHash<QString, QString> toolbarActionCategories()
{
    QHash<QString, QString> categories;
    const auto add = [&categories](const char* category, std::initializer_list<const char*> ids) {
        for (const char* id : ids)
        {
            categories.insert(QString::fromLatin1(id), QString::fromLatin1(category));
        }
    };
    add("Navigation", {"back", "forward", "up", "refresh", "address", "driveLeft", "driveRight", "pastePath",
                      "orientation", "columnMode", "fourPanes", "focusCommandLine", "goToPath"});
    add("File Operations", {"copy", "copyMultiple", "move", "delete", "duplicate", "newFolder", "newFile", "rename",
                            "permanentDelete", "createArchive", "testArchive", "archiveProperties", "replaceInArchive",
                            "addFilesToArchive", "deleteFromArchive", "renameInArchive", "export", "wipe", "split",
                            "combine"});
    add("Clipboard", {"copyfiles", "cutfiles", "pastefiles", "copyPath", "copyNames", "copyBaseNames"});
    add("Selection", {"selectAll", "selectMask", "selectRegex", "invertSelection"});
    add("View", {"view", "toggleViewer", "zoomIn", "zoomOut", "zoomReset", "fullScreen", "compact",
                 "fileColors"});
    add("Tools", {"find", "multiRename", "hashDialog", "diskAnalyzer", "compareDirs", "developerTools",
                  "diskTools", "folderIntelligence", "sync", "gitHistory", "gitPull", "gitPush", "perfMonitor", "treeExport",
                  "compareFiles", "locking", "streams", "commandPalette", "terminal", "embeddedTerminal"});
    add("Configuration", {"settings", "profiles", "customizeToolbars", "indexFiles", "folderSizes"});
    add("Window", {"quit", "newWindow", "about", "keyboardShortcuts"});
    add("User", {"userMenu", "addToCollection", "saveWorkspace", "undo", "redo", "history", "attributes", "runas",
                 "shortcut", "createSymlink", "createJunction", "createHardLink", "openWith", "properties"});
    return categories;
}

} // namespace

void MainWindow::customizeToolbars()
{
    if (auto* existing = findChild<ToolbarEditorDialog*>())
    {
        existing->show();
        existing->raise();
        existing->activateWindow();
        return;
    }
    QStringList knownIds = m_toolbarActions.keys();
    std::sort(knownIds.begin(), knownIds.end());
    auto* dialog = new ToolbarEditorDialog(knownIds, this, toolbarActionCategories());
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowModality(Qt::NonModal);
    dialog->setContextProvider([this] {
        return placeholderContextForPanel(m_activePanel.data(),
                                          m_activePanel != nullptr ? m_activePanel->selectedPaths() : QStringList{});
    });
    connect(dialog, &ToolbarEditorDialog::changed, this, [this] {
        if (m_toolbarHost != nullptr)
        {
            const QList<ToolbarDef> defs = ToolbarDefinitions::load();
            m_toolbarHost->rebuild(this, defs);
            refreshMiddleBar(defs);
        }
    });
    connect(dialog, &ToolbarEditorDialog::previewChanged, this,
            [this](const QList<ToolbarDef>& defs) {
                QTimer::singleShot(0, this, [this, defs] {
                    if (m_toolbarHost != nullptr)
                    {
                        m_toolbarHost->rebuild(this, defs);
                        refreshMiddleBar(defs);
                        fixMiddleSplitter();
                    }
                });
            });
    connect(dialog, &QDialog::rejected, this, [this] {
        if (m_toolbarHost == nullptr)
        {
            return;
        }
        // Cancelled: revert the live preview from the saved file.
        const QList<ToolbarDef> defs = ToolbarDefinitions::load();
        m_toolbarHost->rebuild(this, defs);
        refreshMiddleBar(defs);
        fixMiddleSplitter();
    });
    dialog->show();
}

void MainWindow::openSyncDialog()
{
    PanelWidget* left = m_panes[0] != nullptr ? m_panes[0]->currentPanel() : nullptr;
    PanelWidget* right = m_panes[1] != nullptr ? m_panes[1]->currentPanel() : nullptr;
    if (right == nullptr)
    {
        right = otherPanel();
    }
    auto* dialog = new SyncDialog(localPanelPathOrHome(left), localPanelPathOrHome(right), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &SyncDialog::changed, this, [this] { refreshAllPanes(); });
    dialog->show();
}

void MainWindow::openGitHistory()
{
    auto* dialog = new GitHistoryDialog(localPanelPathOrHome(m_activePanel), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
}

void MainWindow::gitPull()
{
    runGitCommand({QStringLiteral("pull")}, tr("Git Pull"));
}

void MainWindow::gitPush()
{
    runGitCommand({QStringLiteral("push")}, tr("Git Push"));
}

void MainWindow::runGitCommand(const QStringList& arguments, const QString& title)
{
    if (m_activePanel == nullptr)
    {
        return;
    }
    const QString currentPath = m_activePanel->currentPath();
    if (m_activePanel->isArchivePath() || win::isVfsPath(currentPath))
    {
        statusBar()->showMessage(tr("Git commands need a local folder"), 2500);
        return;
    }
    const QString directory = currentPath;
    const QString gitExecutable = QStandardPaths::findExecutable(QStringLiteral("git"));

    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(title);
    dialog->resize(640, 420);
    auto* statusLabel = new QLabel(tr("Running git %1...").arg(arguments.join(u' ')), dialog);
    auto* outputEdit = new QPlainTextEdit(dialog);
    outputEdit->setReadOnly(true);
    outputEdit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    auto* closeButton = new QPushButton(tr("Close"), dialog);
    closeButton->setAccessibleName(tr("Close"));
    closeButton->setEnabled(false);
    connect(closeButton, &QPushButton::clicked, dialog, &QDialog::close);
    auto* layout = new QVBoxLayout(dialog);
    layout->addWidget(statusLabel);
    layout->addWidget(outputEdit, 1);
    layout->addWidget(closeButton);
    dialog->show();

    if (gitExecutable.isEmpty())
    {
        outputEdit->setPlainText(tr("git executable not found on PATH."));
        statusLabel->setText(tr("Git is not available"));
        closeButton->setEnabled(true);
        return;
    }

    auto* watcher = new QFutureWatcher<QPair<int, QString>>(dialog);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, outputEdit, statusLabel, closeButton] {
        const QPair<int, QString> result = watcher->result();
        watcher->deleteLater();
        outputEdit->setPlainText(result.second.trimmed().isEmpty()
                                     ? tr("(no output)")
                                     : result.second.trimmed());
        statusLabel->setText(result.first == 0 ? tr("Finished successfully")
                                               : tr("git exited with code %1").arg(result.first));
        closeButton->setEnabled(true);
        if (result.first == 0)
        {
            refreshAllPanes();
        }
    });
    watcher->setFuture(QtConcurrent::run([gitExecutable, directory, arguments]() -> QPair<int, QString> {
        QProcess process;
        process.setProgram(gitExecutable);
        process.setArguments(QStringList{QStringLiteral("-C"), directory} + arguments);
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.start();
        if (!process.waitForFinished(120000))
        {
            return {-1, QStringLiteral("Timed out after 120 seconds.\n")
                            + QString::fromUtf8(process.readAll())};
        }
        return {process.exitCode(), QString::fromUtf8(process.readAll())};
    }));
}

void MainWindow::openPerfMonitor()
{
    auto* dialog = new PerfMonitorDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
}

void MainWindow::openTreeExport()
{
    auto* dialog = new TreeExportDialog(localPanelPathOrHome(m_activePanel), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
}

void MainWindow::createLinkSelected(int kind)
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedPaths();
    if (paths.size() != 1)
    {
        statusBar()->showMessage(tr("Select exactly one item"), 2000);
        return;
    }
    const QString targetPath = paths.first();
    if (win::isVfsPath(targetPath) || targetPath.startsWith(QStringLiteral("archive://")))
    {
        statusBar()->showMessage(tr("Links can only be created for local files"), 2500);
        return;
    }
    const QFileInfo info(targetPath);
    const bool isDirectory = info.isDir();
    if (kind == 1 && !isDirectory)
    {
        statusBar()->showMessage(tr("Junctions can only point to folders"), 2500);
        return;
    }
    if (kind == 2 && isDirectory)
    {
        statusBar()->showMessage(tr("Hard links cannot point to folders"), 2500);
        return;
    }

    bool accepted = false;
    const QString defaultName = info.fileName()
                                  + (kind == 2 ? QStringLiteral(" - hardlink") : QStringLiteral(" - link"));
    const QString entered = QInputDialog::getText(this, tr("Create Link"), tr("Link name:"),
                                                  QLineEdit::Normal, defaultName, &accepted)
                                .trimmed();
    if (!accepted || entered.isEmpty())
    {
        return;
    }
    const QString linkPath = QFileInfo(entered).isAbsolute() ? entered : info.absolutePath() + u'/' + entered;
    if (QFileInfo::exists(linkPath))
    {
        QMessageBox::warning(this, tr("Create Link"), tr("A file or folder with that name already exists."));
        return;
    }

    const std::expected<void, QString> result =
        kind == 0 ? win::createSymlink(linkPath, targetPath, isDirectory)
        : kind == 1 ? win::createJunction(linkPath, targetPath)
                    : win::createHardLink(linkPath, targetPath);
    if (!result)
    {
        QMessageBox::warning(this, tr("Create Link"), result.error());
        return;
    }
    statusBar()->showMessage(tr("Link created"), 2500);
    refreshAllPanes();
}

void MainWindow::createSymlinkSelected()
{
    createLinkSelected(0);
}

void MainWindow::createJunctionSelected()
{
    createLinkSelected(1);
}

void MainWindow::createHardLinkSelected()
{
    createLinkSelected(2);
}

void MainWindow::showLockingProcesses()
{
    if (!m_activePanel)
    {
        return;
    }
    const QStringList paths = m_activePanel->selectedPaths();
    if (paths.size() != 1 || win::isVfsPath(paths.first())
        || paths.first().startsWith(QStringLiteral("archive://")) || QFileInfo(paths.first()).isDir())
    {
        statusBar()->showMessage(tr("Select exactly one local file"), 2000);
        return;
    }
    const QString path = paths.first();
    auto* watcher = new QFutureWatcher<std::expected<QList<win::LockingProcess>, QString>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, path] {
        const auto result = watcher->result();
        watcher->deleteLater();
        if (!result)
        {
            QMessageBox::warning(this, tr("Locking Processes"), result.error());
            return;
        }
        if (result->isEmpty())
        {
            QMessageBox::information(this, tr("Locking Processes"),
                                     tr("No process is locking this file:\n%1").arg(QDir::toNativeSeparators(path)));
            return;
        }
        QStringList lines;
        for (const win::LockingProcess& process : *result)
        {
            lines.append(tr("PID %1: %2 (%3) - %4")
                             .arg(process.pid)
                             .arg(process.name, process.appType, process.status));
        }
        QMessageBox::information(this, tr("Locking Processes"),
                                 tr("Processes locking %1:\n\n%2")
                                     .arg(QDir::toNativeSeparators(path), lines.join(u'\n')));
    });
    watcher->setFuture(QtConcurrent::run([path] { return win::processesLockingFile(path); }));
}

void MainWindow::sendToSelected(const QString& sendToPath)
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
    QStringList quoted;
    for (const QString& path : paths)
    {
        quoted.append(QStringLiteral("\"%1\"").arg(QDir::toNativeSeparators(path)));
    }
    const std::wstring parameters = quoted.join(u' ').toStdWString();
    const HINSTANCE executed = ShellExecuteW(reinterpret_cast<HWND>(winId()), L"open",
                                             reinterpret_cast<LPCWSTR>(sendToPath.toStdWString().c_str()),
                                             parameters.c_str(), nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<quintptr>(executed) <= 32)
    {
        QMessageBox::warning(this, tr("Send to"), tr("Could not invoke the Send To item (error %1).")
                                                       .arg(reinterpret_cast<quintptr>(executed)));
        return;
    }
    statusBar()->showMessage(tr("Sent to %1").arg(QFileInfo(sendToPath).completeBaseName()), 2500);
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

    // Snapshot the whole journal before retiring the operation. Unlike the
    // old implementation this does not discard the rest of the queue, so
    // Ctrl+Z can unwind several operations in a row.
    const QStringList createdTargets = operation->undoCreatedTargets();
    const QList<QPair<QString, QString>> movedPairs = operation->undoMovedPairs();
    const QStringList createdDirectories = operation->undoCreatedDirectories();
    const QList<UndoRecycleRecord> recycleRecords = operation->undoRecycleRecords();
    const QList<UndoAttributeRecord> attributeRecords = operation->undoAttributeRecords();
    const QList<UndoBackupRecord> backupRecords = operation->undoBackupRecords();
    const OperationRequest originalRequest = operation->request();
    operation->markUndoConsumed();
    // The original request stays redoable until a fresh operation branches.
    m_queue->pushRedo(originalRequest);

    bool queuedInverse = false;

    // Restore entries that operations replaced (extract/split/combine
    // overwrites) before anything is recycled. The target path is protected
    // even when the restore fails: recycling it would leave neither the new
    // nor the old content.
    QSet<QString> restoredBackupPaths;
    for (auto it = backupRecords.crbegin(); it != backupRecords.crend(); ++it)
    {
        QString error;
        const UndoBackupResult result = restoreUndoBackup(*it, &error);
        restoredBackupPaths.insert(QDir::cleanPath(it->originalPath));
        if (result != UndoBackupResult::Restored && !error.isEmpty())
        {
            statusBar()->showMessage(tr("Undo could not restore %1: %2").arg(it->originalPath, error), 5000);
        }
    }

    // Inverse of a recycle: restore the items from the Recycle Bin. Done on a
    // worker thread, the shell calls can take a moment.
    if (!recycleRecords.isEmpty())
    {
        statusBar()->showMessage(tr("Restoring from Recycle Bin..."), 3000);
        auto* watcher = new QFutureWatcher<QString>(this);
        connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
            const QString error = watcher->result();
            watcher->deleteLater();
            if (!error.isEmpty())
            {
                QMessageBox::warning(this, tr("Undo"), tr("Could not restore from the Recycle Bin:\n%1").arg(error));
            }
            else
            {
                statusBar()->showMessage(tr("Restored from Recycle Bin"), 3000);
            }
            refreshAllPanes();
        });
        watcher->setFuture(QtConcurrent::run([recycleRecords]() -> QString {
            QStringList parsingNames;
            QStringList originalPaths;
            for (const UndoRecycleRecord& record : recycleRecords)
            {
                if (!record.parsingName.isEmpty())
                {
                    parsingNames.append(record.parsingName);
                }
                else if (!record.originalPath.isEmpty())
                {
                    originalPaths.append(record.originalPath);
                }
            }
            if (!originalPaths.isEmpty())
            {
                const auto items = win::listRecycleBinItems();
                if (items.has_value())
                {
                    // Match by original path, newest deletion first.
                    QList<win::RecycledItem> sorted = items.value();
                    std::sort(sorted.begin(), sorted.end(),
                              [](const win::RecycledItem& a, const win::RecycledItem& b) {
                                  return a.dateDeleted > b.dateDeleted;
                              });
                    for (const QString& original : originalPaths)
                    {
                        const auto found = std::find_if(sorted.cbegin(), sorted.cend(),
                                                        [&original](const win::RecycledItem& item) {
                                                            return QDir::cleanPath(item.originalPath) ==
                                                                   QDir::cleanPath(original);
                                                        });
                        if (found != sorted.cend())
                        {
                            parsingNames.append(found->parsingName);
                        }
                    }
                }
            }
            if (parsingNames.isEmpty())
            {
                return QStringLiteral("items not found in the Recycle Bin");
            }
            const auto result = win::restoreRecycledItems(parsingNames);
            return result.has_value() ? QString() : result.error().message;
        }));
        queuedInverse = true;
    }

    // Inverse of moves: move everything back to its origin directory. Done
    // first so cross-volume fallbacks do not recycle the moved-back targets.
    QHash<QString, QStringList> targetsByOrigin;
    QSet<QString> movedTargetPaths;
    for (const auto& [source, target] : movedPairs)
    {
        targetsByOrigin[parentDirectory(source)].append(target);
        movedTargetPaths.insert(QDir::cleanPath(target));
    }
    for (auto it = targetsByOrigin.cbegin(); it != targetsByOrigin.cend(); ++it)
    {
        OperationRequest request;
        request.type = OperationType::Move;
        request.sources = it.value();
        request.targetDirectory = QDir::fromNativeSeparators(it.key());
        request.conflictPolicy = ConflictPolicy::AutoRename;
        request.isUndo = true;
        m_queue->enqueue(std::move(request));
        queuedInverse = true;
    }

    // Inverse of copies/splits/combines/extracts: recycle what was created,
    // newest first. Anything below a moved target is left alone: the
    // move-back inverse runs in parallel (up to maxParallel operations), and
    // recycling its children would race it and could lose files.
    const auto underMovedTarget = [&movedTargetPaths](QString path) {
        while (!path.isEmpty())
        {
            if (movedTargetPaths.contains(path))
            {
                return true;
            }
            const QString parent = parentDirectory(path);
            if (parent == path)
            {
                break;
            }
            path = parent;
        }
        return false;
    };
    QStringList recycleTargets;
    const auto protectsRestoredBackup = [&restoredBackupPaths](const QString& target) {
        const QString clean = QDir::cleanPath(target);
        for (const QString& restored : restoredBackupPaths)
        {
            if (isPathInsideOrEqual(clean, restored))
            {
                return true;
            }
        }
        return false;
    };
    for (auto it = createdTargets.rbegin(); it != createdTargets.rend(); ++it)
    {
        if (!underMovedTarget(QDir::cleanPath(*it)) && !protectsRestoredBackup(*it))
        {
            recycleTargets.append(*it);
        }
    }
    if (!recycleTargets.isEmpty())
    {
        OperationRequest request;
        request.type = OperationType::Recycle;
        request.sources = recycleTargets;
        request.isUndo = true;
        m_queue->enqueue(std::move(request));
        queuedInverse = true;
    }

    // Inverse of attribute changes: restore the previous values, grouped by
    // identical previous state (one SetAttributes request per group).
    struct AttributeGroup
    {
        QStringList paths;
        std::uint32_t attributes = 0;
        win::FileTimesSpec times;
    };
    QHash<QString, AttributeGroup> groups;
    for (const UndoAttributeRecord& record : attributeRecords)
    {
        const auto millis = [](const std::optional<QDateTime>& value) {
            return value.has_value() ? QString::number(value->toMSecsSinceEpoch()) : QStringLiteral("-");
        };
        const QString key = QStringLiteral("%1|%2|%3|%4").arg(record.attributes).arg(millis(record.times.created),
                                                                                       millis(record.times.modified),
                                                                                       millis(record.times.accessed));
        AttributeGroup& group = groups[key];
        group.paths.append(record.path);
        group.attributes = record.attributes;
        group.times = record.times;
    }
    for (auto it = groups.cbegin(); it != groups.cend(); ++it)
    {
        OperationRequest request;
        request.type = OperationType::SetAttributes;
        request.sources = it.value().paths;
        request.attributeSetMask = it.value().attributes;
        request.attributeClearMask = ~it.value().attributes;
        request.times = it.value().times;
        request.isUndo = true;
        m_queue->enqueue(std::move(request));
        queuedInverse = true;
    }

    // Directories created by the operation, newest first; rmdir only removes
    // them when empty (recycling above is asynchronous, so a directory whose
    // contents are still being recycled may survive this pass).
    for (auto it = createdDirectories.rbegin(); it != createdDirectories.rend(); ++it)
    {
        if (!protectsRestoredBackup(*it))
        {
            QDir().rmdir(*it);
        }
    }
    if (queuedInverse)
    {
        statusBar()->showMessage(tr("Undo queued"), 2500);
    }
    refreshAllPanes();
}

void MainWindow::redoLastOperation()
{
    if (m_queue->redoLastOperation() == nullptr)
    {
        statusBar()->showMessage(tr("Nothing to redo"), 2000);
        return;
    }
    statusBar()->showMessage(tr("Redo queued"), 2500);
    refreshAllPanes();
}

void MainWindow::updateCommandLineContext()
{
    if (m_commandLineBar == nullptr)
    {
        return;
    }
    // %p is the active panel and %t the inactive one (PlaceholderExpander
    // semantics); %f is the active panel's selection, %a its cursor file.
    PanelWidget* left = m_panes[0] != nullptr ? m_panes[0]->currentPanel() : nullptr;
    PanelWidget* right = m_panes[1] != nullptr ? m_panes[1]->currentPanel() : nullptr;
    const QStringList selected = m_activePanel != nullptr ? m_activePanel->selectedPaths() : QStringList{};
    const QString cursorFile = m_activePanel != nullptr ? m_activePanel->currentItemPath() : QString{};
    m_commandLineBar->setActiveIsLeft(m_activePanel == nullptr || m_activePanel == left);
    m_commandLineBar->setContextPaths(left != nullptr ? left->currentPath() : QString{},
                                      right != nullptr ? right->currentPath() : QString{}, selected, cursorFile);
}

void MainWindow::runPanelCommand()
{
    const QString command = m_commandLineEdit->text().trimmed();
    if (command.isEmpty())
    {
        return;
    }
    if (m_commandHistory.isEmpty() || m_commandHistory.constLast() != command)
    {
        m_commandHistory.append(command);
        while (m_commandHistory.size() > 100)
        {
            m_commandHistory.removeFirst();
        }
    }
    m_commandHistoryIndex = -1;
    m_commandLineEdit->clear();

    if (m_activePanel == nullptr)
    {
        return;
    }
    const QString workingDir = m_activePanel->isArchivePath() ? QString() : m_activePanel->currentPath();

    static const QRegularExpression cdPattern(QStringLiteral(R"(^(?:cd|chdir)\s+(.+)$)"), QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch match = cdPattern.match(command); match.hasMatch())
    {
        QString destination = match.captured(1).trimmed();
        if (destination.size() >= 2 && destination.startsWith(u'"') && destination.endsWith(u'"'))
        {
            destination = destination.mid(1, destination.size() - 2);
        }
        const QString target =
            QDir::isAbsolutePath(destination) ? QDir::cleanPath(destination) : QDir::cleanPath(workingDir + u'/' + destination);
        if (QFileInfo(target).isDir())
        {
            m_activePanel->navigateTo(target);
        }
        else
        {
            statusBar()->showMessage(tr("Folder not found: %1").arg(QDir::toNativeSeparators(target)), 2500);
        }
        return;
    }
    if (command.compare(QStringLiteral("cls"), Qt::CaseInsensitive) == 0)
    {
        return; // no console surface to clear in detached mode
    }

    if (workingDir.isEmpty() || win::isVfsPath(workingDir))
    {
        statusBar()->showMessage(tr("The command line needs a local folder"), 2500);
        return;
    }
    if (!QProcess::startDetached(
            QDir::toNativeSeparators(qEnvironmentVariable("ComSpec", QStringLiteral("C:/Windows/System32/cmd.exe"))),
            {QStringLiteral("/d"), QStringLiteral("/c"), command}, workingDir))
    {
        statusBar()->showMessage(tr("Could not start command: %1").arg(command), 2500);
    }
}

void MainWindow::showCommandPalette()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Command Palette"));
    dialog.resize(520, 420);
    auto* layout = new QVBoxLayout(&dialog);
    auto* edit = new QLineEdit(&dialog);
    edit->setPlaceholderText(tr("Search commands..."));
    edit->setAccessibleName(tr("Search commands"));
    edit->setClearButtonEnabled(true);
    auto* list = new QListWidget(&dialog);
    list->setAccessibleName(tr("Matching commands"));
    layout->addWidget(edit);
    layout->addWidget(list, 1);
    QWidget::setTabOrder(edit, list);

    struct PaletteEntry
    {
        QString text;        // display name, including menu/toolbar path
        QString title;       // leaf action/button caption
        QString path;        // menu/toolbar path without the leaf caption
        QString searchText;  // display + details + shortcuts
        QString shortcut;    // all shortcuts joined with ", "
        QPointer<QAction> action;
        QString toolbarUid;
        bool toolbarButton = false;
        bool enabled = true;
    };
    std::vector<PaletteEntry> commands;

    const std::function<void(QMenu*, const QStringList&)> collect =
        [&commands, &collect](QMenu* menu, const QStringList& parentPath) {
            for (QAction* action : menu->actions())
            {
                if (action->isSeparator())
                {
                    continue;
                }
                if (QMenu* submenu = action->menu(); submenu != nullptr)
                {
                    QStringList nextPath = parentPath;
                    const QString submenuTitle = paletteDisplayText(action->text());
                    if (!submenuTitle.isEmpty())
                    {
                        nextPath.append(submenuTitle);
                    }
                    collect(submenu, nextPath);
                    continue;
                }
                const QString title = paletteDisplayText(action->text());
                if (title.isEmpty())
                {
                    continue;
                }
                const QString path = parentPath.join(QStringLiteral(" › "));
                const QString display = path.isEmpty() ? title : path + QStringLiteral(" › ") + title;
                const QString shortcut = actionShortcutsText(action);
                PaletteEntry entry;
                entry.text = display;
                entry.title = title;
                entry.path = path;
                entry.searchText = display;
                if (!shortcut.isEmpty())
                {
                    entry.searchText += u' ' + shortcut;
                }
                entry.shortcut = shortcut;
                entry.action = action;
                entry.enabled = action->isEnabled();
                commands.push_back(std::move(entry));
            }
        };
    for (QAction* menuAction : menuBar()->actions())
    {
        if (QMenu* menu = menuAction->menu(); menu != nullptr)
        {
            QStringList path;
            const QString menuTitle = paletteDisplayText(menuAction->text());
            if (!menuTitle.isEmpty())
            {
                path.append(menuTitle);
            }
            collect(menu, path);
        }
    }

    if (m_toolbarHost != nullptr)
    {
        QHash<QString, QString> breadcrumbs;
        const auto collectToolbarPaths = [&breadcrumbs](const auto& self, const QList<ToolbarButtonDef>& buttons,
                                                        const QString& toolbarName,
                                                        const QStringList& parentLabels) -> void {
            for (const ToolbarButtonDef& button : buttons)
            {
                if (button.type == ToolbarButtonType::Submenu)
                {
                    QString label = button.label.trimmed();
                    if (label.isEmpty())
                    {
                        label = QObject::tr("Submenu");
                    }
                    QStringList next = parentLabels;
                    next.append(label);
                    self(self, button.children, toolbarName, next);
                    continue;
                }
                if (button.type == ToolbarButtonType::Separator)
                {
                    continue;
                }
                QStringList breadcrumb{toolbarName};
                breadcrumb.append(parentLabels);
                breadcrumbs.insert(button.uid, breadcrumb.join(QStringLiteral(" › ")));
            }
        };
        QList<ToolbarDef> definitions =
            m_toolbarHost->currentDefinitions();
        if (definitions.isEmpty())
        {
            definitions = ToolbarDefinitions::defaultMainToolbar();
        }
        for (const ToolbarDef& toolbar : definitions)
        {
            if (toolbar.dynamicDrives)
            {
                continue;
            }
            collectToolbarPaths(collectToolbarPaths, toolbar.buttons, toolbar.name, {});
        }

        const QList<ToolbarButtonDef> buttons = m_toolbarHost->searchableButtons();
        for (const ToolbarButtonDef& button : buttons)
        {
            if (button.type == ToolbarButtonType::Submenu || button.type == ToolbarButtonType::Separator)
            {
                continue;
            }
            QString label = button.label.trimmed();
            QString details;
            QAction* action = nullptr;
            bool enabled = true;
            if (button.type == ToolbarButtonType::Action)
            {
                action = m_toolbarActions.value(button.id);
                if (label.isEmpty() && action != nullptr)
                {
                    label = paletteDisplayText(action->text());
                }
                if (label.isEmpty())
                {
                    label = button.id;
                }
                enabled = action != nullptr && action->isEnabled();
                details = button.id;
                if (!button.parameters.isEmpty())
                {
                    details += u' ' + button.parameters.join(u' ');
                }
            }
            else if (button.type == ToolbarButtonType::Program)
            {
                if (label.isEmpty())
                {
                    label = button.command;
                }
                details = button.command + u' ' + button.arguments.join(u' ');
            }
            else if (button.type == ToolbarButtonType::Script)
            {
                if (label.isEmpty())
                {
                    label = button.scriptMode == ToolbarScriptMode::Inline
                                ? tr("Inline script")
                                : (button.scriptPath.isEmpty() ? button.command : button.scriptPath);
                }
                details = button.scriptMode == ToolbarScriptMode::Inline
                              ? tr("Inline Lua script")
                              : (button.scriptPath.isEmpty() ? button.command : button.scriptPath);
                details += u' ' + button.arguments.join(u' ');
            }
            QString path = breadcrumbs.value(button.uid);
            if (path.isEmpty() && definitions.size() == 1)
            {
                // Default toolbars are regenerated with fresh UIDs on each
                // fallback; keep the toolbar name as the path in that case.
                const QString barName = paletteDisplayText(definitions.first().name);
                if (!barName.isEmpty())
                {
                    path = barName;
                }
            }
            const QString display = path.isEmpty() ? label : path + QStringLiteral(" › ") + label;
            QStringList shortcutParts;
            const auto appendShortcut = [&shortcutParts](const QString& text) {
                if (!text.isEmpty() && !shortcutParts.contains(text))
                {
                    shortcutParts.append(text);
                }
            };
            appendShortcut(button.shortcut.trimmed());
            if (action != nullptr)
            {
                for (const QKeySequence& sequence : action->shortcuts())
                {
                    appendShortcut(sequence.toString(QKeySequence::NativeText));
                }
            }
            const QString shortcut = shortcutParts.join(QStringLiteral(", "));
            PaletteEntry entry;
            entry.text = display;
            entry.title = label;
            entry.path = path;
            entry.searchText = display;
            if (!details.isEmpty())
            {
                entry.searchText += u' ' + details;
            }
            if (!shortcut.isEmpty())
            {
                entry.searchText += u' ' + shortcut;
            }
            entry.shortcut = shortcut;
            entry.action = action;
            entry.toolbarUid = button.uid;
            entry.toolbarButton = true;
            entry.enabled = enabled;
            commands.push_back(std::move(entry));
        }
    }

    const auto rebuild = [&] {
        const QString needle = edit->text().trimmed();
        list->clear();
        std::vector<std::pair<int, int>> matches; // rank, command index
        matches.reserve(commands.size());
        for (int index = 0; index < static_cast<int>(commands.size()); ++index)
        {
            const PaletteEntry& entry = commands.at(static_cast<std::size_t>(index));
            int rank = 0;
            if (!needle.isEmpty())
            {
                if (entry.title.startsWith(needle, Qt::CaseInsensitive))
                {
                    rank = 0;
                }
                else if (entry.title.contains(needle, Qt::CaseInsensitive))
                {
                    rank = 1;
                }
                else if (entry.path.contains(needle, Qt::CaseInsensitive)
                         || entry.shortcut.contains(needle, Qt::CaseInsensitive)
                         || entry.searchText.contains(needle, Qt::CaseInsensitive))
                {
                    rank = 2;
                }
                else
                {
                    continue;
                }
            }
            matches.emplace_back(rank, index);
        }
        std::stable_sort(matches.begin(), matches.end(),
                         [](const std::pair<int, int>& a, const std::pair<int, int>& b) {
                             return a.first < b.first;
                         });
        for (const auto& match : matches)
        {
            const PaletteEntry& entry = commands.at(static_cast<std::size_t>(match.second));
            const QString display = entry.shortcut.isEmpty()
                                        ? entry.text
                                        : QStringLiteral("%1    %2").arg(entry.text, entry.shortcut);
            auto* item = new QListWidgetItem(display, list);
            item->setData(Qt::UserRole, entry.toolbarButton ? 1 : 0);
            item->setData(Qt::UserRole + 1,
                          entry.toolbarButton ? QVariant(entry.toolbarUid)
                                              : QVariant::fromValue<QObject*>(entry.action.data()));
            QStringList tooltipParts;
            if (!entry.path.isEmpty())
            {
                tooltipParts.append(entry.path);
            }
            if (!entry.shortcut.isEmpty())
            {
                tooltipParts.append(entry.shortcut);
            }
            item->setToolTip(tooltipParts.isEmpty() ? entry.title : tooltipParts.join(u'\n'));
            if (!entry.enabled)
            {
                item->setFlags(item->flags() & ~Qt::ItemIsEnabled & ~Qt::ItemIsSelectable);
            }
        }
        if (list->count() == 0)
        {
            auto* placeholder = new QListWidgetItem(tr("No matching commands"), list);
            placeholder->setFlags(Qt::NoItemFlags);
            placeholder->setData(Qt::UserRole, 2);
            list->setCurrentItem(nullptr);
            return;
        }
        int firstEnabledRow = -1;
        for (int row = 0; row < list->count(); ++row)
        {
            if ((list->item(row)->flags() & Qt::ItemIsEnabled) != 0)
            {
                firstEnabledRow = row;
                break;
            }
        }
        list->setCurrentRow(firstEnabledRow);
    };
    connect(edit, &QLineEdit::textChanged, &dialog, [&] { rebuild(); });

    const auto trigger = [&] {
        QListWidgetItem* item = list->currentItem();
        if (item == nullptr || item->data(Qt::UserRole).toInt() == 2)
        {
            return;
        }
        if ((item->flags() & Qt::ItemIsEnabled) == 0 || (item->flags() & Qt::ItemIsSelectable) == 0)
        {
            return;
        }
        const bool toolbarButton = item->data(Qt::UserRole).toInt() == 1;
        const QVariant payload = item->data(Qt::UserRole + 1);
        if (toolbarButton)
        {
            if (m_toolbarHost == nullptr)
            {
                return;
            }
            dialog.accept();
            m_toolbarHost->triggerButton(payload.toString());
            return;
        }
        auto* action = qobject_cast<QAction*>(payload.value<QObject*>());
        if (action == nullptr || !action->isEnabled())
        {
            return;
        }
        dialog.accept();
        action->trigger();
    };
    connect(list, &QListWidget::itemActivated, &dialog, [&](QListWidgetItem*) { trigger(); });
    connect(edit, &QLineEdit::returnPressed, &dialog, trigger);

    rebuild();
    QTimer::singleShot(0, edit, [edit] {
        edit->setFocus(Qt::OtherFocusReason);
        edit->selectAll();
    });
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

    // The workspace may have changed the splitter orientation; resync
    // the middle bar with it (rebuildToolbar also refreshes its size).
    if (m_toolbarHost != nullptr)
    {
        m_toolbarHost->setMiddleBarHorizontal(m_outerSplitter != nullptr
                                              && m_outerSplitter->orientation() == Qt::Vertical);
    }
    rebuildToolbar();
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
    enqueueCopyOrMove(m_stagingPaths, target->currentPath(), move);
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
    openTerminalIn(m_activePanel->currentPath());
}

void MainWindow::openTerminalIn(const QString& directory)
{
    if (directory.isEmpty())
    {
        return;
    }
    if (win::isVfsPath(directory) || isVirtualFolderPath(directory)
        || directory.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive))
    {
        statusBar()->showMessage(tr("Terminal is only available in local folders"), 3000);
        return;
    }
    const QString nativeDirectory = QDir::toNativeSeparators(directory);
    const QString windowsTerminal = QStandardPaths::findExecutable(QStringLiteral("wt.exe"));
    if (!windowsTerminal.isEmpty()
        && QProcess::startDetached(windowsTerminal, {QStringLiteral("-d"), nativeDirectory}))
    {
        return;
    }
    if (QProcess::startDetached(
            QDir::toNativeSeparators(qEnvironmentVariable("ComSpec", QStringLiteral("C:/Windows/System32/cmd.exe"))),
            {}, nativeDirectory))
    {
        return;
    }
    QMessageBox::warning(this, tr("Terminal"),
                         tr("Could not start a terminal in:\n%1").arg(nativeDirectory));
}

void MainWindow::openGitBashIn(const QString& directory)
{
    if (directory.isEmpty())
    {
        return;
    }
    if (win::isVfsPath(directory) || isVirtualFolderPath(directory)
        || directory.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive))
    {
        statusBar()->showMessage(tr("Terminal is only available in local folders"), 3000);
        return;
    }
    const QString gitBash = findGitBashExecutable();
    if (gitBash.isEmpty())
    {
        statusBar()->showMessage(tr("Git Bash not found"), 3000);
        return;
    }
    const QString nativeDirectory = QDir::toNativeSeparators(directory);
    if (!QProcess::startDetached(gitBash, {QStringLiteral("--cd=") + nativeDirectory}))
    {
        QMessageBox::warning(this, tr("Git Bash"),
                             tr("Could not start Git Bash in:\n%1").arg(nativeDirectory));
    }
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
    compactAction->setShortcut(QKeySequence(QStringLiteral("Alt+C")));
    compactAction->setCheckable(true);
    connect(compactAction, &QAction::toggled, this, &MainWindow::setCompactMode);

    auto* customizeToolbarsAction = new QAction(tr("Customize Toolbars..."), this);
    customizeToolbarsAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+U")));
    connect(customizeToolbarsAction, &QAction::triggered, this, &MainWindow::customizeToolbars);

    // Icon size presets for the icon-based view modes.
    auto* iconSizeMenu = viewMenu->addMenu(tr("Icon Size"));
    auto* iconSizeGroup = new QActionGroup(this);
    iconSizeGroup->setExclusive(true);
    const std::array<std::pair<const char*, int>, 6> iconSizes = {
        {{"Small (16)", 16}, {"Medium (32)", 32}, {"Large (48)", 48}, {"Extra Large (96)", 96}, {"Huge (128)", 128}, {"Maximum (256)", 256}}};
    for (const auto& [caption, pixels] : iconSizes)
    {
        auto* action = new QAction(tr(caption), this);
        action->setCheckable(true);
        action->setData(pixels);
        iconSizeGroup->addAction(action);
        iconSizeMenu->addAction(action);
        connect(action, &QAction::triggered, this, [this, pixels] {
            for (PanelTabs* pane : m_panes)
            {
                if (pane != nullptr)
                {
                    if (PanelWidget* panel = pane->currentPanel())
                    {
                        setPanelIconOverride(panel, pixels);
                        m_lastAppliedIconSize = pixels;
                    }
                }
            }
        });
    }
    connect(iconSizeMenu, &QMenu::aboutToShow, this, [this, iconSizeGroup] {
        const int current = m_activePanel != nullptr ? m_activePanel->iconPixelSize() : 48;
        for (QAction* action : iconSizeGroup->actions())
        {
            action->setChecked(action->data().toInt() == current);
        }
    });

    auto* fileColorsAction = new QAction(tr("File Type Colors..."), this);
    fileColorsAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Alt+O")));
    connect(fileColorsAction, &QAction::triggered, this, [this] {
        if (auto* existing = findChild<FileColorsDialog*>())
        {
            existing->show();
            existing->raise();
            existing->activateWindow();
            return;
        }
        auto* dialog = new FileColorsDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowModality(Qt::NonModal);
        dialog->setRules(FileColorsDialog::loadFromSettings());
        connect(dialog, &QDialog::accepted, dialog, [dialog] {
            // Panels reload the rules through the Settings::changed signal.
            FileColorsDialog::saveToSettings(dialog->rules());
        });
        dialog->show();
    });

    viewMenu->addAction(fullScreenAction);
    viewMenu->addAction(compactAction);
    viewMenu->addSeparator();
    {
        QMenu* toolbarsMenu = viewMenu->addMenu(tr("Toolbars"));
        connect(toolbarsMenu, &QMenu::aboutToShow, this, [this, toolbarsMenu] {
            toolbarsMenu->clear();
            const QList<ToolbarDef> defs =
                m_toolbarHost != nullptr ? m_toolbarHost->currentDefinitions() : QList<ToolbarDef>{};
            if (defs.isEmpty())
            {
                QAction* empty = toolbarsMenu->addAction(tr("(none)"));
                empty->setEnabled(false);
            }
            for (qsizetype index = 0; index < defs.size(); ++index)
            {
                const ToolbarDef& def = defs.at(static_cast<std::size_t>(index));
                const QString label = def.name.trimmed().isEmpty()
                                          ? tr("Toolbar %1").arg(index + 1)
                                          : def.name;
                QAction* toggle = toolbarsMenu->addAction(label);
                toggle->setCheckable(true);
                toggle->setChecked(def.visible);
                connect(toggle, &QAction::toggled, this, [this, index](bool checked) {
                    QList<ToolbarDef> current =
                        m_toolbarHost != nullptr ? m_toolbarHost->currentDefinitions() : QList<ToolbarDef>{};
                    if (index >= current.size())
                    {
                        return;
                    }
                    current[static_cast<std::size_t>(index)].visible = checked;
                    if (!ToolbarDefinitions::save(current))
                    {
                        statusBar()->showMessage(
                            tr("Could not save toolbars to \"%1\".").arg(ToolbarDefinitions::filePath()),
                            5000);
                        return;
                    }
                    if (m_toolbarHost != nullptr)
                    {
                        const QPointer<ToolbarHost> host(m_toolbarHost);
                        // Deferred: deleting/recreating toolbars inside the
                        // open menu's event loop would destroy widgets the
                        // menu machinery still references.
                        QTimer::singleShot(0, this, [this, host, current] {
                            if (host == nullptr)
                            {
                                return;
                            }
                            host->rebuild(this, current);
                            refreshMiddleBar(current);
                        });
                    }
                });
            }
            toolbarsMenu->addSeparator();
            QAction* fKeyToggle = toolbarsMenu->addAction(tr("Function Keys"));
            fKeyToggle->setCheckable(true);
            fKeyToggle->setChecked(
                Settings::instance().value(QStringLiteral("toolbars/fKeyBar"), true).toBool());
            connect(fKeyToggle, &QAction::toggled, this, [this](bool checked) {
                Settings::instance().setValue(QStringLiteral("toolbars/fKeyBar"), checked);
                if (m_toolbarHost == nullptr)
                {
                    return;
                }
                const QList<ToolbarDef> current = m_toolbarHost->currentDefinitions();
                const QPointer<ToolbarHost> host(m_toolbarHost);
                if (current.isEmpty())
                {
                    QTimer::singleShot(0, this, [this, host] {
                        if (host != nullptr)
                        {
                            rebuildToolbar();
                        }
                    });
                    return;
                }
                QTimer::singleShot(0, this, [this, host, current] {
                    if (host == nullptr)
                    {
                        return;
                    }
                    host->rebuild(this, current);
                    refreshMiddleBar(current);
                });
            });
        });
    }
    viewMenu->addAction(m_operationsDock->toggleViewAction());
    viewMenu->addAction(m_stagingDock->toggleViewAction());
    if (auto* quickAccessDock = findChild<QDockWidget*>(QStringLiteral("quickAccessDock")))
    {
        viewMenu->addAction(quickAccessDock->toggleViewAction());
    }
    viewMenu->addSeparator();
    viewMenu->addAction(iconSizeMenu->menuAction());
    viewMenu->addAction(fileColorsAction);
    viewMenu->addSeparator();

    auto* zoomInAction = new QAction(tr("Zoom In"), this);
    zoomInAction->setShortcuts({QKeySequence(Qt::CTRL | Qt::Key_Plus), QKeySequence(Qt::CTRL | Qt::Key_Equal)});
    zoomInAction->setToolTip(tr("Zoom In (Ctrl++)"));
    connect(zoomInAction, &QAction::triggered, this, &MainWindow::zoomIn);
    auto* zoomOutAction = new QAction(tr("Zoom Out"), this);
    zoomOutAction->setShortcuts({QKeySequence(Qt::CTRL | Qt::Key_Minus), QKeySequence(Qt::CTRL | Qt::Key_Underscore)});
    zoomOutAction->setToolTip(tr("Zoom Out (Ctrl+-)"));
    connect(zoomOutAction, &QAction::triggered, this, &MainWindow::zoomOut);
    auto* zoomResetAction = new QAction(tr("Reset Zoom"), this);
    zoomResetAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_0));
    zoomResetAction->setToolTip(tr("Reset Zoom (Ctrl+0)"));
    connect(zoomResetAction, &QAction::triggered, this, &MainWindow::zoomReset);

    registerToolbarAction(QStringLiteral("fullScreen"), fullScreenAction);
    registerToolbarAction(QStringLiteral("compact"), compactAction);
    registerToolbarAction(QStringLiteral("customizeToolbars"), customizeToolbarsAction);
    registerToolbarAction(QStringLiteral("fileColors"), fileColorsAction);
    registerToolbarAction(QStringLiteral("zoomIn"), zoomInAction);
    registerToolbarAction(QStringLiteral("zoomOut"), zoomOutAction);
    registerToolbarAction(QStringLiteral("zoomReset"), zoomResetAction);
    for (const char* id : {"fullScreen", "compact", "customizeToolbars", "fileColors", "zoomIn", "zoomOut", "zoomReset"})
    {
        if (QAction* action = m_toolbarActions.value(QString::fromLatin1(id)))
        {
            action->setIcon(toolbarActionIcon(QString::fromLatin1(id)));
        }
    }
    viewMenu->addAction(zoomInAction);
    viewMenu->addAction(zoomOutAction);
    viewMenu->addAction(zoomResetAction);
    viewMenu->addSeparator();

    viewMenu->addAction(customizeToolbarsAction);
}

void MainWindow::setCompactMode(bool compact)
{
    m_compactMode = compact;
    menuBar()->setVisible(!compact);
    statusBar()->setVisible(!compact);
    applySystemMonitorPlacement();
}

placeholders::Context MainWindow::placeholderContextForPanel(PanelWidget* panel, const QStringList& selectedPaths,
                                                           const QString& cursorOverride) const
{
    placeholders::Context ctx;
    if (panel == nullptr)
    {
        return ctx;
    }
    const auto cursorOf = [&cursorOverride](PanelWidget* source) {
        if (!cursorOverride.isEmpty())
        {
            return cursorOverride;
        }
        const QString item = source != nullptr ? source->currentItemPath() : QString{};
        return !item.isEmpty() ? item : (source != nullptr ? source->currentPath() : QString{});
    };

    ctx.activeDirectory = panel->currentPath();
    ctx.selectedPaths = selectedPaths;
    ctx.cursorPath = cursorOf(panel);

    PanelTabs* partner = partnerTabsOf(tabsForPanel(panel));
    if (PanelWidget* other = partner != nullptr ? partner->currentPanel() : nullptr)
    {
        ctx.otherDirectory = other->currentPath();
        ctx.otherSelectedPaths = other->selectedPaths();
        ctx.otherCursorPath = cursorOf(other);
        if (!cursorOverride.isEmpty())
        {
            ctx.otherCursorPath = other->currentItemPath();
        }
    }
    const auto panePanel = [this](int paneIndex) -> PanelWidget* {
        return (paneIndex >= 0 && static_cast<std::size_t>(paneIndex) < m_panes.size() && m_panes[paneIndex] != nullptr)
                   ? m_panes[paneIndex]->currentPanel()
                   : nullptr;
    };
    if (PanelWidget* left = panePanel(0))
    {
        ctx.leftDirectory = left->currentPath();
        ctx.leftSelectedPaths = left->selectedPaths();
        ctx.leftCursorPath = left->currentItemPath();
    }
    if (PanelWidget* right = panePanel(1))
    {
        ctx.rightDirectory = right->currentPath();
        ctx.rightSelectedPaths = right->selectedPaths();
        ctx.rightCursorPath = right->currentItemPath();
    }
    return ctx;
}

void MainWindow::showUserMenuPopup()
{
    if (m_activePanel == nullptr)
    {
        return;
    }
    PanelWidget* panel = m_activePanel.data();
    const QStringList selected = panel->selectedPaths();
    const QList<ContextMenuCustomItem> matching =
        matchingContextMenuItems(loadContextMenuCustomItems(), selected, panel->currentPath());

    QMenu menu(this);
    for (int i = 0; i < matching.size(); ++i)
    {
        const ContextMenuCustomItem& item = matching.at(i);
        if (item.separatorBefore)
        {
            menu.addSeparator();
        }
        QAction* action = menu.addAction(item.name);
        action->setData(i);
        if (!item.iconPath.isEmpty())
        {
            const QIcon icon = win::loadLibraryIcon(item.iconPath, item.iconIndex, 16);
            if (!icon.isNull())
            {
                action->setIcon(icon);
            }
        }
    }
    if (menu.isEmpty())
    {
        QAction* empty = menu.addAction(tr("(empty)"));
        empty->setEnabled(false);
    }
    QAction* picked = menu.exec(QCursor::pos());
    if (picked != nullptr && picked->data().isValid())
    {
        const int chosen = picked->data().toInt();
        if (chosen >= 0 && chosen < matching.size())
        {
            runContextMenuCustomItem(matching.at(chosen), placeholderContextForPanel(panel, selected), this);
            panel->refresh();
        }
    }
}

bool MainWindow::dispatchToolbarCommand(const QString& id, const QStringList& parameters)
{
    const QString first = parameters.isEmpty() ? QString() : parameters.first().trimmed();
    if (first.isEmpty())
    {
        return false;
    }
    if (id == QStringLiteral("goToPath") || id == QStringLiteral("openPath"))
    {
        if (m_activePanel != nullptr)
        {
            m_activePanel->navigateTo(first);
            return true;
        }
        return false;
    }
    if (id == QStringLiteral("loadWorkspace"))
    {
        loadWorkspace(first);
        return true;
    }
    if (id == QStringLiteral("selectDrive"))
    {
        QString root = first;
        if (root.size() == 2 && root.at(1) == u':')
        {
            root += u'/';
        }
        if (m_activePanel != nullptr)
        {
            m_activePanel->navigateTo(root);
            return true;
        }
        return false;
    }
    if (id == QStringLiteral("setViewMode"))
    {
        bool ok = false;
        const int mode = first.toInt(&ok);
        if (ok && m_activePanel != nullptr)
        {
            m_activePanel->restoreViewMode(mode);
            return true;
        }
        return false;
    }
    return false;
}

bool MainWindow::executeLuaCommand(const QString& command, const QStringList& arguments)
{
    QString name = command.trimmed();
    if (name.startsWith(QStringLiteral("cm_"), Qt::CaseInsensitive))
    {
        name = name.mid(3);
    }
    static const QHash<QString, QString> aliases = {
        {QStringLiteral("copy"), QStringLiteral("copy")},
        {QStringLiteral("copytootherpanel"), QStringLiteral("copy")},
        {QStringLiteral("moveonly"), QStringLiteral("move")},
        {QStringLiteral("renmov"), QStringLiteral("move")},
        {QStringLiteral("renameonly"), QStringLiteral("rename")},
        {QStringLiteral("renamesinglefile"), QStringLiteral("rename")},
        {QStringLiteral("delete"), QStringLiteral("delete")},
        {QStringLiteral("copysamepanel"), QStringLiteral("duplicate")},
        {QStringLiteral("list"), QStringLiteral("view")},
        {QStringLiteral("view"), QStringLiteral("view")},
        {QStringLiteral("rereadsource"), QStringLiteral("refresh")},
        {QStringLiteral("refresh"), QStringLiteral("refresh")},
        {QStringLiteral("gotopreviousdir"), QStringLiteral("back")},
        {QStringLiteral("gotopreviouslocaldir"), QStringLiteral("back")},
        {QStringLiteral("gotonextdir"), QStringLiteral("forward")},
        {QStringLiteral("gotonextlocaldir"), QStringLiteral("forward")},
        {QStringLiteral("gotoparent"), QStringLiteral("up")},
        {QStringLiteral("options"), QStringLiteral("settings")},
        {QStringLiteral("config"), QStringLiteral("settings")},
        {QStringLiteral("newdir"), QStringLiteral("newFolder")},
        {QStringLiteral("makedir"), QStringLiteral("newFolder")},
        {QStringLiteral("findfiles"), QStringLiteral("find")},
        {QStringLiteral("multirename"), QStringLiteral("multiRename")},
        {QStringLiteral("packfiles"), QStringLiteral("createArchive")},
        {QStringLiteral("testarchive"), QStringLiteral("testArchive")},
        {QStringLiteral("properties"), QStringLiteral("properties")},
        {QStringLiteral("printdir"), QStringLiteral("export")},
        {QStringLiteral("focuscmdline"), QStringLiteral("address")},
        {QStringLiteral("exit"), QStringLiteral("quit")},
    };
    const QString key = name.toLower();
    const QString id = aliases.value(key, name);
    if (dispatchToolbarCommand(id, arguments))
    {
        return true;
    }
    QAction* action = m_toolbarActions.value(id);
    if (action == nullptr)
    {
        action = m_hotkeyActions.value(id);
    }
    if (action != nullptr)
    {
        action->trigger();
        return true;
    }
    return false;
}

bool MainWindow::runLuaScript(const QString& scriptPath, const QStringList& arguments, QString* error)
{
    PanelWidget* source = m_activePanel.data();
    const placeholders::Context snapshot =
        placeholderContextForPanel(source, source != nullptr ? source->selectedPaths() : QStringList{});
    QList<std::function<void()>> progressClosers;
    lua::ScriptContext context = makeLuaScriptContext(snapshot, arguments, &progressClosers);
    const bool ok = lua::executeScript(scriptPath, arguments, context, error);
    closeLuaProgress(progressClosers);
    return ok;
}

lua::ScriptContext MainWindow::makeLuaScriptContext(const placeholders::Context& snapshot,
                                                    const QStringList& arguments,
                                                    QList<std::function<void()>>* progressClosers)
{
    const QPointer<PanelWidget> sourcePanel(m_activePanel);
    const QPointer<PanelWidget> destPanel(otherPanel());
    lua::ScriptContext context;
    context.toolbarArguments = arguments.join(u'\n');
    context.currentPanelIndex = [this] {
        PanelTabs* tabs = tabsForPanel(m_activePanel.data());
        return tabs != nullptr ? paneIndexOf(tabs) : -1;
    };
    context.setCurrentPanel = [this](int paneIndex) {
        if (paneIndex < 0 || static_cast<std::size_t>(paneIndex) >= m_panes.size()
            || m_panes[paneIndex] == nullptr || m_panes[paneIndex]->currentPanel() == nullptr)
        {
            return false;
        }
        PanelWidget* panel = m_panes[paneIndex]->currentPanel();
        setActivePanel(panel);
        panel->focusView();
        return true;
    };
    context.executeCommand = [this](const QString& command, const QStringList& args) {
        return executeLuaCommand(command, args);
    };
    context.expandVar = [snapshot](const QString& text) {
        return placeholders::expand(text, snapshot).text;
    };
    context.logWrite = [this](const QString& text) {
        qInfo() << "Lua:" << text;
        if (statusBar() != nullptr)
        {
            statusBar()->showMessage(text, 5000);
        }
    };
    context.panelPath = [snapshot](bool activePanelFlag) {
        return activePanelFlag ? snapshot.activeDirectory : snapshot.otherDirectory;
    };
    context.selectedFiles = [snapshot](bool activePanelFlag) {
        return activePanelFlag ? snapshot.selectedPaths : snapshot.otherSelectedPaths;
    };
    context.cursorFile = [snapshot](bool activePanelFlag) {
        return activePanelFlag ? snapshot.cursorPath : snapshot.otherCursorPath;
    };
    context.goToFile = [sourcePanel, destPanel](const QString& path, bool activePanelFlag) {
        PanelWidget* target = activePanelFlag ? sourcePanel.data() : destPanel.data();
        if (target == nullptr)
        {
            return false;
        }
        const QFileInfo info(path);
        const QString directory = info.isDir() ? path : info.absolutePath();
        if (directory.isEmpty())
        {
            return false;
        }
        target->navigateTo(directory);
        if (!info.isDir() && !info.fileName().isEmpty())
        {
            target->selectByMask(info.fileName());
        }
        return true;
    };
    context.refreshPanels = [sourcePanel, destPanel](lua::ScriptPanel panels) {
        const bool source = panels == lua::ScriptPanel::Source || panels == lua::ScriptPanel::Both;
        const bool dest = panels == lua::ScriptPanel::Dest || panels == lua::ScriptPanel::Both;
        if ((source && sourcePanel == nullptr) || (dest && destPanel == nullptr))
        {
            throw std::runtime_error("Could not refresh the requested panel: it is no longer available.");
        }
        if (source)
        {
            sourcePanel->refresh();
        }
        if (dest)
        {
            destPanel->refresh();
        }
    };
    context.selectFiles = [this, sourcePanel](const QStringList& paths, bool keepExisting) {
        if (sourcePanel == nullptr)
        {
            const QString message = tr("Could not select files: the active panel is no longer available.");
            qWarning().noquote() << message;
            if (statusBar() != nullptr)
            {
                statusBar()->showMessage(message, 5000);
            }
            return false;
        }
        const bool selected = sourcePanel->selectPaths(paths, keepExisting);
        if (!selected)
        {
            const QString message = tr("Could not select files: one or more paths are not in the current listing.");
            qWarning().noquote() << message;
            if (statusBar() != nullptr)
            {
                statusBar()->showMessage(message, 5000);
            }
        }
        return selected;
    };
    context.notify = [this](const QString& title, const QString& text) {
        const QString message = title.isEmpty() ? text : QStringLiteral("%1: %2").arg(title, text);
        if (statusBar() != nullptr)
        {
            statusBar()->showMessage(message, 5000);
        }
        qInfo().noquote() << message;
    };
    context.createProgress = [this, progressClosers](const QString& title, int maximum) {
        struct ProgressState
        {
            QPointer<QProgressDialog> dialog;
            int value = 0;
            bool closed = false;
        };
        const auto state = std::make_shared<ProgressState>();
        auto* dialog = new QProgressDialog(title, tr("Cancel"), 0, qMax(0, maximum), this);
        dialog->setWindowTitle(title);
        dialog->setWindowModality(Qt::WindowModal);
        dialog->setMinimumDuration(0);
        dialog->setAutoClose(false);
        dialog->setAutoReset(false);
        state->dialog = dialog;
        dialog->show();

        const auto callbacks = std::make_shared<lua::ProgressCallbacks>();
        callbacks->step = [state, maximum](const QString& text) {
            if (state->closed || state->dialog == nullptr)
            {
                return;
            }
            state->dialog->setLabelText(text);
            if (maximum > 0)
            {
                state->value = qMin(state->value + 1, maximum);
                state->dialog->setValue(state->value);
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents);
        };
        callbacks->isCanceled = [state] {
            if (state->dialog == nullptr || state->closed)
            {
                return true;
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents);
            return state->dialog == nullptr || state->dialog->wasCanceled();
        };
        callbacks->close = [state] {
            if (state->closed)
            {
                return;
            }
            state->closed = true;
            if (state->dialog != nullptr)
            {
                state->dialog->hide();
                state->dialog->deleteLater();
                state->dialog.clear();
            }
        };
        if (progressClosers != nullptr)
        {
            progressClosers->append(callbacks->close);
        }
        return callbacks;
    };
    context.dialogParent = this;
    return context;
}

bool MainWindow::runToolbarScript(const ToolbarButtonDef& definition, const QStringList& arguments,
                                  const placeholders::Context& snapshot, QString* error)
{
    const bool inlineScript = definition.scriptMode == ToolbarScriptMode::Inline;
    QString scriptPath;
    QString sourceName;
    if (inlineScript)
    {
        sourceName = definition.label.trimmed().isEmpty()
                         ? tr("Toolbar script (%1)").arg(definition.uid)
                         : definition.label;
    }
    else
    {
        const QString source = definition.scriptPath.isEmpty() ? definition.command : definition.scriptPath;
        scriptPath = resolveToolbarScriptPath(placeholders::expand(source, snapshot).text.trimmed());
        sourceName = scriptPath;
    }

    const QString workingDirectory = resolvedWorkingDirectory(
        definition.workingDirectory, snapshot, {});
    QString scriptDirectory = workingDirectory;
    if (scriptDirectory.isEmpty())
    {
        scriptDirectory = inlineScript ? toolbarScriptFallbackDirectory()
                                       : QFileInfo(scriptPath).absolutePath();
    }

    QList<std::function<void()>> progressClosers;
    lua::ScriptContext context = makeLuaScriptContext(snapshot, arguments, &progressClosers);
    context.workingDirectory = workingDirectory;
    const bool ok = inlineScript
                        ? lua::executeInlineScript(definition.inlineCode, sourceName, scriptDirectory,
                                                   arguments, context, error)
                        : lua::executeScript(scriptPath, arguments, context, error);
    closeLuaProgress(progressClosers);
    return ok;
}

void MainWindow::registerToolbarAction(const QString& key, QAction* action)
{
    m_toolbarActions.insert(key, action);
    if (m_toolbarHost != nullptr)
    {
        m_toolbarHost->setActions(m_toolbarActions);
    }
}

QIcon MainWindow::toolbarActionIcon(const QString& id) const
{
    QIcon icon = actionIcons::resolvedActionIcon(id);
    if (!icon.isNull() || style() == nullptr)
    {
        return icon;
    }
    static const QHash<QString, QStyle::StandardPixmap> standardIcons = {
        {QStringLiteral("address"), QStyle::SP_DialogOpenButton},
        {QStringLiteral("focusCommandLine"), QStyle::SP_ComputerIcon},
        {QStringLiteral("keyboardShortcuts"), QStyle::SP_DialogHelpButton},
        {QStringLiteral("orientation"), QStyle::SP_FileDialogDetailedView},
        {QStringLiteral("columnMode"), QStyle::SP_FileDialogInfoView},
        {QStringLiteral("fourPanes"), QStyle::SP_FileDialogListView},
        {QStringLiteral("addToCollection"), QStyle::SP_DialogSaveButton},
        {QStringLiteral("toggleViewer"), QStyle::SP_FileDialogContentsView},
        {QStringLiteral("driveLeft"), QStyle::SP_DriveHDIcon},
        {QStringLiteral("driveRight"), QStyle::SP_DriveHDIcon},
        {QStringLiteral("goToPath"), QStyle::SP_DirIcon},
        {QStringLiteral("newFolder"), QStyle::SP_DirClosedIcon},
        {QStringLiteral("rename"), QStyle::SP_DialogApplyButton},
        {QStringLiteral("permanentDelete"), QStyle::SP_TrashIcon},
        {QStringLiteral("newFile"), QStyle::SP_FileIcon},
        {QStringLiteral("openWith"), QStyle::SP_DialogOpenButton},
        {QStringLiteral("properties"), QStyle::SP_FileDialogInfoView},
        {QStringLiteral("selectAll"), QStyle::SP_DialogOkButton},
        {QStringLiteral("selectMask"), QStyle::SP_FileDialogDetailedView},
        {QStringLiteral("selectRegex"), QStyle::SP_FileDialogContentsView},
        {QStringLiteral("invertSelection"), QStyle::SP_DialogResetButton},
        {QStringLiteral("find"), QStyle::SP_FileDialogContentsView},
        {QStringLiteral("multiRename"), QStyle::SP_DialogApplyButton},
        {QStringLiteral("createArchive"), QStyle::SP_DialogSaveButton},
        {QStringLiteral("replaceInArchive"), QStyle::SP_BrowserReload},
        {QStringLiteral("addFilesToArchive"), QStyle::SP_DialogSaveButton},
        {QStringLiteral("deleteFromArchive"), QStyle::SP_TrashIcon},
        {QStringLiteral("renameInArchive"), QStyle::SP_DialogApplyButton},
        {QStringLiteral("testArchive"), QStyle::SP_DialogOkButton},
        {QStringLiteral("archiveProperties"), QStyle::SP_FileDialogInfoView},
        {QStringLiteral("hashDialog"), QStyle::SP_FileDialogContentsView},
        {QStringLiteral("export"), QStyle::SP_DialogSaveButton},
        {QStringLiteral("diskAnalyzer"), QStyle::SP_DriveHDIcon},
        {QStringLiteral("compareDirs"), QStyle::SP_FileDialogDetailedView},
        {QStringLiteral("developerTools"), QStyle::SP_ComputerIcon},
        {QStringLiteral("diskTools"), QStyle::SP_DriveHDIcon},
        {QStringLiteral("folderIntelligence"), QStyle::SP_DirOpenIcon},
        {QStringLiteral("sync"), QStyle::SP_BrowserReload},
        {QStringLiteral("gitHistory"), QStyle::SP_FileDialogDetailedView},
        {QStringLiteral("gitPull"), QStyle::SP_BrowserReload},
        {QStringLiteral("gitPush"), QStyle::SP_ArrowUp},
        {QStringLiteral("embeddedTerminal"), QStyle::SP_ComputerIcon},
        {QStringLiteral("perfMonitor"), QStyle::SP_DialogApplyButton},
        {QStringLiteral("treeExport"), QStyle::SP_FileDialogListView},
        {QStringLiteral("createSymlink"), QStyle::SP_FileDialogToParent},
        {QStringLiteral("createJunction"), QStyle::SP_FileDialogToParent},
        {QStringLiteral("createHardLink"), QStyle::SP_FileDialogToParent},
        {QStringLiteral("locking"), QStyle::SP_DialogCloseButton},
        {QStringLiteral("compareFiles"), QStyle::SP_FileDialogDetailedView},
        {QStringLiteral("undo"), QStyle::SP_ArrowBack},
        {QStringLiteral("redo"), QStyle::SP_ArrowForward},
        {QStringLiteral("history"), QStyle::SP_FileDialogListView},
        {QStringLiteral("wipe"), QStyle::SP_TrashIcon},
        {QStringLiteral("split"), QStyle::SP_DialogDiscardButton},
        {QStringLiteral("combine"), QStyle::SP_DialogOkButton},
        {QStringLiteral("streams"), QStyle::SP_FileDialogInfoView},
        {QStringLiteral("commandPalette"), QStyle::SP_DialogOpenButton},
        {QStringLiteral("userMenu"), QStyle::SP_DialogOpenButton},
        {QStringLiteral("copyPath"), QStyle::SP_FileDialogContentsView},
        {QStringLiteral("copyNames"), QStyle::SP_FileDialogListView},
        {QStringLiteral("copyBaseNames"), QStyle::SP_FileDialogListView},
        {QStringLiteral("pastePath"), QStyle::SP_DialogOpenButton},
        {QStringLiteral("terminal"), QStyle::SP_ComputerIcon},
        {QStringLiteral("quit"), QStyle::SP_DialogCloseButton},
        {QStringLiteral("newWindow"), QStyle::SP_DialogOpenButton},
        {QStringLiteral("profiles"), QStyle::SP_DialogSaveButton},
        {QStringLiteral("about"), QStyle::SP_DialogHelpButton},
        {QStringLiteral("indexFiles"), QStyle::SP_FileDialogContentsView},
        {QStringLiteral("folderSizes"), QStyle::SP_DriveHDIcon},
        {QStringLiteral("saveWorkspace"), QStyle::SP_DialogSaveButton},
        {QStringLiteral("fullScreen"), QStyle::SP_DialogOkButton},
        {QStringLiteral("compact"), QStyle::SP_DialogDiscardButton},
        {QStringLiteral("customizeToolbars"), QStyle::SP_DialogResetButton},
        {QStringLiteral("fileColors"), QStyle::SP_DialogApplyButton},
        {QStringLiteral("zoomIn"), QStyle::SP_FileDialogContentsView},
        {QStringLiteral("zoomOut"), QStyle::SP_FileDialogContentsView},
        {QStringLiteral("zoomReset"), QStyle::SP_BrowserReload},
    };
    const auto it = standardIcons.constFind(id);
    return it != standardIcons.constEnd() ? style()->standardIcon(it.value()) : QIcon{};
}

namespace {

// Legacy generated drive bar: it used to be drawn from these settings keys
// instead of a ToolbarDef. Fold them into toolbars.json once and drop the
// keys, so deleting the def later cannot be undone by stale settings.
QList<ToolbarDef> migrateLegacyDriveBar(const QList<ToolbarDef>& defs)
{
    Settings& settings = Settings::instance();
    const QString positionKey = QStringLiteral("toolbars/driveBar");
    const QString iconSizeKey = QStringLiteral("toolbars/driveBarIconSize");
    const QString textModeKey = QStringLiteral("toolbars/driveBarTextMode");
    const QStringList toolbarKeys = settings.keys(QStringLiteral("toolbars"));
    if (!toolbarKeys.contains(QStringLiteral("driveBar"))
        && !toolbarKeys.contains(QStringLiteral("driveBarIconSize"))
        && !toolbarKeys.contains(QStringLiteral("driveBarTextMode")))
    {
        return defs;
    }

    QList<ToolbarDef> result = defs;
    const bool hasDynamicDrives = std::any_of(result.cbegin(), result.cend(), [](const ToolbarDef& def) {
        return def.dynamicDrives;
    });
    bool changed = false;
    if (!hasDynamicDrives)
    {
        ToolbarDef drives;
        drives.name = QStringLiteral("Drives");
        const auto nameTaken = [&result](const QString& candidate) {
            return std::any_of(result.cbegin(), result.cend(), [&candidate](const ToolbarDef& def) {
                return def.name.compare(candidate, Qt::CaseInsensitive) == 0;
            });
        };
        int suffix = 2;
        while (nameTaken(drives.name))
        {
            drives.name = QStringLiteral("Drives (%1)").arg(suffix++);
        }
        drives.dynamicDrives = true;
        const QString legacyPosition = settings.value(positionKey).toString();
        drives.position = legacyPosition == QStringLiteral("bottom") ? QStringLiteral("bottom")
                                                                     : QStringLiteral("top");
        // The bar used to be drawn only for top/bottom; "off" (or a missing
        // position key) keeps it hidden but the def is still materialized so
        // it can be enabled later from the toolbar editor.
        drives.visible = legacyPosition == QStringLiteral("top")
                         || legacyPosition == QStringLiteral("bottom");
        // ToolbarDefinitions::load() only accepts these icon sizes; snap
        // anything else (e.g. the old 16..64 clamp) to the nearest one so
        // the saved def survives a reload unchanged. 0 stays Auto.
        const int legacyIconSize = settings.value(iconSizeKey, 0).toInt();
        const auto nearestIconSize = [](int value) {
            if (value <= 0) {
                return 0;
            }
            constexpr int sizes[] = {16, 24, 32, 48};
            int best = sizes[0];
            for (const int size : sizes) {
                const int distance = qAbs(size - value);
                const int bestDistance = qAbs(best - value);
                if (distance < bestDistance || (distance == bestDistance && size > best)) {
                    best = size;
                }
            }
            return best;
        };
        drives.iconSize = nearestIconSize(legacyIconSize);
        drives.textMode = qBound(0, settings.value(textModeKey, 1).toInt(), 2);
        drives.breakBefore = true;
        result.append(drives);
        changed = true;
    }

    if (changed && !ToolbarDefinitions::save(result))
    {
        return result; // Retry on the next start (legacy keys kept).
    }
    settings.remove(positionKey);
    settings.remove(iconSizeKey);
    settings.remove(textModeKey);
    return result;
}

} // namespace

void MainWindow::rebuildToolbar()
{
    if (m_toolbarHost == nullptr)
    {
        return;
    }
    QList<ToolbarDef> defs = ToolbarDefinitions::load();
    const QStringList configFiles{ToolbarDefinitions::filePath(),
                                  ToolbarDefinitions::filePath() + QStringLiteral(".bak"),
                                  ToolbarDefinitions::legacyFilePath(),
                                  ToolbarDefinitions::legacyFilePath() + QStringLiteral(".bak")};
    const bool hasConfiguration = std::any_of(configFiles.cbegin(), configFiles.cend(), [](const QString& path) {
        return QFileInfo::exists(path);
    });
    if (defs.isEmpty() && !hasConfiguration)
    {
        defs = ToolbarDefinitions::defaultMainToolbar();
    }
    const bool mayApplyLegacyMigrations = !defs.isEmpty() || !hasConfiguration;
    if (mayApplyLegacyMigrations)
    {
        defs = migrateLegacyMiddleBar(defs);
        defs = migrateLegacyDriveBar(defs);
    }
    m_toolbarHost->rebuild(this, defs);
    refreshMiddleBar(defs);
    fixMiddleSplitter();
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

    auto* focusCommandLineAction = new QAction(tr("Focus Command Line"), this);
    focusCommandLineAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+K")));
    focusCommandLineAction->setToolTip(tr("Focus Command Line (Ctrl+K)"));
    connect(focusCommandLineAction, &QAction::triggered, this, [this] {
        if (m_commandLineBar != nullptr && m_commandLineBar->isVisible())
        {
            m_commandLineBar->focusLine();
        }
        else if (m_commandLineEdit != nullptr && m_commandLineEdit->isVisible())
        {
            m_commandLineEdit->setFocus(Qt::ShortcutFocusReason);
        }
    });

    // F6 stays bound to Move below (Total Commander convention); panel
    // focus cycles with Tab (in the panel views) and Shift+F6 (previous
    // pane, wrapping across every visible pane).
    auto* previousPanelShortcut = new QShortcut(QKeySequence(QStringLiteral("Shift+F6")), this);
    previousPanelShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(previousPanelShortcut, &QShortcut::activated, this, [this] { cyclePanelFocus(-1); });

    auto* orientationAction = new QAction(tr("Toggle Panel Arrangement"), this);
    orientationAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+L")));
    connect(orientationAction, &QAction::triggered, this, &MainWindow::toggleSplitOrientation);

    m_fourPanesAction = new QAction(tr("Four Panels"), this);
    m_fourPanesAction->setCheckable(true);
    m_fourPanesAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+Q")));
    connect(m_fourPanesAction, &QAction::toggled, this, [this](bool checked) { setPaneCount(checked ? 4 : 2); });

    // OneCommander-style column mode. Qt::Key_QuoteLeft is the physical
    // backtick key (the Russian "Ё" position reports the same key code), and
    // shortcuts/columnMode can rebind it from the Settings dialog.
    m_columnModeAction = new QAction(tr("OneCommander Mode"), this);
    m_columnModeAction->setCheckable(true);
    m_columnModeAction->setShortcut(QKeySequence(Qt::Key_QuoteLeft));
    connect(m_columnModeAction, &QAction::toggled, this, &MainWindow::toggleColumnMode);

    auto* copyAction = new QAction(tr("Copy to Other Panel"), this);
    copyAction->setShortcut(QKeySequence(Qt::Key_F5));
    connect(copyAction, &QAction::triggered, this, &MainWindow::copySelected);

    auto* moveAction = new QAction(tr("Move to Other Panel"), this);
    moveAction->setShortcut(QKeySequence(Qt::Key_F6));
    connect(moveAction, &QAction::triggered, this, &MainWindow::moveSelected);

    auto* copyMultipleAction = new QAction(tr("Copy to Multiple Targets..."), this);
    connect(copyMultipleAction, &QAction::triggered, this, &MainWindow::copyToMultipleTargets);

    auto* addToCollectionAction = new QAction(tr("Add Selected to Collection..."), this);
    connect(addToCollectionAction, &QAction::triggered, this, &MainWindow::addSelectedToCollection);

    auto* viewAction = new QAction(tr("View"), this);
    viewAction->setShortcut(QKeySequence(Qt::Key_F3));
    connect(viewAction, &QAction::triggered, this, &MainWindow::viewSelected);

    auto* editAction = new QAction(tr("Edit"), this);
    editAction->setShortcut(QKeySequence(Qt::Key_F4));
    connect(editAction, &QAction::triggered, this, &MainWindow::editSelected);

    // TC default.bar view-mode / tree buttons: toolbar-only anchors that
    // switch the active panel's view mode directly (the parameterized
    // setViewMode dispatch has no registered anchor and would be dead).
    const auto makeViewModeAction = [this](const char* text, int mode) {
        auto* action = new QAction(tr(text), this);
        connect(action, &QAction::triggered, this, [this, mode] {
            if (m_activePanel != nullptr)
            {
                m_activePanel->restoreViewMode(mode);
            }
        });
        return action;
    };
    auto* briefViewAction = makeViewModeAction("List View", PanelWidget::ListMode);
    auto* detailsViewAction = makeViewModeAction("Details View", PanelWidget::DetailsMode);
    auto* thumbsViewAction = makeViewModeAction("Thumbnails View", PanelWidget::ThumbnailsMode);

    auto* separateTreeAction = new QAction(tr("Separate Tree"), this);
    connect(separateTreeAction, &QAction::triggered, this, [this] {
        if (m_activePanel != nullptr)
        {
            m_activePanel->toggleDirectoryTree();
        }
    });

    auto* unpackArchiveAction = new QAction(tr("Unpack Archive"), this);
    connect(unpackArchiveAction, &QAction::triggered, this, &MainWindow::unpackSelectedArchive);

    auto* networkConnectAction = new QAction(tr("Connect to Server..."), this);
    connect(networkConnectAction, &QAction::triggered, this, &MainWindow::openNetworkConnect);
    auto* networkConnectNewAction = new QAction(tr("New Network Connection..."), this);
    connect(networkConnectNewAction, &QAction::triggered, this, &MainWindow::openNetworkConnect);

    auto* copyFullNamesAction = new QAction(tr("Copy Full Names to Clipboard"), this);
    connect(copyFullNamesAction, &QAction::triggered, this, [this] {
        if (m_activePanel == nullptr)
        {
            return;
        }
        const QStringList paths = m_activePanel->selectedOrCursorPaths();
        if (paths.isEmpty())
        {
            statusBar()->showMessage(tr("Nothing selected"), 2000);
            return;
        }
        QStringList names;
        names.reserve(paths.size());
        for (const QString& path : paths)
        {
            names.append(QDir::toNativeSeparators(QDir::cleanPath(path)));
        }
        QApplication::clipboard()->setText(names.join(u'\n'));
        statusBar()->showMessage(tr("Copied %n name(s) with full path", nullptr, paths.size()), 2500);
    });

    auto* toggleViewerAction = new QAction(tr("Toggle Viewer"), this);
    toggleViewerAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Q));
    toggleViewerAction->setToolTip(tr("Toggle Viewer (Ctrl+Q)"));
    connect(toggleViewerAction, &QAction::triggered, this, &MainWindow::toggleViewer);

    auto* flatViewAction = new QAction(tr("Flat View"), this);
    flatViewAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+B")));
    connect(flatViewAction, &QAction::triggered, this, [this] {
        if (m_activePanel != nullptr)
        {
            m_activePanel->toggleFlatView();
        }
    });

    auto* driveLeftAction = new QAction(tr("Select Drive (Left Panel)"), this);
    driveLeftAction->setShortcut(QKeySequence(Qt::ALT | Qt::Key_F1));
    connect(driveLeftAction, &QAction::triggered, this, [this] {
        if (PanelTabs* tabs = m_panes[0]; tabs != nullptr && tabs->currentPanel() != nullptr)
        {
            tabs->currentPanel()->showDriveMenu();
        }
    });

    auto* driveRightAction = new QAction(tr("Select Drive (Right Panel)"), this);
    driveRightAction->setShortcut(QKeySequence(Qt::ALT | Qt::Key_F2));
    connect(driveRightAction, &QAction::triggered, this, [this] {
        PanelWidget* panel = nullptr;
        if (m_panes[1] != nullptr)
        {
            panel = m_panes[1]->currentPanel();
        }
        if (panel == nullptr)
        {
            panel = m_activePanel;
        }
        if (panel != nullptr)
        {
            panel->showDriveMenu();
        }
    });

    // Parameter-only command: ToolbarHost dispatches a button's parameters
    // through dispatchToolbarCommand() ("goToPath" + {path}) before ever
    // triggering the registered action, but it only clones/enables buttons
    // whose id has a registered action — so register a no-op anchor here.
    auto* goToPathAction = new QAction(tr("Go to Path"), this);
    goToPathAction->setToolTip(tr("Go to the folder given by the button parameters"));
    goToPathAction->setIcon(toolbarActionIcon(QStringLiteral("goToPath")));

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

    auto* selectRegexAction = new QAction(tr("Select by Regular Expression..."), this);
    selectRegexAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+R")));
    connect(selectRegexAction, &QAction::triggered, this, &MainWindow::selectByRegex);

    auto* invertAction = new QAction(tr("Invert Selection"), this);
    invertAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+I")));
    connect(invertAction, &QAction::triggered, this, &MainWindow::invertSelection);

    auto* findAction = new QAction(tr("Find Files..."), this);
    findAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+F")));
    connect(findAction, &QAction::triggered, this, &MainWindow::openFindDialog);

    // Ctrl+F: DOpus style Find panel (live regex/wildcard name filter +
    // recursive search). Rebindable in Settings > Hotkeys as "findPanel".
    auto* findPanelAction = new QAction(tr("Find Panel"), this);
    findPanelAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+F")));
    connect(findPanelAction, &QAction::triggered, this, &MainWindow::toggleFindPanel);
    m_findPanelAction = findPanelAction;

    auto* multiRenameAction = new QAction(tr("Multi Rename..."), this);
    multiRenameAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+M")));
    connect(multiRenameAction, &QAction::triggered, this, &MainWindow::openMultiRename);

    auto* createArchiveAction = new QAction(tr("Create Archive from Selected..."), this);
    connect(createArchiveAction, &QAction::triggered, this, &MainWindow::createArchiveFromSelected);
    auto* testArchiveAction = new QAction(tr("Test Archive..."), this);
    connect(testArchiveAction, &QAction::triggered, this, &MainWindow::testSelectedArchive);
    auto* archivePropertiesAction = new QAction(tr("Archive Properties..."), this);
    connect(archivePropertiesAction, &QAction::triggered, this, &MainWindow::showArchiveProperties);
    auto* replaceInArchiveAction = new QAction(tr("Replace in Archive..."), this);
    connect(replaceInArchiveAction, &QAction::triggered, this, &MainWindow::replaceInArchiveSelected);
    auto* addFilesToArchiveAction = new QAction(tr("Add Files to Archive..."), this);
    connect(addFilesToArchiveAction, &QAction::triggered, this, &MainWindow::addFilesToCurrentArchive);
    auto* deleteFromArchiveAction = new QAction(tr("Delete from Archive..."), this);
    connect(deleteFromArchiveAction, &QAction::triggered, this, [this] { deleteSelectedFromArchive(); });
    auto* renameInArchiveAction = new QAction(tr("Rename in Archive..."), this);
    connect(renameInArchiveAction, &QAction::triggered, this, [this] { renameSelectedInArchive(); });

    auto* hashAction = new QAction(tr("Calculate Hashes..."), this);
    hashAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+H")));
    connect(hashAction, &QAction::triggered, this, &MainWindow::openHashDialog);

    auto* convertImagesAction = new QAction(tr("Convert Images..."), this);
    connect(convertImagesAction, &QAction::triggered, this, [this] {
        const QStringList selected = m_activePanel != nullptr ? m_activePanel->selectedPaths() : QStringList{};
        (void)ImageConverterDialog::convertImages(selected, this);
    });

    auto* lanTransferAction = new QAction(tr("Send via LAN..."), this);
    connect(lanTransferAction, &QAction::triggered, this, [this] {
        const QStringList selected = m_activePanel != nullptr ? m_activePanel->selectedPaths() : QStringList{};
        auto* dialog = new LanTransferDialog(selected, this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog, &LanTransferDialog::filesReceived, this, [this](const QStringList&) { refreshAllPanes(); });
        dialog->show();
    });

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

    auto* diskToolsAction = new QAction(tr("Disk Tools..."), this);
    connect(diskToolsAction, &QAction::triggered, this, &MainWindow::openDiskTools);

    auto* folderIntelligenceAction = new QAction(tr("Folder Intelligence..."), this);
    connect(folderIntelligenceAction, &QAction::triggered, this, &MainWindow::openFolderIntelligence);

    auto* syncAction = new QAction(tr("Synchronize Directories..."), this);
    connect(syncAction, &QAction::triggered, this, &MainWindow::openSyncDialog);

    auto* gitHistoryAction = new QAction(tr("Git History..."), this);
    connect(gitHistoryAction, &QAction::triggered, this, &MainWindow::openGitHistory);

    auto* gitPullAction = new QAction(tr("Git Pull"), this);
    connect(gitPullAction, &QAction::triggered, this, &MainWindow::gitPull);

    auto* gitPushAction = new QAction(tr("Git Push"), this);
    connect(gitPushAction, &QAction::triggered, this, &MainWindow::gitPush);

    auto* perfMonitorAction = new QAction(tr("Performance Monitor..."), this);
    connect(perfMonitorAction, &QAction::triggered, this, &MainWindow::openPerfMonitor);

    auto* treeExportAction = new QAction(tr("Export Directory Tree..."), this);
    connect(treeExportAction, &QAction::triggered, this, &MainWindow::openTreeExport);

    auto* createSymlinkAction = new QAction(tr("Create Symbolic Link..."), this);
    connect(createSymlinkAction, &QAction::triggered, this, &MainWindow::createSymlinkSelected);

    auto* createJunctionAction = new QAction(tr("Create Junction..."), this);
    connect(createJunctionAction, &QAction::triggered, this, &MainWindow::createJunctionSelected);

    auto* createHardLinkAction = new QAction(tr("Create Hard Link..."), this);
    connect(createHardLinkAction, &QAction::triggered, this, &MainWindow::createHardLinkSelected);

    auto* lockingAction = new QAction(tr("Show Locking Processes..."), this);
    connect(lockingAction, &QAction::triggered, this, &MainWindow::showLockingProcesses);

    auto* compareFilesAction = new QAction(tr("Compare Files..."), this);
    connect(compareFilesAction, &QAction::triggered, this, &MainWindow::compareFiles);

    auto* undoAction = new QAction(tr("Undo Last Operation"), this);
    undoAction->setShortcut(QKeySequence::Undo);
    connect(undoAction, &QAction::triggered, this, &MainWindow::undoLastOperation);

    auto* redoAction = new QAction(tr("Redo Last Operation"), this);
    redoAction->setShortcut(QKeySequence::Redo);
    redoAction->setEnabled(m_queue->canRedo());
    connect(redoAction, &QAction::triggered, this, &MainWindow::redoLastOperation);
    connect(m_queue, &OperationQueue::redoStackChanged, redoAction,
            [this, redoAction] { redoAction->setEnabled(m_queue->canRedo()); });

    auto* historyAction = new QAction(tr("Operation History..."), this);
    connect(historyAction, &QAction::triggered, this, [this] {
        auto* dialog = new OperationHistoryDialog(this);
        connect(dialog, &OperationHistoryDialog::retryRequested, this,
                [this](OperationRequest request) { m_queue->enqueue(std::move(request)); });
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

    auto* userMenuAction = new QAction(tr("User Menu..."), this);
    userMenuAction->setShortcut(QKeySequence(Qt::Key_F9));
    connect(userMenuAction, &QAction::triggered, this, &MainWindow::showUserMenuPopup);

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

    auto* copyFilesAction = new QAction(tr("Copy"), this);
    copyFilesAction->setShortcut(QKeySequence::Copy);
    connect(copyFilesAction, &QAction::triggered, this, [this] { copyFilesToClipboard(false); });

    auto* cutFilesAction = new QAction(tr("Cut"), this);
    cutFilesAction->setShortcut(QKeySequence::Cut);
    connect(cutFilesAction, &QAction::triggered, this, [this] { copyFilesToClipboard(true); });

    auto* pasteFilesAction = new QAction(tr("Paste"), this);
    pasteFilesAction->setShortcut(QKeySequence::Paste);
    connect(pasteFilesAction, &QAction::triggered, this, &MainWindow::pasteFilesFromClipboard);

    auto* duplicateAction = new QAction(tr("Duplicate"), this);
    duplicateAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+D")));
    connect(duplicateAction, &QAction::triggered, this, &MainWindow::duplicateSelected);

    auto* shortcutAction = new QAction(tr("Create Shortcut..."), this);
    connect(shortcutAction, &QAction::triggered, this, &MainWindow::createShortcutSelected);

    auto* attributesAction = new QAction(tr("Change Attributes..."), this);
    attributesAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+A")));
    connect(attributesAction, &QAction::triggered, this, &MainWindow::changeAttributesSelected);

    auto* runAsAdminAction = new QAction(tr("Run as Administrator"), this);
    runAsAdminAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+Return")));
    connect(runAsAdminAction, &QAction::triggered, this, &MainWindow::runAsAdministratorSelected);

    auto* terminalAction = new QAction(tr("Open Terminal Here"), this);
    terminalAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Alt+T")));
    connect(terminalAction, &QAction::triggered, this, &MainWindow::openTerminal);

    auto* embeddedTerminalAction = new QAction(tr("Toggle Embedded Terminal"), this);
    embeddedTerminalAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+`")));
    connect(embeddedTerminalAction, &QAction::triggered, this, &MainWindow::toggleTerminalDock);

    auto* gitBashAction = new QAction(tr("Open Git Bash Here"), this);
    connect(gitBashAction, &QAction::triggered, this, [this] {
        if (m_activePanel != nullptr)
        {
            openGitBashIn(m_activePanel->currentPath());
        }
    });

    // No Ctrl+Q shortcut: it toggles the viewer (see toggleViewerAction).
    auto* quitAction = new QAction(tr("Quit"), this);
    connect(quitAction, &QAction::triggered, this, [this] {
        m_quitRequested = true; // bypass minimize-to-tray
        close();
    });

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
        if (auto* existing = findChild<ProfileDialog*>())
        {
            existing->show();
            existing->raise();
            existing->activateWindow();
            return;
        }
        auto* dialog = new ProfileDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowModality(Qt::NonModal);
        dialog->show();
    });

    auto* aboutAction = new QAction(tr("About FileCommander"), this);
    connect(aboutAction, &QAction::triggered, this, [this] {
        QMessageBox::about(this,
                           tr("About FileCommander"),
                           tr("FileCommander 1.1.0\nA fast native Windows file manager."));
    });

    auto* keyboardShortcutsAction = new QAction(tr("Keyboard Shortcuts"), this);
    connect(keyboardShortcutsAction, &QAction::triggered, this, &MainWindow::showKeyboardShortcuts);

    QMenu* fileMenu = menuBar()->addMenu(tr("&File"));
    menuBar()->setProperty("fcAppearanceId", QStringLiteral("main.menuBar"));
    fileMenu->addAction(undoAction);
    fileMenu->addAction(redoAction);
    fileMenu->addSeparator();
    fileMenu->addAction(viewAction);
    fileMenu->addAction(editAction);
    fileMenu->addAction(toggleViewerAction);
    fileMenu->addAction(flatViewAction);
    fileMenu->addAction(copyAction);
    fileMenu->addAction(copyMultipleAction);
    fileMenu->addAction(moveAction);
    fileMenu->addAction(addToCollectionAction);
    fileMenu->addAction(duplicateAction);
    fileMenu->addSeparator();
    fileMenu->addAction(copyFilesAction);
    fileMenu->addAction(cutFilesAction);
    fileMenu->addAction(pasteFilesAction);
    fileMenu->addSeparator();
    fileMenu->addAction(newFolderAction);
    fileMenu->addAction(newFileAction);
    fileMenu->addAction(renameAction);
    fileMenu->addAction(deleteAction);
    fileMenu->addAction(permanentDeleteAction);
    fileMenu->addSeparator();
    fileMenu->addAction(openWithAction);
    fileMenu->addAction(runAsAdminAction);
    fileMenu->addAction(shortcutAction);
    fileMenu->addAction(createSymlinkAction);
    fileMenu->addAction(createJunctionAction);
    fileMenu->addAction(createHardLinkAction);
    fileMenu->addAction(lockingAction);
    {
        QMenu* sendToMenu = fileMenu->addMenu(tr("Send to"));
        connect(sendToMenu, &QMenu::aboutToShow, this, [this, sendToMenu] {
            sendToMenu->clear();
            const QList<win::SendToItem> items = win::sendToItems();
            bool any = false;
            for (const win::SendToItem& item : items)
            {
                if (item.name.compare(QStringLiteral("desktop.ini"), Qt::CaseInsensitive) == 0)
                {
                    continue;
                }
                any = true;
                QString label = QFileInfo(item.path).completeBaseName();
                if (label.isEmpty())
                {
                    label = item.name;
                }
                QAction* action = sendToMenu->addAction(label);
                connect(action, &QAction::triggered, this, [this, target = item.path] { sendToSelected(target); });
            }
            if (!any)
            {
                QAction* empty = sendToMenu->addAction(tr("(none)"));
                empty->setEnabled(false);
            }
        });
    }
    fileMenu->addAction(attributesAction);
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
    selectionMenu->addAction(selectRegexAction);
    selectionMenu->addAction(invertAction);

    // Conventional menu order: File / Selection / View / Tools / ...
    // (createViewMenu used to run at the very end, appending View last.
    // It only depends on the docks created before createActions, so it
    // is safe to build here.)
    createViewMenu();

    // Performance toggles, persisted in Settings and observed by the
    // panels (folder sizes) and the Find dialog (file index).
    auto* indexFilesAction = new QAction(tr("Index Files"), this);
    indexFilesAction->setCheckable(true);
    indexFilesAction->setChecked(
        Settings::instance().value(QLatin1String(settingsKey::behaviorIndexFiles), true).toBool());
    connect(indexFilesAction, &QAction::toggled, this, [](bool checked) {
        Settings::instance().setValue(QLatin1String(settingsKey::behaviorIndexFiles), checked);
    });

    auto* folderSizesAction = new QAction(tr("Calculate Folder Sizes"), this);
    folderSizesAction->setCheckable(true);
    folderSizesAction->setChecked(
        Settings::instance().value(QLatin1String(settingsKey::behaviorCountFolderSizes), false).toBool());
    connect(folderSizesAction, &QAction::toggled, this, [](bool checked) {
        Settings::instance().setValue(QLatin1String(settingsKey::behaviorCountFolderSizes), checked);
    });

    QMenu* toolsMenu = menuBar()->addMenu(tr("&Tools"));
    toolsMenu->addAction(commandPaletteAction);
    toolsMenu->addSeparator();
    toolsMenu->addAction(indexFilesAction);
    toolsMenu->addAction(folderSizesAction);
    toolsMenu->addSeparator();
    toolsMenu->addAction(findPanelAction);
    toolsMenu->addAction(findAction);
    toolsMenu->addAction(multiRenameAction);
    toolsMenu->addAction(createArchiveAction);
    toolsMenu->addAction(testArchiveAction);
    toolsMenu->addAction(archivePropertiesAction);
    toolsMenu->addAction(addFilesToArchiveAction);
    toolsMenu->addAction(deleteFromArchiveAction);
    toolsMenu->addAction(renameInArchiveAction);
    toolsMenu->addAction(replaceInArchiveAction);
    toolsMenu->addAction(hashAction);
    toolsMenu->addAction(convertImagesAction);
    toolsMenu->addAction(gitBashAction);
    toolsMenu->addAction(lanTransferAction);
    toolsMenu->addAction(exportAction);
    toolsMenu->addAction(diskAnalyzerAction);
    toolsMenu->addAction(diskToolsAction);
    toolsMenu->addAction(folderIntelligenceAction);
    toolsMenu->addAction(syncAction);
    toolsMenu->addAction(gitHistoryAction);
    toolsMenu->addAction(gitPullAction);
    toolsMenu->addAction(gitPushAction);
    toolsMenu->addAction(perfMonitorAction);
    toolsMenu->addAction(treeExportAction);
    toolsMenu->addAction(compareAction);
    toolsMenu->addAction(developerToolsAction);
    toolsMenu->addAction(compareFilesAction);
    toolsMenu->addAction(historyAction);
    toolsMenu->addAction(wipeAction);
    toolsMenu->addAction(splitAction);
    toolsMenu->addAction(combineAction);
    toolsMenu->addAction(streamsAction);

    // Keep archive actions in step with the same applicability checks their
    // handlers perform (single selected archive file vs open archive panel).
    connect(toolsMenu, &QMenu::aboutToShow, this,
            [this, testArchiveAction, archivePropertiesAction, addFilesToArchiveAction,
             deleteFromArchiveAction, renameInArchiveAction, replaceInArchiveAction] {
                PanelWidget* panel = m_activePanel;
                const bool singleArchiveFile = !singleSelectedArchivePath(panel).isEmpty();
                testArchiveAction->setEnabled(singleArchiveFile);
                archivePropertiesAction->setEnabled(singleArchiveFile);

                const bool archivePanel = panel != nullptr && panel->isArchivePath();
                const ArchiveLocation currentLocation =
                    archivePanel ? parseArchivePath(panel->currentPath()) : ArchiveLocation{};
                addFilesToArchiveAction->setEnabled(archivePanel && currentLocation.isArchive);

                const QStringList selected =
                    panel != nullptr ? panel->selectedPaths() : QStringList{};
                bool canDeleteEntries = archivePanel && !selected.isEmpty();
                QString archiveFile;
                if (canDeleteEntries)
                {
                    for (const QString& selectedPath : selected)
                    {
                        const ArchiveLocation location = parseArchivePath(selectedPath);
                        if (!location.isArchive || location.inner.isEmpty())
                        {
                            canDeleteEntries = false;
                            break;
                        }
                        if (archiveFile.isEmpty())
                        {
                            archiveFile = location.archiveFile;
                        }
                        else if (QDir::cleanPath(location.archiveFile)
                                     .compare(QDir::cleanPath(archiveFile), Qt::CaseInsensitive)
                                 != 0)
                        {
                            canDeleteEntries = false;
                            break;
                        }
                    }
                }
                deleteFromArchiveAction->setEnabled(canDeleteEntries);

                bool canEditEntry = false;
                if (archivePanel && selected.size() == 1)
                {
                    const ArchiveLocation location = parseArchivePath(selected.first());
                    canEditEntry = location.isArchive && !location.inner.isEmpty();
                }
                renameInArchiveAction->setEnabled(canEditEntry);
                replaceInArchiveAction->setEnabled(canEditEntry);
            });

    QMenu* navigationMenu = menuBar()->addMenu(tr("&Navigation"));
    navigationMenu->addAction(backAction);
    navigationMenu->addAction(forwardAction);
    navigationMenu->addAction(upAction);
    navigationMenu->addAction(refreshAction);
    navigationMenu->addSeparator();
    navigationMenu->addAction(addressAction);
    navigationMenu->addAction(driveLeftAction);
    navigationMenu->addAction(driveRightAction);
    navigationMenu->addAction(pastePathAction);
    navigationMenu->addAction(orientationAction);
    navigationMenu->addAction(m_columnModeAction);
    navigationMenu->addAction(m_fourPanesAction);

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

    // Help last, per Windows convention.
    QMenu* helpMenu = menuBar()->addMenu(tr("&Help"));
    helpMenu->addAction(keyboardShortcutsAction);
    helpMenu->addAction(aboutAction);

    registerToolbarAction(QStringLiteral("back"), backAction);
    registerToolbarAction(QStringLiteral("forward"), forwardAction);
    registerToolbarAction(QStringLiteral("up"), upAction);
    registerToolbarAction(QStringLiteral("refresh"), refreshAction);
    registerToolbarAction(QStringLiteral("copy"), copyAction);
    registerToolbarAction(QStringLiteral("copyMultiple"), copyMultipleAction);
    registerToolbarAction(QStringLiteral("move"), moveAction);
    registerToolbarAction(QStringLiteral("delete"), deleteAction);
    registerToolbarAction(QStringLiteral("view"), viewAction);
    registerToolbarAction(QStringLiteral("edit"), editAction);
    registerToolbarAction(QStringLiteral("settings"), settingsAction);
    registerToolbarAction(QStringLiteral("duplicate"), duplicateAction);
    registerToolbarAction(QStringLiteral("copyfiles"), copyFilesAction);
    registerToolbarAction(QStringLiteral("cutfiles"), cutFilesAction);
    registerToolbarAction(QStringLiteral("pastefiles"), pasteFilesAction);
    registerToolbarAction(QStringLiteral("attributes"), attributesAction);
    registerToolbarAction(QStringLiteral("runas"), runAsAdminAction);
    registerToolbarAction(QStringLiteral("shortcut"), shortcutAction);

    // Every other MainWindow action is also available on toolbars (the
    // Settings "Action Icons" section and the toolbar editors list them).
    registerToolbarAction(QStringLiteral("address"), addressAction);
    registerToolbarAction(QStringLiteral("focusCommandLine"), focusCommandLineAction);
    registerToolbarAction(QStringLiteral("orientation"), orientationAction);
    registerToolbarAction(QStringLiteral("columnMode"), m_columnModeAction);
    registerToolbarAction(QStringLiteral("fourPanes"), m_fourPanesAction);
    registerToolbarAction(QStringLiteral("addToCollection"), addToCollectionAction);
    registerToolbarAction(QStringLiteral("toggleViewer"), toggleViewerAction);
    registerToolbarAction(QStringLiteral("flatView"), flatViewAction);
    registerToolbarAction(QStringLiteral("briefView"), briefViewAction);
    registerToolbarAction(QStringLiteral("detailsView"), detailsViewAction);
    registerToolbarAction(QStringLiteral("thumbsView"), thumbsViewAction);
    registerToolbarAction(QStringLiteral("separateTree"), separateTreeAction);
    registerToolbarAction(QStringLiteral("unpackArchive"), unpackArchiveAction);
    registerToolbarAction(QStringLiteral("networkConnect"), networkConnectAction);
    registerToolbarAction(QStringLiteral("networkConnectNew"), networkConnectNewAction);
    registerToolbarAction(QStringLiteral("copyFullNames"), copyFullNamesAction);
    registerToolbarAction(QStringLiteral("driveLeft"), driveLeftAction);
    registerToolbarAction(QStringLiteral("driveRight"), driveRightAction);
    registerToolbarAction(QStringLiteral("goToPath"), goToPathAction);
    registerToolbarAction(QStringLiteral("newFolder"), newFolderAction);
    registerToolbarAction(QStringLiteral("rename"), renameAction);
    registerToolbarAction(QStringLiteral("permanentDelete"), permanentDeleteAction);
    registerToolbarAction(QStringLiteral("newFile"), newFileAction);
    registerToolbarAction(QStringLiteral("openWith"), openWithAction);
    registerToolbarAction(QStringLiteral("properties"), propertiesAction);
    registerToolbarAction(QStringLiteral("selectAll"), selectAllAction);
    registerToolbarAction(QStringLiteral("selectMask"), selectMaskAction);
    registerToolbarAction(QStringLiteral("selectRegex"), selectRegexAction);
    registerToolbarAction(QStringLiteral("invertSelection"), invertAction);
    registerToolbarAction(QStringLiteral("find"), findAction);
    registerToolbarAction(QStringLiteral("multiRename"), multiRenameAction);
    registerToolbarAction(QStringLiteral("createArchive"), createArchiveAction);
    registerToolbarAction(QStringLiteral("replaceInArchive"), replaceInArchiveAction);
    registerToolbarAction(QStringLiteral("addFilesToArchive"), addFilesToArchiveAction);
    registerToolbarAction(QStringLiteral("deleteFromArchive"), deleteFromArchiveAction);
    registerToolbarAction(QStringLiteral("renameInArchive"), renameInArchiveAction);
    registerToolbarAction(QStringLiteral("testArchive"), testArchiveAction);
    registerToolbarAction(QStringLiteral("archiveProperties"), archivePropertiesAction);
    registerToolbarAction(QStringLiteral("hashDialog"), hashAction);
    registerToolbarAction(QStringLiteral("export"), exportAction);
    registerToolbarAction(QStringLiteral("diskAnalyzer"), diskAnalyzerAction);
    registerToolbarAction(QStringLiteral("compareDirs"), compareAction);
    registerToolbarAction(QStringLiteral("developerTools"), developerToolsAction);
    registerToolbarAction(QStringLiteral("diskTools"), diskToolsAction);
    registerToolbarAction(QStringLiteral("folderIntelligence"), folderIntelligenceAction);
    registerToolbarAction(QStringLiteral("sync"), syncAction);
    registerToolbarAction(QStringLiteral("gitHistory"), gitHistoryAction);
    registerToolbarAction(QStringLiteral("gitPull"), gitPullAction);
    registerToolbarAction(QStringLiteral("gitPush"), gitPushAction);
    registerToolbarAction(QStringLiteral("perfMonitor"), perfMonitorAction);
    registerToolbarAction(QStringLiteral("treeExport"), treeExportAction);
    registerToolbarAction(QStringLiteral("createSymlink"), createSymlinkAction);
    registerToolbarAction(QStringLiteral("createJunction"), createJunctionAction);
    registerToolbarAction(QStringLiteral("createHardLink"), createHardLinkAction);
    registerToolbarAction(QStringLiteral("locking"), lockingAction);
    registerToolbarAction(QStringLiteral("compareFiles"), compareFilesAction);
    registerToolbarAction(QStringLiteral("undo"), undoAction);
    registerToolbarAction(QStringLiteral("redo"), redoAction);
    registerToolbarAction(QStringLiteral("history"), historyAction);
    registerToolbarAction(QStringLiteral("wipe"), wipeAction);
    registerToolbarAction(QStringLiteral("split"), splitAction);
    registerToolbarAction(QStringLiteral("combine"), combineAction);
    registerToolbarAction(QStringLiteral("streams"), streamsAction);
    registerToolbarAction(QStringLiteral("commandPalette"), commandPaletteAction);
    registerToolbarAction(QStringLiteral("userMenu"), userMenuAction);
    registerToolbarAction(QStringLiteral("copyPath"), copyPathAction);
    registerToolbarAction(QStringLiteral("copyNames"), copyNamesAction);
    registerToolbarAction(QStringLiteral("copyBaseNames"), copyBaseNamesAction);
    registerToolbarAction(QStringLiteral("pastePath"), pastePathAction);
    registerToolbarAction(QStringLiteral("terminal"), terminalAction);
    registerToolbarAction(QStringLiteral("gitBash"), gitBashAction);
    registerToolbarAction(QStringLiteral("convertImages"), convertImagesAction);
    registerToolbarAction(QStringLiteral("lanTransfer"), lanTransferAction);
    registerToolbarAction(QStringLiteral("embeddedTerminal"), embeddedTerminalAction);
    registerToolbarAction(QStringLiteral("quit"), quitAction);
    registerToolbarAction(QStringLiteral("newWindow"), newWindowAction);
    registerToolbarAction(QStringLiteral("profiles"), profilesAction);
    registerToolbarAction(QStringLiteral("about"), aboutAction);
    registerToolbarAction(QStringLiteral("keyboardShortcuts"), keyboardShortcutsAction);
    registerToolbarAction(QStringLiteral("indexFiles"), indexFilesAction);
    registerToolbarAction(QStringLiteral("folderSizes"), folderSizesAction);
    registerToolbarAction(QStringLiteral("saveWorkspace"), saveWorkspaceAction);

    // Distinct icons per toolbar action: Settings overrides win over the
    // built-in line icons (toolbar clones show these unless a button
    // defines its own custom icon).
    for (auto it = m_toolbarActions.cbegin(); it != m_toolbarActions.cend(); ++it)
    {
        it.value()->setIcon(toolbarActionIcon(it.key()));
    }

    // Customizable hotkeys: Settings key "shortcuts/<id>" wins over the
    // defaults set above; an empty stored value unbinds the action. The
    // Settings dialog Hotkeys page edits these; newTab/closeTab live in
    // PanelTabs and listen separately.
    m_hotkeyActions = {
        {QStringLiteral("quit"), quitAction},
        {QStringLiteral("copy"), copyAction},
        {QStringLiteral("move"), moveAction},
        {QStringLiteral("view"), viewAction},
        {QStringLiteral("edit"), editAction},
        {QStringLiteral("toggleViewer"), toggleViewerAction},
        {QStringLiteral("flatView"), flatViewAction},
        {QStringLiteral("delete"), deleteAction},
        {QStringLiteral("newFolder"), newFolderAction},
        {QStringLiteral("rename"), renameAction},
        {QStringLiteral("duplicate"), duplicateAction},
        {QStringLiteral("find"), findAction},
        {QStringLiteral("findPanel"), findPanelAction},
        {QStringLiteral("refresh"), refreshAction},
        {QStringLiteral("goBack"), backAction},
        {QStringLiteral("goForward"), forwardAction},
        {QStringLiteral("up"), upAction},
        {QStringLiteral("terminal"), terminalAction},
        {QStringLiteral("driveLeft"), driveLeftAction},
        {QStringLiteral("driveRight"), driveRightAction},
        {QStringLiteral("selectAll"), selectAllAction},
        {QStringLiteral("invertSelection"), invertAction},
        {QStringLiteral("multiRename"), multiRenameAction},
        {QStringLiteral("hashDialog"), hashAction},
        {QStringLiteral("diskAnalyzer"), diskAnalyzerAction},
        {QStringLiteral("developerTools"), developerToolsAction},
        {QStringLiteral("userMenu"), userMenuAction},
        // Extended registry: every other permanent action gets a
        // rebindable row on the Hotkeys settings page. Defaults for
        // actions without a baked-in shortcut live in applyHotkeys().
        {QStringLiteral("copyMultiple"), copyMultipleAction},
        {QStringLiteral("addToCollection"), addToCollectionAction},
        {QStringLiteral("permanentDelete"), permanentDeleteAction},
        {QStringLiteral("newFile"), newFileAction},
        {QStringLiteral("openWith"), openWithAction},
        {QStringLiteral("properties"), propertiesAction},
        {QStringLiteral("selectMask"), selectMaskAction},
        {QStringLiteral("selectRegex"), selectRegexAction},
        {QStringLiteral("compareDirs"), compareAction},
        {QStringLiteral("undo"), undoAction},
        {QStringLiteral("redo"), redoAction},
        {QStringLiteral("commandPalette"), commandPaletteAction},
        {QStringLiteral("copyPath"), copyPathAction},
        {QStringLiteral("copyNames"), copyNamesAction},
        {QStringLiteral("copyBaseNames"), copyBaseNamesAction},
        {QStringLiteral("pastePath"), pastePathAction},
        {QStringLiteral("copyFiles"), copyFilesAction},
        {QStringLiteral("cutFiles"), cutFilesAction},
        {QStringLiteral("pasteFiles"), pasteFilesAction},
        {QStringLiteral("shortcut"), shortcutAction},
        {QStringLiteral("attributes"), attributesAction},
        {QStringLiteral("runas"), runAsAdminAction},
        {QStringLiteral("embeddedTerminal"), embeddedTerminalAction},
        {QStringLiteral("gitBash"), gitBashAction},
        {QStringLiteral("convertImages"), convertImagesAction},
        {QStringLiteral("lanTransfer"), lanTransferAction},
        {QStringLiteral("newWindow"), newWindowAction},
        {QStringLiteral("settings"), settingsAction},
        {QStringLiteral("address"), addressAction},
        {QStringLiteral("focusCommandLine"), focusCommandLineAction},
        {QStringLiteral("orientation"), orientationAction},
        {QStringLiteral("columnMode"), m_columnModeAction},
        {QStringLiteral("fourPanes"), m_fourPanesAction},
        {QStringLiteral("createArchive"), createArchiveAction},
        {QStringLiteral("testArchive"), testArchiveAction},
        {QStringLiteral("archiveProperties"), archivePropertiesAction},
        {QStringLiteral("replaceInArchive"), replaceInArchiveAction},
        {QStringLiteral("addFilesToArchive"), addFilesToArchiveAction},
        {QStringLiteral("deleteFromArchive"), deleteFromArchiveAction},
        {QStringLiteral("renameInArchive"), renameInArchiveAction},
        {QStringLiteral("export"), exportAction},
        {QStringLiteral("diskTools"), diskToolsAction},
        {QStringLiteral("folderIntelligence"), folderIntelligenceAction},
        {QStringLiteral("sync"), syncAction},
        {QStringLiteral("gitHistory"), gitHistoryAction},
        {QStringLiteral("gitPull"), gitPullAction},
        {QStringLiteral("gitPush"), gitPushAction},
        {QStringLiteral("perfMonitor"), perfMonitorAction},
        {QStringLiteral("treeExport"), treeExportAction},
        {QStringLiteral("createSymlink"), createSymlinkAction},
        {QStringLiteral("createJunction"), createJunctionAction},
        {QStringLiteral("createHardLink"), createHardLinkAction},
        {QStringLiteral("locking"), lockingAction},
        {QStringLiteral("compareFiles"), compareFilesAction},
        {QStringLiteral("history"), historyAction},
        {QStringLiteral("wipe"), wipeAction},
        {QStringLiteral("split"), splitAction},
        {QStringLiteral("combine"), combineAction},
        {QStringLiteral("streams"), streamsAction},
        {QStringLiteral("profiles"), profilesAction},
        {QStringLiteral("about"), aboutAction},
        {QStringLiteral("keyboardShortcuts"), keyboardShortcutsAction},
        {QStringLiteral("indexFiles"), indexFilesAction},
        {QStringLiteral("folderSizes"), folderSizesAction},
        {QStringLiteral("saveWorkspace"), saveWorkspaceAction},
        {QStringLiteral("operationsDock"),
         m_operationsDock != nullptr ? m_operationsDock->toggleViewAction() : nullptr},
        {QStringLiteral("stagingDock"),
         m_stagingDock != nullptr ? m_stagingDock->toggleViewAction() : nullptr},
    };
    applyHotkeys();
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key.startsWith(QStringLiteral("shortcuts/")))
        {
            applyHotkeys();
        }
    });

    // User-defined toolbars from toolbars.json next to the executable.
    m_toolbarHost = new ToolbarHost(this);
    m_toolbarHost->setActions(m_toolbarActions);
    {
        ToolbarHost::ContextProvider provider;
        provider.activeDirectory = [this] { return m_activePanel ? m_activePanel->currentPath() : QString{}; };
        provider.selectedPaths = [this] { return m_activePanel ? m_activePanel->selectedPaths() : QStringList{}; };
        provider.cursorPath = [this] { return m_activePanel ? m_activePanel->currentItemPath() : QString{}; };
        provider.otherDirectory = [this] {
            PanelWidget* other = otherPanel();
            return other != nullptr ? other->currentPath() : QString{};
        };
        provider.otherSelectedPaths = [this] {
            PanelWidget* other = otherPanel();
            return other != nullptr ? other->selectedPaths() : QStringList{};
        };
        provider.otherCursorPath = [this] {
            PanelWidget* other = otherPanel();
            return other != nullptr ? other->currentItemPath() : QString{};
        };
        const auto panePanel = [this](int paneIndex) -> PanelWidget* {
            return (paneIndex >= 0 && static_cast<std::size_t>(paneIndex) < m_panes.size() && m_panes[paneIndex] != nullptr)
                       ? m_panes[paneIndex]->currentPanel()
                       : nullptr;
        };
        provider.leftDirectory = [this, panePanel] {
            PanelWidget* panel = panePanel(0);
            return panel != nullptr ? panel->currentPath() : QString{};
        };
        provider.rightDirectory = [this, panePanel] {
            PanelWidget* panel = panePanel(1);
            return panel != nullptr ? panel->currentPath() : QString{};
        };
        provider.leftSelectedPaths = [this, panePanel] {
            PanelWidget* panel = panePanel(0);
            return panel != nullptr ? panel->selectedPaths() : QStringList{};
        };
        provider.rightSelectedPaths = [this, panePanel] {
            PanelWidget* panel = panePanel(1);
            return panel != nullptr ? panel->selectedPaths() : QStringList{};
        };
        provider.leftCursorPath = [this, panePanel] {
            PanelWidget* panel = panePanel(0);
            return panel != nullptr ? panel->currentItemPath() : QString{};
        };
        provider.rightCursorPath = [this, panePanel] {
            PanelWidget* panel = panePanel(1);
            return panel != nullptr ? panel->currentItemPath() : QString{};
        };
        m_toolbarHost->setContextProvider(std::move(provider));
    }
    m_toolbarHost->setCommandDispatcher(
        [this](const QString& id, const QStringList& parameters) { return dispatchToolbarCommand(id, parameters); });
    m_toolbarHost->setScriptRunner(
        [this](const QString& path, const QStringList& args, QString* error) {
            return runLuaScript(path, args, error);
        });
    m_toolbarHost->setScriptButtonRunner(
        [this](const ToolbarButtonDef& definition, const QStringList& args,
               const placeholders::Context& snapshot, QString* error) {
            return runToolbarScript(definition, args, snapshot, error);
        });
    m_toolbarHost->setDriveNavigator([this](const QString& rootPath) {
        if (m_activePanel == nullptr)
        {
            return false;
        }
        m_activePanel->navigateTo(rootPath);
        return true;
    });
    m_toolbarHost->setDriveDropHandler(
        [this](const QStringList& paths, const QString& rootPath, bool move) { handleDrop(paths, rootPath, move); });
    m_toolbarHost->setMiddleBarHost(m_middleHost, m_middleLayout);
    m_toolbarHost->setMiddleBarHorizontal(m_outerSplitter != nullptr
                                          && m_outerSplitter->orientation() == Qt::Vertical);
    rebuildToolbar();
}

void MainWindow::showKeyboardShortcuts()
{
    // Generated from the live hotkey registry (so the list can never
    // drift from the actual bindings), plus the fixed QShortcut-only
    // panel/tab/viewer bindings that have no QAction.
    QList<std::pair<QString, QString>> shortcuts;
    for (auto it = m_hotkeyActions.constBegin(); it != m_hotkeyActions.constEnd(); ++it)
    {
        if (it.value() == nullptr || it.value()->shortcuts().isEmpty())
        {
            continue;
        }
        QStringList parts;
        for (const QKeySequence& sequence : it.value()->shortcuts())
        {
            parts.append(sequence.toString(QKeySequence::NativeText));
        }
        QString label = it.value()->text();
        label.replace(QStringLiteral("&&"), QChar(u'\x01'));
        label.remove(QLatin1Char('&'));
        label.replace(QChar(u'\x01'), QLatin1Char('&'));
        shortcuts.append({parts.join(QStringLiteral(", ")), label});
    }
    std::sort(shortcuts.begin(), shortcuts.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    shortcuts.append({QStringLiteral("Tab"), tr("Switch panel focus")});
    shortcuts.append({QStringLiteral("Shift+F6"), tr("Cycle panel focus (previous pane)")});
    shortcuts.append({QStringLiteral("Ctrl+Tab"), tr("Next tab in panel")});
    shortcuts.append({QStringLiteral("Ctrl+1..9"), tr("Select tab 1-9 in panel")});
    shortcuts.append({QStringLiteral("Ctrl+Shift+T"), tr("Directory tree")});
    shortcuts.append({QStringLiteral("Ctrl+F"), tr("Find panel (live filter / search)")});
    shortcuts.append({QStringLiteral("Ctrl+D"), tr("Add bookmark")});
    shortcuts.append({QStringLiteral("Space"), tr("Preview current item in panel view")});
    shortcuts.append({QStringLiteral("Backspace"), tr("Up one level (in panels)")});
    shortcuts.append({QStringLiteral("Ctrl+S"), tr("Save (in viewer/editor only)")});

    auto* dialogStorage = new QDialog(this);
    dialogStorage->setAttribute(Qt::WA_DeleteOnClose);
    dialogStorage->setWindowModality(Qt::NonModal);
    QDialog& dialog = *dialogStorage;
    dialog.setWindowTitle(tr("Keyboard Shortcuts"));
    dialog.resize(520, 420);

    auto* table = new QTableWidget(shortcuts.size(), 2, &dialog);
    table->setHorizontalHeaderLabels({tr("Shortcut"), tr("Action")});
    table->setAccessibleName(tr("Keyboard shortcuts list"));
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    for (int row = 0; row < shortcuts.size(); ++row)
    {
        table->setItem(row, 0, new QTableWidgetItem(shortcuts.at(row).first));
        table->setItem(row, 1, new QTableWidgetItem(shortcuts.at(row).second));
    }

    auto* note = new QLabel(tr("Default bindings; some can be remapped in Settings."), &dialog);
    note->setWordWrap(true);

    auto* closeButton = new QPushButton(tr("Close"), &dialog);
    closeButton->setAccessibleName(tr("Close"));
    connect(closeButton, &QPushButton::clicked, &dialog, &QDialog::accept);

    auto* layout = new QVBoxLayout(&dialog);
    layout->addWidget(table, 1);
    layout->addWidget(note);
    layout->addWidget(closeButton);

    dialog.show();
}

void MainWindow::applyHotkeys()
{
    // Defaults for actions that were created without a baked-in shortcut
    // (see docs/HOTKEYS-FC-AUDIT.md §3; collision-checked against every
    // existing binding). A stored shortcuts/<id> value always wins.
    static const QHash<QString, QKeySequence> kDefaultHotkeys = {
        {QStringLiteral("copyMultiple"), QKeySequence(QStringLiteral("Ctrl+Alt+M"))},
        {QStringLiteral("addToCollection"), QKeySequence(QStringLiteral("Ctrl+Shift+J"))},
        {QStringLiteral("openWith"), QKeySequence(QStringLiteral("Ctrl+Shift+O"))},
        {QStringLiteral("createArchive"), QKeySequence(QStringLiteral("Alt+A"))},
        {QStringLiteral("testArchive"), QKeySequence(QStringLiteral("Alt+Shift+E"))},
        {QStringLiteral("archiveProperties"), QKeySequence(QStringLiteral("Alt+Shift+P"))},
        {QStringLiteral("replaceInArchive"), QKeySequence(QStringLiteral("Ctrl+Alt+E"))},
        {QStringLiteral("addFilesToArchive"), QKeySequence(QStringLiteral("Alt+Shift+A"))},
        {QStringLiteral("deleteFromArchive"), QKeySequence(QStringLiteral("Alt+Shift+D"))},
        {QStringLiteral("renameInArchive"), QKeySequence(QStringLiteral("Ctrl+Alt+R"))},
        {QStringLiteral("convertImages"), QKeySequence(QStringLiteral("Ctrl+Shift+I"))},
        {QStringLiteral("lanTransfer"), QKeySequence(QStringLiteral("Ctrl+Alt+L"))},
        {QStringLiteral("export"), QKeySequence(QStringLiteral("Ctrl+Shift+E"))},
        {QStringLiteral("diskAnalyzer"), QKeySequence(QStringLiteral("Ctrl+Shift+G"))},
        {QStringLiteral("diskTools"), QKeySequence(QStringLiteral("Ctrl+Shift+K"))},
        {QStringLiteral("folderIntelligence"), QKeySequence(QStringLiteral("Alt+Shift+I"))},
        {QStringLiteral("sync"), QKeySequence(QStringLiteral("Alt+Shift+Y"))},
        {QStringLiteral("gitHistory"), QKeySequence(QStringLiteral("Alt+Shift+H"))},
        {QStringLiteral("gitPull"), QKeySequence(QStringLiteral("Alt+Shift+U"))},
        {QStringLiteral("gitPush"), QKeySequence(QStringLiteral("Ctrl+Alt+U"))},
        {QStringLiteral("perfMonitor"), QKeySequence(QStringLiteral("Alt+Shift+F"))},
        {QStringLiteral("treeExport"), QKeySequence(QStringLiteral("Alt+Shift+T"))},
        {QStringLiteral("createSymlink"), QKeySequence(QStringLiteral("Alt+Shift+L"))},
        {QStringLiteral("createJunction"), QKeySequence(QStringLiteral("Alt+Shift+J"))},
        {QStringLiteral("createHardLink"), QKeySequence(QStringLiteral("Ctrl+Alt+H"))},
        {QStringLiteral("locking"), QKeySequence(QStringLiteral("Alt+Shift+K"))},
        {QStringLiteral("compareFiles"), QKeySequence(QStringLiteral("Ctrl+Alt+F"))},
        {QStringLiteral("history"), QKeySequence(QStringLiteral("Ctrl+Shift+Y"))},
        {QStringLiteral("wipe"), QKeySequence(QStringLiteral("Ctrl+Shift+W"))},
        {QStringLiteral("split"), QKeySequence(QStringLiteral("Alt+Shift+S"))},
        {QStringLiteral("combine"), QKeySequence(QStringLiteral("Alt+Shift+B"))},
        {QStringLiteral("streams"), QKeySequence(QStringLiteral("Ctrl+Alt+S"))},
        {QStringLiteral("copyBaseNames"), QKeySequence(QStringLiteral("Ctrl+Alt+B"))},
        {QStringLiteral("pastePath"), QKeySequence(QStringLiteral("Ctrl+Alt+V"))},
        {QStringLiteral("shortcut"), QKeySequence(QStringLiteral("Ctrl+Shift+S"))},
        {QStringLiteral("profiles"), QKeySequence(QStringLiteral("Alt+Shift+R"))},
        {QStringLiteral("about"), QKeySequence(QStringLiteral("Ctrl+Alt+A"))},
        {QStringLiteral("keyboardShortcuts"), QKeySequence(Qt::Key_F1)},
        {QStringLiteral("indexFiles"), QKeySequence(QStringLiteral("Ctrl+Alt+I"))},
        {QStringLiteral("folderSizes"), QKeySequence(QStringLiteral("Alt+Shift+G"))},
        {QStringLiteral("saveWorkspace"), QKeySequence(QStringLiteral("Alt+Shift+W"))},
        {QStringLiteral("gitBash"), QKeySequence(QStringLiteral("Ctrl+Shift+B"))},
        {QStringLiteral("operationsDock"), QKeySequence(QStringLiteral("Alt+Shift+O"))},
        {QStringLiteral("stagingDock"), QKeySequence(QStringLiteral("Ctrl+Alt+J"))},
        {QStringLiteral("columnMode"), QKeySequence(Qt::Key_QuoteLeft)},
    };
    for (auto it = m_hotkeyActions.constBegin(); it != m_hotkeyActions.constEnd(); ++it)
    {
        if (it.value() == nullptr)
        {
            continue;
        }
        const QVariant stored =
            Settings::instance().value(QStringLiteral("shortcuts/%1").arg(it.key()));
        if (!stored.isValid())
        {
            const auto defaultIt = kDefaultHotkeys.constFind(it.key());
            if (defaultIt != kDefaultHotkeys.constEnd())
            {
                it.value()->setShortcut(defaultIt.value());
            }
            continue; // otherwise keep the built-in default from createActions()
        }
        if (it.key() == QStringLiteral("delete"))
        {
            // Delete always mirrors F8 (recycle), even when the stored
            // binding is just "F8" (the Settings dialog default): the
            // plain Delete key must keep working next to F8.
            QList<QKeySequence> sequences;
            if (!stored.toString().isEmpty())
            {
                sequences.append(QKeySequence(stored.toString()));
            }
            else
            {
                sequences.append(QKeySequence(QStringLiteral("F8")));
            }
            const bool hasDeleteKey = std::any_of(sequences.cbegin(), sequences.cend(), [](const QKeySequence& sequence) {
                return sequence == QKeySequence(Qt::Key_Delete);
            });
            if (!hasDeleteKey)
            {
                sequences.append(QKeySequence(Qt::Key_Delete));
            }
            it.value()->setShortcuts(sequences);
            continue;
        }
        it.value()->setShortcut(QKeySequence(stored.toString()));
    }
}

void MainWindow::updateJumpListFromSettings()
{
    if (!m_primary)
    {
        return;
    }
    const QStringList recent =
        Settings::instance().value(QLatin1String(settingsKey::navigationRecent)).toStringList();
    QStringList redacted;
    redacted.reserve(recent.size());
    for (const QString& path : recent)
    {
        redacted.append(fc::redactUrlPassword(path));
    }
    win::updateJumpList(redacted);
}

void MainWindow::updateTrayIcon()
{
    const bool wanted = m_primary
                        && Settings::instance().value(QStringLiteral("behavior/minimizeToTray"), false).toBool()
                        && QSystemTrayIcon::isSystemTrayAvailable();
    if (!wanted)
    {
        if (m_trayIcon != nullptr)
        {
            m_trayIcon->hide();
            delete m_trayIcon;
            m_trayIcon = nullptr;
        }
        return;
    }
    if (m_trayIcon != nullptr)
    {
        return;
    }
    m_trayIcon = new QSystemTrayIcon(QIcon(QStringLiteral(":/resources/file_commander.png")), this);
    m_trayIcon->setToolTip(tr("FileCommander"));
    auto* menu = new QMenu(this);
    auto* openAction = menu->addAction(tr("Open FileCommander"));
    connect(openAction, &QAction::triggered, this, [this] {
        show();
        raise();
        activateWindow();
    });
    auto* quitTrayAction = menu->addAction(tr("Quit"));
    connect(quitTrayAction, &QAction::triggered, this, [this] {
        m_quitRequested = true;
        close();
    });
    m_trayIcon->setContextMenu(menu);
    connect(m_trayIcon, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick)
        {
            show();
            raise();
            activateWindow();
        }
    });
    m_trayIcon->show();
}

void MainWindow::applyWindowsIntegrationSettings()
{
    if (!m_primary)
    {
        return;
    }
    Settings& settings = Settings::instance();

    const bool explorerEnabled =
        settings.value(QLatin1String(settingsKey::explorerIntegration), false).toBool();
    bool explorerIntegrationApplied = true;
    if (!m_integrationSettingsApplied || explorerEnabled != m_lastExplorerIntegrationApplied)
    {
        QString error;
        if (win::ExplorerIntegration::apply(
                explorerEnabled, QDir::toNativeSeparators(QCoreApplication::applicationFilePath()), &error))
        {
            m_lastExplorerIntegrationApplied = explorerEnabled;
        }
        else
        {
            // Leave the integration marked as not applied so the next call
            // retries the registry change instead of trusting a failed state.
            explorerIntegrationApplied = false;
            qWarning() << "Explorer integration:" << error;
        }
    }

    if (m_winKeyHook != nullptr)
    {
        if (explorerEnabled)
        {
            if (!m_winKeyHook->isActive())
            {
                QString error;
                if (!m_winKeyHook->start(&error))
                {
                    qWarning() << "Win+E hook:" << error;
                }
            }
        }
        else
        {
            m_winKeyHook->stop();
        }
    }

    const bool tabBarEnabled =
        settings.value(QLatin1String(settingsKey::dialogTabBar), false).toBool();
    if (m_dialogTabBarController != nullptr)
    {
        m_dialogTabBarController->setEnabled(tabBarEnabled);
        if (tabBarEnabled)
        {
            refreshDialogTabBar();
        }
    }
    m_integrationSettingsApplied = explorerIntegrationApplied;
}

void MainWindow::refreshDialogTabBar()
{
    if (m_dialogTabBarController == nullptr)
    {
        return;
    }
    // Disabled: do not collect tabs or run the filesystem validator (the
    // overlay is hidden and setTabs would be discarded anyway).
    if (!m_dialogTabBarController->isEnabled())
    {
        return;
    }
    if (m_dialogTabBarRefreshScheduled)
    {
        return;
    }
    // Coalesce bursts (setActivePanel, IPC forwarding) and run the
    // isNavigableFolderPath filesystem checks once the current call stack
    // (possibly a local-socket handler) has returned to the event loop.
    m_dialogTabBarRefreshScheduled = true;
    QTimer::singleShot(0, this, [this] {
        m_dialogTabBarRefreshScheduled = false;
        refreshDialogTabBarNow();
    });
}

void MainWindow::refreshDialogTabBarNow()
{
    if (m_dialogTabBarController == nullptr || !m_dialogTabBarController->isEnabled())
    {
        return;
    }
    QList<PanelTabs*> panes;
    if (m_columnModeActive && m_columnTabs != nullptr)
    {
        panes.append(m_columnTabs);
    }
    else
    {
        for (int paneIndex = 0; paneIndex < m_paneCount && paneIndex < static_cast<int>(m_panes.size()); ++paneIndex)
        {
            // Panes beyond the active pane count stay hidden with stale tabs.
            if (m_panes[static_cast<std::size_t>(paneIndex)] != nullptr)
            {
                panes.append(m_panes[static_cast<std::size_t>(paneIndex)]);
            }
        }
    }
    QList<DialogTabEntry> entries;
    for (PanelTabs* tabs : panes)
    {
        const QList<PanelWidget*> panels = tabs->panels();
        for (int index = 0; index < static_cast<int>(panels.size()); ++index)
        {
            PanelWidget* panel = panels.at(index);
            if (panel == nullptr)
            {
                continue;
            }
            QString path = tabs->tabPathAt(index);
            if (path.isEmpty())
            {
                path = panel->currentPath();
            }
            if (path.isEmpty())
            {
                continue;
            }
            // Only local existing folders can be navigated by the native file
            // dialog; archives, VFS schemes, virtual folders, in-flight/stale
            // or otherwise non-local paths (also "::", "shell:", "\\?\" and
            // relative forms) would corrupt the dialog's input. The explicit
            // scheme checks are kept as defense-in-depth alongside the
            // navigator's validator.
            if (path.startsWith(QStringLiteral("archive://"), Qt::CaseInsensitive) || win::isVfsPath(path)
                || isVirtualFolderPath(path) || path.contains(QStringLiteral("://"))
                || !win::FileDialogNavigator::isNavigableFolderPath(path))
            {
                continue;
            }
            QString title = tabs->tabTitleAt(index);
            if (title.isEmpty())
            {
                title = QFileInfo(path).fileName();
                if (title.isEmpty())
                {
                    title = path;
                }
            }
            entries.append(DialogTabEntry{title, path, panel == m_activePanel.data()});
        }
    }
    m_dialogTabBarController->setTabs(entries);
}

bool MainWindow::activateOpenFolder(const QString& folder, const QString& selectPath)
{
    if (folder.isEmpty())
    {
        return false;
    }
    const auto tryPane = [this, &folder, &selectPath](PanelTabs* tabs) -> bool {
        if (tabs == nullptr)
        {
            return false;
        }
        const int index = tabs->indexOfPath(folder);
        if (index < 0)
        {
            return false;
        }
        if (m_quickViewActive && m_quickViewHiddenPanes.contains(tabs))
        {
            // Quick View detached the pane from its splitter; restore the
            // normal pane layout before activating the tab (abort when the
            // viewer refused to close because of unsaved changes).
            closeQuickView();
            if (m_quickViewActive)
            {
                return false;
            }
        }
        tabs->activateTab(index);
        PanelWidget* panel = tabs->currentPanel();
        if (panel == nullptr)
        {
            return false;
        }
        setActivePanel(panel);
        if (!selectPath.isEmpty())
        {
            panel->queueSelectPath(selectPath);
        }
        panel->focusView();
        return true;
    };
    if (m_columnModeActive)
    {
        return tryPane(m_columnTabs);
    }
    for (int index = 0; index < m_paneCount && index < static_cast<int>(m_panes.size()); ++index)
    {
        if (tryPane(m_panes[static_cast<std::size_t>(index)]))
        {
            return true;
        }
    }
    return false;
}

MainWindow* MainWindow::windowShowingFolder(const QString& folder, const QString& selectPath)
{
    if (folder.isEmpty())
    {
        return nullptr;
    }
    // Prefer the currently active window, then the other top-level windows.
    QList<MainWindow*> windows;
    if (auto* active = qobject_cast<MainWindow*>(QApplication::activeWindow()); active != nullptr)
    {
        windows.append(active);
    }
    for (QWidget* widget : QApplication::topLevelWidgets())
    {
        auto* window = qobject_cast<MainWindow*>(widget);
        if (window != nullptr && !windows.contains(window))
        {
            windows.append(window);
        }
    }
    for (MainWindow* window : windows)
    {
        if (window->activateOpenFolder(folder, selectPath))
        {
            return window;
        }
    }
    return nullptr;
}

bool MainWindow::activateExistingFolder(const QString& folder, const QString& selectPath)
{
    MainWindow* window = windowShowingFolder(folder, selectPath);
    if (window == nullptr)
    {
        return false;
    }
    window->activateFromIntegration();
    return true;
}

void MainWindow::openPathInNewTab(const QString& path, bool inOtherPanel, const QString& selectPath,
                                  bool pathIsFolder)
{
    if (path.isEmpty())
    {
        return;
    }
    QString folder = path;
    QString targetSelect = selectPath;
    if (targetSelect.isEmpty() && !pathIsFolder && !folder.contains(QStringLiteral("://")))
    {
        // A plain file path becomes its folder plus select target.
        const QFileInfo info(folder);
        if (info.exists() && info.isFile())
        {
            targetSelect = info.absoluteFilePath();
            folder = info.absolutePath();
        }
    }
    // Re-opening a folder that is already open in any pane of this window
    // activates the existing tab/panel (with the selection) instead of
    // creating a duplicate tab.
    if (activateOpenFolder(folder, targetSelect))
    {
        return;
    }
    PanelWidget* target = inOtherPanel ? otherPanel() : m_activePanel.data();
    if (target == nullptr)
    {
        target = fallbackNavigationPanel();
    }
    PanelTabs* tabs = tabsForPanel(target);
    if (tabs == nullptr)
    {
        tabs = m_activeTabs;
    }
    if (tabs == nullptr)
    {
        for (PanelTabs* pane : m_panes)
        {
            if (pane != nullptr)
            {
                tabs = pane;
                break;
            }
        }
    }
    if (tabs != nullptr)
    {
        // addTab() makes the new tab current and starts navigating to folder;
        // a locked active tab does not block a brand-new tab. The fresh panel
        // loads asynchronously, so queueSelectPath() keeps the target pending
        // until the listing arrives. The select is queued unconditionally
        // (the old currentPath gate could drop it while the tab was still
        // loading); queueSelectPath ignores a folder that never loads.
        PanelWidget* panel = tabs->addTab(folder);
        if (panel != nullptr)
        {
            if (!targetSelect.isEmpty())
            {
                panel->queueSelectPath(targetSelect);
            }
            panel->focusView();
        }
    }
    refreshDialogTabBar();
}

void MainWindow::activateFromIntegration()
{
    // Minimize-to-tray hides the window without changing its window state;
    // a minimized window keeps the maximized bit when it was maximized.
    const Qt::WindowStates states = windowState();
    if (states.testFlag(Qt::WindowMinimized))
    {
        setWindowState(states & ~Qt::WindowMinimized);
    }
    if (!isVisible())
    {
        show();
    }
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(winId());
    if (hwnd != nullptr)
    {
        if (IsIconic(hwnd))
        {
            ShowWindow(hwnd, SW_RESTORE);
        }
        BringWindowToTop(hwnd);
        SetForegroundWindow(hwnd);
    }
#endif
    raise();
    activateWindow();
}

void MainWindow::emptyRecycleBinInteractive()
{
    if (QMessageBox::question(this, tr("Empty Recycle Bin"),
                              tr("Permanently delete all items in the Recycle Bin?\nThis cannot be undone."),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
        != QMessageBox::Yes)
    {
        return;
    }
    auto* watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        const QString error = watcher->result();
        watcher->deleteLater();
        if (!error.isEmpty())
        {
            QMessageBox::warning(this, tr("Empty Recycle Bin"), error);
            return;
        }
        statusBar()->showMessage(tr("Recycle Bin emptied"), 3000);
        const auto refreshRecycleBinPanels = [](PanelTabs* pane) {
            if (pane == nullptr)
            {
                return;
            }
            for (PanelWidget* p : pane->panels())
            {
                if (p != nullptr && p->currentPath().compare(recycleBinPath(), Qt::CaseInsensitive) == 0)
                {
                    p->refresh();
                }
            }
        };
        for (PanelTabs* pane : m_panes)
        {
            refreshRecycleBinPanels(pane);
        }
        if (m_columnTabs != nullptr)
        {
            refreshRecycleBinPanels(m_columnTabs);
        }
    });
    watcher->setFuture(QtConcurrent::run([]() -> QString {
        const auto result = win::emptyRecycleBin();
        return result ? QString{} : result.error().message;
    }));
}

void MainWindow::restoreRecycledItemsInteractive(const QStringList& parsingNames)
{
    if (parsingNames.isEmpty())
    {
        return;
    }
    statusBar()->showMessage(tr("Restoring from Recycle Bin..."), 3000);
    auto* watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        const QString error = watcher->result();
        watcher->deleteLater();
        if (!error.isEmpty())
        {
            QMessageBox::warning(this, tr("Restore from Recycle Bin"),
                                 tr("Could not restore the selected item(s) from the Recycle Bin:\n%1").arg(error));
        }
        else
        {
            statusBar()->showMessage(tr("Restored from Recycle Bin"), 3000);
        }
        // Restored items disappear from the Recycle Bin; reload every panel
        // showing it (outer panes and the column-mode lower pane alike).
        const auto refreshRecycleBinPanels = [](PanelTabs* pane) {
            if (pane == nullptr)
            {
                return;
            }
            for (PanelWidget* p : pane->panels())
            {
                if (p != nullptr && p->currentPath().compare(recycleBinPath(), Qt::CaseInsensitive) == 0)
                {
                    p->refresh();
                }
            }
        };
        for (PanelTabs* pane : m_panes)
        {
            refreshRecycleBinPanels(pane);
        }
        if (m_columnTabs != nullptr)
        {
            refreshRecycleBinPanels(m_columnTabs);
        }
    });
    watcher->setFuture(QtConcurrent::run([parsingNames]() -> QString {
        const auto result = win::restoreRecycledItems(parsingNames);
        return result ? QString{} : result.error().message;
    }));
}

void MainWindow::toggleColumnMode(bool enabled)
{
    if (enabled)
    {
        enterColumnMode();
        if (!m_columnModeActive && m_columnModeAction != nullptr)
        {
            const QSignalBlocker blocker(m_columnModeAction);
            m_columnModeAction->setChecked(false);
        }
    }
    else
    {
        leaveColumnMode();
    }
}

namespace {

constexpr int kPlacesDockDefaultWidth = 260;
constexpr int kPlacesDockMinWidth = 200;
constexpr int kPlacesDockMaxWidth = 480;
constexpr int kColumnPreviewDefaultWidthRatio = 3; // 1/3 of the splitter
constexpr int kColumnPreviewStoredMinWidth = 160;
constexpr int kColumnPreviewMinWidth = 180;
constexpr int kColumnPreviewLeftMinWidth = 300;

int savedPlacesDockWidth()
{
    return std::clamp(Settings::instance()
                          .value(QStringLiteral("layout/placesDockWidth"), kPlacesDockDefaultWidth)
                          .toInt(),
                      kPlacesDockMinWidth, kPlacesDockMaxWidth);
}

int savedColumnPreviewWidth()
{
    const QVariant stored = Settings::instance().value(QStringLiteral("layout/columnPreviewWidth"));
    if (!stored.isValid())
    {
        return 0;
    }
    bool ok = false;
    const int width = stored.toInt(&ok);
    return ok && width > 0 ? width : 0;
}

} // namespace

void MainWindow::applyPlacesDockWidth()
{
    if (m_quickAccessDock == nullptr || m_quickAccessDock->isFloating())
    {
        return;
    }
    resizeDocks({m_quickAccessDock}, {savedPlacesDockWidth()}, Qt::Horizontal);
}

void MainWindow::savePlacesDockWidth()
{
    if (m_quickAccessDock == nullptr || !m_quickAccessDock->isVisible()
        || m_quickAccessDock->isFloating())
    {
        return;
    }
    const int width = m_quickAccessDock->width();
    if (width <= 0)
    {
        return;
    }
    Settings::instance().setValue(QStringLiteral("layout/placesDockWidth"),
                                  std::clamp(width, kPlacesDockMinWidth, kPlacesDockMaxWidth));
}

void MainWindow::applyColumnPreviewWidth(bool allowDefer)
{
    if (m_columnMainSplitter == nullptr || m_columnPreviewPanel == nullptr)
    {
        return;
    }
    if (m_columnPreviewWidth <= 0)
    {
        m_columnPreviewWidth = savedColumnPreviewWidth();
    }
    int total = m_columnMainSplitter->width();
    if (total <= 0)
    {
        for (const int size : m_columnMainSplitter->sizes())
        {
            total += size;
        }
    }
    if (total <= 0)
    {
        if (!allowDefer)
        {
            return;
        }
        QPointer<QSplitter> splitter = m_columnMainSplitter;
        QPointer<QWidget> panel = m_columnPreviewPanel;
        QTimer::singleShot(0, this, [this, splitter, panel] {
            if (splitter == nullptr || panel == nullptr || m_columnMainSplitter != splitter.data()
                || m_columnPreviewPanel != panel.data() || !m_columnModeActive
                || !m_columnPreviewVisible)
            {
                return;
            }
            applyColumnPreviewWidth(false);
        });
        return;
    }
    const int desiredWidth =
        m_columnPreviewWidth > 0 ? m_columnPreviewWidth : total / kColumnPreviewDefaultWidthRatio;
    const int effectiveMin = std::min(kColumnPreviewMinWidth, total);
    const int effectiveMax =
        std::max(effectiveMin, std::min(total, std::max(kColumnPreviewMinWidth, total - kColumnPreviewLeftMinWidth)));
    const int previewWidth = std::clamp(desiredWidth, effectiveMin, effectiveMax);
    m_columnMainSplitter->setSizes({std::max(0, total - previewWidth), previewWidth});
}

void MainWindow::saveColumnPreviewWidth()
{
    if (m_columnPreviewPanel == nullptr || !m_columnPreviewVisible)
    {
        return;
    }
    const int width = m_columnPreviewPanel->width();
    if (width <= 0)
    {
        return;
    }
    m_columnPreviewWidth = std::max(width, kColumnPreviewStoredMinWidth);
    Settings::instance().setValue(QStringLiteral("layout/columnPreviewWidth"), m_columnPreviewWidth);
}

void MainWindow::ensureColumnWidgets()
{
    if (m_columnModeRoot != nullptr)
    {
        return;
    }
    QWidget* central = centralWidget();
    auto* centralLayout = central != nullptr ? qobject_cast<QVBoxLayout*>(central->layout()) : nullptr;
    m_columnModeRoot = new QWidget(central);
    m_columnModeRoot->setObjectName(QStringLiteral("columnModeRoot"));
    auto* rootLayout = new QHBoxLayout(m_columnModeRoot);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    // Left column-mode area (browser over lower panel) and the optional
    // full-height preview panel on the right.
    m_columnMainSplitter = new QSplitter(Qt::Horizontal, m_columnModeRoot);
    m_columnMainSplitter->setObjectName(QStringLiteral("columnMainSplitter"));
    m_columnMainSplitter->setChildrenCollapsible(false);
    m_columnMainSplitter->setHandleWidth(6);
    rootLayout->addWidget(m_columnMainSplitter, 1);

    m_columnModeSplitter = new QSplitter(Qt::Vertical, m_columnMainSplitter);
    m_columnModeSplitter->setObjectName(QStringLiteral("columnModeSplitter"));
    m_columnModeSplitter->setChildrenCollapsible(false);
    m_columnModeSplitter->setHandleWidth(6);
    m_columnMainSplitter->addWidget(m_columnModeSplitter);
    m_columnMainSplitter->setStretchFactor(0, 1);

    m_columnBrowser = new ColumnBrowserWidget(m_columnModeSplitter);
    m_columnBrowser->setIconService(m_icons);
    m_columnBrowser->setBaseFont(interfaceFont(100));
    m_columnModeSplitter->addWidget(m_columnBrowser);

    m_columnTabs = new PanelTabs(m_icons, m_columnModeSplitter);
    m_columnModeSplitter->addWidget(m_columnTabs);
    connectPane(m_columnTabs);
    // The lower pane follows the tab header setting like the main panes.
    m_columnTabs->setTabHeaderVisible(
        Settings::instance().value(QStringLiteral("layout/tabHeader"), true).toBool());

    m_columnPreviewPanel = new QWidget(m_columnMainSplitter);
    m_columnPreviewPanel->setObjectName(QStringLiteral("columnPreviewPanel"));
    auto* previewLayout = new QVBoxLayout(m_columnPreviewPanel);
    previewLayout->setContentsMargins(0, 0, 0, 0);
    previewLayout->setSpacing(0);

    m_columnPreviewPlaceholder = new QLabel(tr("Select a file to preview"), m_columnPreviewPanel);
    m_columnPreviewPlaceholder->setAlignment(Qt::AlignCenter);
    m_columnPreviewPlaceholder->setWordWrap(true);
    m_columnPreviewPlaceholder->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    {
        QPalette placeholderPalette = m_columnPreviewPlaceholder->palette();
        placeholderPalette.setColor(QPalette::WindowText,
                                    placeholderPalette.color(QPalette::Disabled, QPalette::WindowText));
        m_columnPreviewPlaceholder->setPalette(placeholderPalette);
    }
    previewLayout->addWidget(m_columnPreviewPlaceholder, 1);
    m_columnMainSplitter->addWidget(m_columnPreviewPanel);
    // No preview by default: the lower panel spans the full width.
    m_columnPreviewPanel->hide();
    m_columnPreviewVisible = false;
    m_columnPreviewWidth = savedColumnPreviewWidth();
    connect(m_columnMainSplitter, &QSplitter::splitterMoved, this, [this](int, int) {
        if (m_columnPreviewPanel == nullptr || !m_columnPreviewVisible
            || !m_columnPreviewPanel->isVisible())
        {
            return;
        }
        const int width = m_columnPreviewPanel->width();
        if (width > 0)
        {
            m_columnPreviewWidth = std::max(width, kColumnPreviewStoredMinWidth);
        }
    });

    // A single click in the column browser opens the folder in the lower
    // pane; navigation inside the lower pane syncs the browser back through
    // the m_columnModeSyncing guard (see connectPanel).
    connect(m_columnBrowser, &ColumnBrowserWidget::pathChanged, this, [this](const QString& path) {
        if (!m_columnModeActive || m_columnModeSyncing || m_columnTabs == nullptr)
        {
            return;
        }
        PanelWidget* lower = m_columnTabs->currentPanel();
        if (lower == nullptr || sameLocation(lower->currentPath(), path))
        {
            return;
        }
        m_columnModeSyncing = true;
        lower->navigateTo(path);
        m_columnModeSyncing = false;
    });
    connect(m_columnBrowser, &ColumnBrowserWidget::directoryActivated, this, [this](const QString& path) {
        if (!m_columnModeActive || m_columnTabs == nullptr)
        {
            return;
        }
        PanelWidget* lower = m_columnTabs->currentPanel();
        if (lower == nullptr)
        {
            return;
        }
        if (!sameLocation(lower->currentPath(), path))
        {
            m_columnModeSyncing = true;
            lower->navigateTo(path);
            m_columnModeSyncing = false;
        }
        lower->focusView();
    });

    if (centralLayout != nullptr)
    {
        const int outerIndex = centralLayout->indexOf(m_outerSplitter);
        centralLayout->insertWidget(outerIndex >= 0 ? outerIndex + 1 : 0, m_columnModeRoot, 1);
    }
    m_columnModeRoot->hide();
}

void MainWindow::enterColumnMode()
{
    if (m_columnModeActive)
    {
        return;
    }
    if (m_quickViewActive)
    {
        closeQuickView();
        if (m_quickViewActive)
        {
            return; // viewer has unsaved changes: keep the current layout
        }
    }
    m_columnSavedActivePanel = m_activePanel;
    m_columnSavedActiveTabs = m_activeTabs;
    m_columnSavedTabIndex = -1;
    if (m_columnSavedActiveTabs != nullptr && m_columnSavedActivePanel != nullptr)
    {
        m_columnSavedTabIndex = m_columnSavedActiveTabs->panels().indexOf(m_columnSavedActivePanel);
    }

    ensureColumnWidgets();
    if (m_columnModeRoot == nullptr || m_columnTabs == nullptr || m_columnModeSplitter == nullptr
        || m_columnMainSplitter == nullptr || m_columnPreviewPanel == nullptr)
    {
        return;
    }
    m_quickAccessVisibleBeforeColumn = m_quickAccessDock != nullptr && m_quickAccessDock->isVisible();

    QString startPath;
    if (m_activePanel != nullptr)
    {
        startPath = m_activePanel->currentPath();
    }
    if (startPath.isEmpty())
    {
        startPath = QDir::homePath();
    }

    m_columnModeSyncing = true;
    if (m_columnTabs->tabCount() == 0)
    {
        m_columnTabs->addTab(startPath);
    }
    if (m_columnBrowser != nullptr)
    {
        m_columnBrowser->setIconService(m_icons);
        m_columnBrowser->setBaseFont(interfaceFont(100));
        m_columnBrowser->setCurrentPath(startPath);
    }
    m_columnModeSyncing = false;

    m_columnPreviewVisible = false;
    if (m_columnPreview != nullptr)
    {
        m_columnPreview->hide();
    }
    if (m_columnPreviewPlaceholder != nullptr)
    {
        m_columnPreviewPlaceholder->show();
    }
    m_columnPreviewPanel->hide();
    m_columnModeActive = true;
    if (m_outerSplitter != nullptr)
    {
        m_outerSplitter->hide();
    }
    m_columnModeRoot->show();
    // Top column browser ~45%, lower panel ~55%; no preview by default.
    m_columnModeSplitter->setSizes({450, 550});

    // The Places dock is a left-side companion of the column browser: show
    // it for the duration of the mode and restore its persisted width.
    if (m_quickAccessDock != nullptr)
    {
        m_quickAccessDock->show();
        m_quickAccessDock->raise();
        applyPlacesDockWidth();
        QPointer<QDockWidget> dock = m_quickAccessDock;
        QTimer::singleShot(0, this, [this, dock] {
            if (dock == nullptr || !m_columnModeActive || m_quickAccessDock != dock.data())
            {
                return;
            }
            applyPlacesDockWidth();
        });
    }

    if (PanelWidget* lower = m_columnTabs->currentPanel())
    {
        setActivePanel(lower);
        lower->focusView();
        updateColumnPreview(lower, lower->currentItemPath());
        if (m_quickAccess != nullptr)
        {
            m_quickAccess->setActiveDirectory(lower->currentPath());
        }
    }
    if (m_columnModeAction != nullptr)
    {
        const QSignalBlocker blocker(m_columnModeAction);
        m_columnModeAction->setChecked(true);
    }
    refreshDialogTabBar();
}

void MainWindow::updateColumnPreview(PanelWidget* panel, const QString& path)
{
    if (!m_columnModeActive || m_columnTabs == nullptr || m_columnPreviewPanel == nullptr
        || !m_columnPreviewVisible)
    {
        return;
    }
    if (panel == nullptr || m_columnTabs->currentPanel() != panel)
    {
        return;
    }
    // Folders, virtual/scheme paths and an empty selection have nothing to
    // show: hide the viewer and show the placeholder inside the preview
    // panel instead of loading a directory into ViewerWindow.
    const bool previewable =
        !path.isEmpty() && !path.contains(QStringLiteral("://")) && QFileInfo(path).isFile();
    if (!previewable)
    {
        if (m_columnPreview != nullptr)
        {
            m_columnPreview->hide();
        }
        if (m_columnPreviewPlaceholder != nullptr)
        {
            m_columnPreviewPlaceholder->show();
        }
        return;
    }
    if (m_columnPreviewPlaceholder != nullptr)
    {
        m_columnPreviewPlaceholder->hide();
    }
    if (m_columnPreview == nullptr)
    {
        auto* viewer = new ViewerWindow(path, m_columnPreviewPanel);
        // QMainWindow defaults to a top-level window; clear the window flag so
        // it embeds into the preview panel.
        viewer->setWindowFlags(Qt::Widget);
        // Keep the preview alive when its own close shortcut fires:
        // closedByUser hides the whole right preview panel (Ctrl+Q again
        // brings it back).
        viewer->setAttribute(Qt::WA_DeleteOnClose, false);
        connect(viewer, &ViewerWindow::closedByUser, this, [this, viewer] {
            if (m_columnPreview != viewer)
            {
                return;
            }
            if (!m_columnModeActive || m_columnPreviewPanel == nullptr)
            {
                return;
            }
            hideColumnPreview();
        });
        if (auto* previewLayout = qobject_cast<QVBoxLayout*>(m_columnPreviewPanel->layout()))
        {
            previewLayout->addWidget(viewer, 1);
        }
        else
        {
            viewer->setParent(m_columnPreviewPanel);
        }
        m_columnPreview = viewer;
    }
    ViewerWindow* viewer = m_columnPreview.data();
    if (viewer == nullptr)
    {
        return;
    }
    int navigationIndex = -1;
    viewer->setNavigationContext(imageNavigationPaths(panel, path, &navigationIndex), navigationIndex);
    viewer->setPath(path);
    if (!viewer->isVisible())
    {
        viewer->show();
    }
}

void MainWindow::toggleColumnPreview()
{
    if (!m_columnModeActive || m_columnPreviewPanel == nullptr)
    {
        return;
    }
    if (m_columnPreviewVisible)
    {
        hideColumnPreview();
        return;
    }
    m_columnPreviewVisible = true;
    m_columnPreviewPanel->show();
    if (m_columnMainSplitter != nullptr)
    {
        // Apply the remembered preview width (falls back to ~1/3).
        applyColumnPreviewWidth(true);
    }
    PanelWidget* lower = m_columnTabs != nullptr ? m_columnTabs->currentPanel() : nullptr;
    if (lower != nullptr)
    {
        const QStringList paths = lower->selectedOrCursorPaths();
        const QString path = paths.size() == 1 ? paths.first() : QString();
        updateColumnPreview(lower, path);
    }
    else
    {
        if (m_columnPreview != nullptr)
        {
            m_columnPreview->hide();
        }
        if (m_columnPreviewPlaceholder != nullptr)
        {
            m_columnPreviewPlaceholder->show();
        }
    }
    if (m_columnPreview != nullptr && m_columnPreview->isVisible())
    {
        m_columnPreview->setFocus(Qt::OtherFocusReason);
    }
    else if (lower != nullptr)
    {
        lower->focusView();
    }
}

void MainWindow::hideColumnPreview()
{
    saveColumnPreviewWidth();
    m_columnPreviewVisible = false;
    if (m_columnPreview != nullptr)
    {
        m_columnPreview->hide();
    }
    if (m_columnPreviewPanel != nullptr)
    {
        m_columnPreviewPanel->hide();
    }
    if (m_columnModeActive && m_columnTabs != nullptr)
    {
        if (PanelWidget* lower = m_columnTabs->currentPanel())
        {
            lower->focusView();
        }
    }
}

void MainWindow::disposeColumnWidgets()
{
    // Close and dispose the embedded preview and the column-mode widgets.
    // The root is deleted later so leaving from a signal handler is safe;
    // pointers are cleared immediately so deferred deletion cannot leave
    // dangling references behind.
    saveColumnPreviewWidth();
    m_columnPreviewVisible = false;
    if (m_columnPreview != nullptr)
    {
        ViewerWindow* viewer = m_columnPreview.data();
        m_columnPreview = nullptr;
        viewer->close();
        viewer->hide();
        viewer->setParent(nullptr);
        viewer->deleteLater();
    }
    if (m_columnModeRoot != nullptr)
    {
        m_columnModeRoot->hide();
        m_columnModeRoot->deleteLater();
    }
    m_columnModeRoot = nullptr;
    m_columnMainSplitter = nullptr;
    m_columnModeSplitter = nullptr;
    m_columnBrowser = nullptr;
    m_columnTabs = nullptr;
    m_columnPreviewPanel = nullptr;
    m_columnPreview = nullptr;
    m_columnPreviewPlaceholder = nullptr;
}

void MainWindow::leaveColumnMode()
{
    if (!m_columnModeActive && m_columnModeRoot == nullptr)
    {
        return;
    }
    m_columnModeActive = false;
    if (m_quickAccessDock != nullptr)
    {
        savePlacesDockWidth();
        if (m_quickAccessVisibleBeforeColumn)
        {
            m_quickAccessDock->show();
        }
        else
        {
            m_quickAccessDock->hide();
        }
    }
    m_quickAccessVisibleBeforeColumn = false;
    QString lowerPath;
    if (m_columnTabs != nullptr)
    {
        if (PanelWidget* lower = m_columnTabs->currentPanel())
        {
            lowerPath = lower->currentPath();
        }
    }
    disposeColumnWidgets();

    PanelWidget* restorePanel = m_columnSavedActivePanel.data();
    PanelTabs* restoreTabs = m_columnSavedActiveTabs;
    const int restoreIndex = m_columnSavedTabIndex;
    m_columnSavedActivePanel.clear();
    m_columnSavedActiveTabs = nullptr;
    m_columnSavedTabIndex = -1;
    if (restorePanel == nullptr || !isAncestorOf(restorePanel))
    {
        // The outer layout changed while in column mode: pick the first pane.
        restoreTabs = nullptr;
        restorePanel = nullptr;
        for (int index = 0; index < m_paneCount && index < static_cast<int>(m_panes.size()); ++index)
        {
            PanelTabs* pane = m_panes[static_cast<std::size_t>(index)];
            if (pane != nullptr && pane->currentPanel() != nullptr)
            {
                restoreTabs = pane;
                restorePanel = pane->currentPanel();
                break;
            }
        }
    }
    if (!lowerPath.isEmpty() && restorePanel != nullptr && !sameLocation(restorePanel->currentPath(), lowerPath))
    {
        PanelTabs* tabs = restoreTabs != nullptr ? restoreTabs : tabsForPanel(restorePanel);
        const int tabIndex = tabs != nullptr ? tabs->panels().indexOf(restorePanel) : -1;
        // Keep the lower pane's folder as the restored panel's location, but
        // only when the restored tab is not locked.
        if (tabs == nullptr || tabIndex < 0 || !tabs->isTabLocked(tabIndex))
        {
            restorePanel->navigateTo(lowerPath);
        }
    }
    if (m_outerSplitter != nullptr)
    {
        m_outerSplitter->show();
    }
    if (m_columnModeAction != nullptr)
    {
        const QSignalBlocker blocker(m_columnModeAction);
        m_columnModeAction->setChecked(false);
    }
    if (restorePanel != nullptr)
    {
        if (restoreTabs != nullptr && restoreIndex >= 0 && restoreIndex < restoreTabs->tabCount())
        {
            restoreTabs->activateTab(restoreIndex);
        }
        setActivePanel(restorePanel);
        restorePanel->focusView();
    }
    else if (m_panes[0] != nullptr)
    {
        if (PanelWidget* panel = m_panes[0]->currentPanel())
        {
            setActivePanel(panel);
            panel->focusView();
        }
    }
    refreshDialogTabBar();
}

void MainWindow::onExplorerWinEPressed()
{
    if (!m_primary)
    {
        return;
    }
    activateFromIntegration();

    // Same path choice as the pane's Ctrl+T shortcut (PanelTabs.cpp): open a
    // new tab on the current panel's folder, falling back to the home path.
    QString path = m_activePanel != nullptr ? m_activePanel->currentPath() : QString();
    if (path.isEmpty())
    {
        path = QDir::homePath();
    }
    // Unlike IPC/shell forwarding (openPathInNewTab(), which reuses an
    // existing tab of the same folder), Win+E always spawns a fresh tab on
    // the current folder like Ctrl+T does.
    PanelTabs* tabs = m_columnModeActive && m_columnTabs != nullptr ? m_columnTabs : m_activeTabs;
    if (tabs == nullptr && m_activePanel != nullptr)
    {
        tabs = tabsForPanel(m_activePanel.data());
    }
    if (tabs == nullptr)
    {
        for (PanelTabs* pane : m_panes)
        {
            if (pane != nullptr)
            {
                tabs = pane;
                break;
            }
        }
    }
    if (tabs != nullptr)
    {
        if (PanelWidget* panel = tabs->addTab(path))
        {
            panel->focusView();
        }
    }
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    if (settingsDialog && settingsDialog->parentWidget() == this)
    {
        // Roll back pending previews before saving the workspace or hiding the owner.
        settingsDialog->reject();
    }
    if (!m_primary)
    {
        QMainWindow::closeEvent(event);
        return;
    }
    if (!m_quitRequested
        && Settings::instance().value(QStringLiteral("behavior/minimizeToTray"), false).toBool())
    {
        event->ignore();
        hide();
        return;
    }
    // Drop column mode before persisting the session (without navigating
    // the outer panels) so the saved layout matches the normal panes.
    if (m_columnModeActive)
    {
        m_columnModeActive = false;
        savePlacesDockWidth();
        disposeColumnWidgets();
        if (m_quickAccessDock != nullptr)
        {
            if (m_quickAccessVisibleBeforeColumn)
            {
                m_quickAccessDock->show();
            }
            else
            {
                m_quickAccessDock->hide();
            }
        }
        m_quickAccessVisibleBeforeColumn = false;
        if (m_columnSavedActivePanel != nullptr && isAncestorOf(m_columnSavedActivePanel.data()))
        {
            m_activePanel = m_columnSavedActivePanel;
            m_activeTabs = m_columnSavedActiveTabs;
        }
        else
        {
            m_activePanel = nullptr;
            m_activeTabs = nullptr;
            for (int index = 0; index < m_paneCount && index < static_cast<int>(m_panes.size()); ++index)
            {
                PanelTabs* pane = m_panes[static_cast<std::size_t>(index)];
                if (pane != nullptr && pane->currentPanel() != nullptr)
                {
                    m_activeTabs = pane;
                    m_activePanel = pane->currentPanel();
                    break;
                }
            }
        }
        m_columnSavedActivePanel.clear();
        m_columnSavedActiveTabs = nullptr;
        m_columnSavedTabIndex = -1;
        if (m_outerSplitter != nullptr)
        {
            m_outerSplitter->show();
        }
        if (m_columnModeAction != nullptr)
        {
            const QSignalBlocker blocker(m_columnModeAction);
            m_columnModeAction->setChecked(false);
        }
    }
    m_queue->saveQueueSnapshot();
    saveSmartWorkspace();
    Settings& settings = Settings::instance();
    settings.setValue(QStringLiteral("window/geometry"), saveGeometry());
    settings.setValue(QStringLiteral("window/splitter"), m_outerSplitter->saveState());
    settings.setValue(QStringLiteral("window/splitterLeftColumn"), m_leftColumn->saveState());
    settings.setValue(QStringLiteral("window/splitterRightColumn"), m_rightColumn->saveState());
    savePlacesDockWidth();
    settings.setValue(QStringLiteral("window/state"), saveState(2));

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
        settings.setValue(prefix + QStringLiteral("TabStates"),
                          PanelTabs::serializeTabStates(pane->tabSessionStates()));
    }
    settings.setValue(QStringLiteral("session/activePane"), paneIndexOf(m_activeTabs));
    settings.setValue(QStringLiteral("layout/paneCount"), m_paneCount);

    if (m_activePanel)
    {
        m_activePanel->saveViewState();
    }
    settings.sync();

    // Real exit (not minimize-to-tray): release the runtime hooks. The
    // Explorer registry integration is deliberately left as configured; it
    // is rolled back only when the setting is turned off.
    if (m_winKeyHook != nullptr)
    {
        m_winKeyHook->stop();
    }
    if (m_dialogTabBarController != nullptr)
    {
        m_dialogTabBarController->setEnabled(false);
    }

    QMainWindow::closeEvent(event);
    emit primaryWindowClosed();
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
    // Smart Workspace autosave (next to the exe) supersedes the Settings
    // session when present; Settings remain the fallback.
    const std::optional<WorkspaceSnapshot> smartSnapshot =
        settings.value(QStringLiteral("behavior/smartWorkspaceRestore"), true).toBool()
            ? SmartWorkspace::loadAutosave()
            : std::nullopt;
    const QByteArray geometry = smartSnapshot ? smartSnapshot->geometry
                                              : settings.value(QStringLiteral("window/geometry")).toByteArray();
    if (!geometry.isEmpty())
    {
        restoreGeometry(geometry);
    }
    const QByteArray splitterState = smartSnapshot
                                         ? smartSnapshot->splitterState
                                         : settings.value(QStringLiteral("window/splitter")).toByteArray();
    // One-time migration: splitter states saved by older builds encode
    // three children (left column, middle strip, right column), while
    // the strip now lives inside the left container (two children).
    // Restoring a 3-child state into the 2-child splitter would map
    // the strip's share onto the right column, so skip the saved
    // sizes exactly once (panels reopen at the default split) and let
    // the next save write the new format.
    const bool splitterContainerInitialized =
        settings.value(QStringLiteral("layout/splitterContainerV1"), false).toBool();
    if (!splitterState.isEmpty() && splitterContainerInitialized)
    {
        m_outerSplitter->restoreState(splitterState);
    }
    if (!splitterContainerInitialized)
    {
        settings.setValue(QStringLiteral("layout/splitterContainerV1"), true);
    }
    // 4-pane row splits persist alongside the outer splitter.
    if (const QByteArray leftState = settings.value(QStringLiteral("window/splitterLeftColumn")).toByteArray();
        !leftState.isEmpty())
    {
        m_leftColumn->restoreState(leftState);
    }
    if (const QByteArray rightState = settings.value(QStringLiteral("window/splitterRightColumn")).toByteArray();
        !rightState.isEmpty())
    {
        m_rightColumn->restoreState(rightState);
    }
    const QByteArray windowState = settings.value(QStringLiteral("window/state")).toByteArray();
    if (!windowState.isEmpty())
    {
        // Version 2: v1 blobs (saved before the terminal dock / middle-bar
        // rework) are rejected by Qt's version check before anything is
        // applied. The post-restore middle-bar re-orientation below is
        // deliberately NOT a toolbar rebuild (that crashed layout).
        restoreState(windowState, 2); // docks and toolbars
    }
    // One-time migration: panels start full-width (TC/DC-style), so hide
    // the three chrome docks once even when a saved window state had them
    // open. Explicitly reopening them afterwards sticks (marker below).
    if (!settings.value(QStringLiteral("layout/docksCompactV1"), false).toBool())
    {
        if (m_operationsDock != nullptr)
        {
            m_operationsDock->hide();
        }
        if (m_stagingDock != nullptr)
        {
            m_stagingDock->hide();
        }
        if (m_quickAccessDock != nullptr)
        {
            m_quickAccessDock->hide();
        }
        settings.setValue(QStringLiteral("layout/docksCompactV1"), true);
    }
    if (m_quickAccessDock != nullptr && !m_quickAccessDock->isHidden())
    {
        applyPlacesDockWidth();
        QTimer::singleShot(0, this, [this] {
            if (m_quickAccessDock != nullptr && !m_columnModeActive
                && m_quickAccessDock->isVisible() && !m_quickAccessDock->isFloating())
            {
                applyPlacesDockWidth();
            }
        });
    }
    // A saved geometry can be a pathological wide-short "strip" (e.g. a
    // full-width 1917x587 normal rect): restoring it verbatim makes the
    // window reappear as a thin strip whenever it is unmaximized. Detect
    // that (or an off-screen rect) and fall back to a sane centered window
    // instead, like Total Commander opening in a normal-aspect window. A
    // maximized window with a sane normal rect, and any normal-aspect rect,
    // are restored untouched.
    {
        const QRect restoredNormal = normalGeometry();
        const QScreen* screen = QGuiApplication::screenAt(restoredNormal.center());
        if (screen == nullptr)
        {
            screen = QGuiApplication::primaryScreen();
        }
        if (screen != nullptr)
        {
            const QRect available = screen->availableGeometry();
            const bool usable = !restoredNormal.isEmpty() && restoredNormal.intersects(available)
                                && this->geometry().intersects(available);
            const bool strip = usable
                               && (restoredNormal.width() > restoredNormal.height() * 5 / 2
                                   || (restoredNormal.width() >= available.width() * 92 / 100
                                       && restoredNormal.height() <= available.height() * 55 / 100));
            if (!usable || strip)
            {
                setWindowState(Qt::WindowNoState);
                const QRect rect = defaultWindowRect(available);
                resize(rect.size());
                move(rect.topLeft());
            }
        }
    }
    if (!smartSnapshot)
    {
        const auto orientation = static_cast<Qt::Orientation>(
            settings.value(QStringLiteral("layout/orientation"), static_cast<int>(Qt::Horizontal)).toInt());
        m_outerSplitter->setOrientation(orientation);
    }

    setPaneCount(smartSnapshot ? smartSnapshot->paneCount
                               : settings.value(QStringLiteral("layout/paneCount"), 2).toInt());
    for (int index = 0; index < static_cast<int>(m_panes.size()); ++index)
    {
        PanelTabs* pane = m_panes[static_cast<std::size_t>(index)];
        if (pane == nullptr)
        {
            continue;
        }
        const QString prefix = QStringLiteral("session/pane%1").arg(index);
        const bool smartPane = smartSnapshot && index < smartSnapshot->panes.size()
                               && !smartSnapshot->panes.at(static_cast<std::size_t>(index)).tabPaths.isEmpty();
        const QStringList paths =
            smartPane ? smartSnapshot->panes.at(static_cast<std::size_t>(index)).tabPaths
                      : settings.value(prefix + QStringLiteral("Tabs")).toString().split(u'\n', Qt::SkipEmptyParts);
        const int active = smartPane ? smartSnapshot->panes.at(static_cast<std::size_t>(index)).activeTab
                                     : settings.value(prefix + QStringLiteral("Active"), 0).toInt();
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
            // Restore pin/lock/color/group when the saved states line up
            // with the tabs just restored; a missing key (older session)
            // or any path mismatch keeps the plain-paths behavior.
            const QString serializedStates =
                settings.value(prefix + QStringLiteral("TabStates")).toString();
            if (!serializedStates.isEmpty())
            {
                const QList<TabSessionState> tabStates =
                    PanelTabs::deserializeTabStates(serializedStates);
                QStringList statePaths;
                statePaths.reserve(tabStates.size());
                for (const TabSessionState& state : tabStates)
                {
                    statePaths.append(state.path);
                }
                if (statePaths == pane->tabPaths())
                {
                    pane->applyTabSessionStates(tabStates);
                }
            }
            if (smartPane)
            {
                if (PanelWidget* panel = pane->currentPanel())
                {
                    panel->restoreViewMode(
                        smartSnapshot->panes.at(static_cast<std::size_t>(index)).viewMode);
                }
            }
        }
    }

    if (smartSnapshot)
    {
        // Apply the snapshot zoom per panel only. A full setFontZoomAll()
        // cascade here (window font + toolbar rebuild) runs while the
        // pre-restore panels are still pending deferred deletion and
        // corrupted the layout at show() time. Panels already start at
        // the ini global zoom, so this is normally a no-op.
        for (PanelTabs* pane : m_panes)
        {
            if (pane != nullptr)
            {
                if (PanelWidget* panel = pane->currentPanel())
                {
                    panel->setFontZoomPercent(smartSnapshot->fontZoom);
                }
            }
        }
    }
    // Per-pane font zoom overrides (independent panel scaling); skipped
    // while zoom synchronization is on (every panel uses the global).
    for (int index = 0; !m_zoomSyncState && index < m_paneCount; ++index)
    {
        const QVariant stored = settings.value(QStringLiteral("view/fontZoomPane%1").arg(index));
        if (stored.isValid() && m_panes[static_cast<std::size_t>(index)] != nullptr)
        {
            if (PanelWidget* panel = m_panes[static_cast<std::size_t>(index)]->currentPanel())
            {
                panel->setFontZoomPercent(stored.toInt());
            }
        }
    }

    const int activePane = std::clamp(smartSnapshot ? smartSnapshot->activePane
                                                    : settings.value(QStringLiteral("session/activePane"), 0).toInt(),
                                      0, m_paneCount - 1);
    if (PanelWidget* panel = m_panes[static_cast<std::size_t>(activePane)]->currentPanel())
    {
        panel->focusView();
    }
}

void MainWindow::saveSmartWorkspace()
{
    if (!m_primary
        || !Settings::instance().value(QStringLiteral("behavior/smartWorkspaceRestore"), true).toBool())
    {
        return;
    }
    WorkspaceSnapshot snapshot;
    snapshot.geometry = saveGeometry();
    snapshot.splitterState = m_outerSplitter->saveState();
    snapshot.paneCount = m_paneCount;
    PanelTabs* activeTabsForSnapshot = m_activeTabs;
    if (m_columnModeActive && m_columnSavedActiveTabs != nullptr)
    {
        activeTabsForSnapshot = m_columnSavedActiveTabs;
    }
    snapshot.activePane = activeTabsForSnapshot != nullptr ? paneIndexOf(activeTabsForSnapshot) : 0;
    snapshot.fontZoom = m_fontZoom;
    snapshot.savedAtUtc = QDateTime::currentDateTimeUtc();
    for (int index = 0; index < m_paneCount; ++index)
    {
        WorkspacePaneState paneState;
        if (PanelTabs* pane = m_panes[static_cast<std::size_t>(index)])
        {
            paneState.tabPaths = pane->tabPaths();
            paneState.activeTab = pane->currentIndex();
            if (PanelWidget* panel = pane->currentPanel())
            {
                paneState.viewMode = panel->currentViewMode();
            }
        }
        snapshot.panes.append(paneState);
    }
    SmartWorkspace::saveAutosave(snapshot);
}

void MainWindow::toggleSplitOrientation()
{
    const Qt::Orientation orientation =
        m_outerSplitter->orientation() == Qt::Horizontal ? Qt::Vertical : Qt::Horizontal;
    m_outerSplitter->setOrientation(orientation);
    Settings::instance().setValue(QStringLiteral("layout/orientation"), static_cast<int>(orientation));
    if (m_toolbarHost != nullptr)
    {
        m_toolbarHost->setMiddleBarHorizontal(orientation == Qt::Vertical);
    }
    rebuildToolbar();
}

void MainWindow::refreshMiddleBar(const QList<ToolbarDef>& defs)
{
    if (m_middleHost == nullptr || m_middleLayout == nullptr || m_outerSplitter == nullptr)
    {
        return;
    }
    // Keep the host layout direction in step with the actual splitter
    // orientation (restore/loadWorkspace can change it between rebuilds).
    if (m_toolbarHost != nullptr)
    {
        m_toolbarHost->setMiddleBarHorizontal(m_outerSplitter->orientation() == Qt::Vertical);
    }
    // Mirror ToolbarHost: a visible "middle" def with at least one
    // non-line-break button produces a bar in the middle host. The bar is
    // an ordinary toolbar def built by ToolbarHost; there is no generated
    // widget content here anymore.
    bool hasUserMiddleBar = false;
    for (const ToolbarDef& def : defs)
    {
        if (!def.visible || def.position != QStringLiteral("middle"))
        {
            continue;
        }
        for (const ToolbarButtonDef& button : def.buttons)
        {
            if (!(button.type == ToolbarButtonType::Separator && button.separatorStyle == 2))
            {
                hasUserMiddleBar = true;
                break;
            }
        }
        if (hasUserMiddleBar)
        {
            break;
        }
    }
    m_hasUserMiddleBar = hasUserMiddleBar;
    m_middleBarShown = hasUserMiddleBar;
    m_middleHost->setVisible(hasUserMiddleBar);
    fixMiddleSplitter();
}

QList<ToolbarDef> MainWindow::materializeMiddleBar(const QList<ToolbarDef>& defs, bool legacyToggleOn,
                                                   const QStringList& bookmarks, const QStringList& driveRoots)
{
    if (!legacyToggleOn)
    {
        return defs;
    }
    for (const ToolbarDef& def : defs)
    {
        if (def.position == QStringLiteral("middle"))
        {
            return defs;
        }
    }
    // TC vertical bar (TCClone/data/vertical.bar): the frequent F-key
    // operations stacked between the panels. Bookmarks/drives parameters
    // are kept for signature compatibility but no longer used.
    Q_UNUSED(bookmarks);
    Q_UNUSED(driveRoots);
    const auto makeTcActionButton = [](const char* id) {
        ToolbarButtonDef button;
        button.type = ToolbarButtonType::Action;
        button.id = QString::fromLatin1(id);
        return button;
    };
    const auto makeTcSeparator = [] {
        ToolbarButtonDef button;
        button.type = ToolbarButtonType::Separator;
        return button;
    };

    ToolbarDef middle;
    middle.name = tr("Middle Bar");
    middle.position = QStringLiteral("middle");
    middle.visible = true;
    middle.buttons = {makeTcActionButton("view"),        makeTcActionButton("edit"),
                      makeTcActionButton("copy"),        makeTcActionButton("move"),
                      makeTcSeparator(),                 makeTcActionButton("createArchive"),
                      makeTcActionButton("newFolder")};

    // (Bookmark/drive navigation buttons were replaced by the TC
    // vertical-bar actions above.)

    QList<ToolbarDef> result = defs;
    result.append(middle);
    return result;
}

QList<ToolbarDef> MainWindow::migrateLegacyMiddleBar(const QList<ToolbarDef>& defs)
{
    Settings& settings = Settings::instance();
    const bool initialized = settings.value(QStringLiteral("tabs/middleBarInitializedV1"), false).toBool();
    const bool legacyToggle = settings.value(QStringLiteral("behavior/showMiddleBar"), false).toBool();
    const bool hasMiddleDef = std::any_of(defs.cbegin(), defs.cend(), [](const ToolbarDef& def) {
        return def.position == QStringLiteral("middle");
    });

    QList<ToolbarDef> result = defs;
    bool changed = false;
    if (!hasMiddleDef && !initialized)
    {
        // First run of this build: materialize a visible Middle Bar with
        // bookmarks + drives only when the legacy toggle asked for the
        // gutter; otherwise the strip stays opt-in (no def is created).
        // The marker keeps a later explicit deletion from being undone.
        const QStringList bookmarks =
            settings.value(QLatin1String(settingsKey::navigationBookmarks)).toStringList();
        result = materializeMiddleBar(defs, legacyToggle, bookmarks, middleBarDriveRoots());
        changed = result.size() != defs.size();
    }
    else if (hasMiddleDef && !initialized && legacyToggle)
    {
        // Legacy toggle was on: show the existing Middle Bar even if it was
        // saved hidden. Without the toggle, a hidden def stays hidden (the
        // strip is opt-in, like TC/DC chrome); explicit choices stick
        // because the marker is set below.
        for (ToolbarDef& def : result)
        {
            if (def.position == QStringLiteral("middle") && !def.visible)
            {
                def.visible = true;
                changed = true;
            }
        }
    }

    if (changed && !ToolbarDefinitions::save(result))
    {
        return result; // retry on the next start (marker not set)
    }
    if (!initialized)
    {
        settings.setValue(QStringLiteral("tabs/middleBarInitializedV1"), true);
    }
    if (legacyToggle)
    {
        settings.remove(QStringLiteral("behavior/showMiddleBar"));
    }
    return result;
}

QStringList MainWindow::middleBarDriveRoots()
{
    QStringList roots;
    for (const QStorageInfo& storage : QStorageInfo::mountedVolumes())
    {
        if (storage.isValid() && !storage.rootPath().isEmpty())
        {
            roots.append(QDir::toNativeSeparators(storage.rootPath()));
        }
    }
    return roots;
}

void MainWindow::setMiddleBarVisible(bool visible)
{
    QList<ToolbarDef> defs = ToolbarDefinitions::load();
    const qsizetype loadedCount = defs.size();
    defs = materializeMiddleBar(defs, visible,
                                 Settings::instance()
                                     .value(QLatin1String(settingsKey::navigationBookmarks))
                                     .toStringList(),
                                 middleBarDriveRoots());
    bool toggled = false;
    for (ToolbarDef& def : defs)
    {
        if (def.position == QStringLiteral("middle") && def.visible != visible)
        {
            def.visible = visible;
            toggled = true;
        }
    }
    if (toggled || defs.size() != loadedCount)
    {
        ToolbarDefinitions::save(defs);
    }
    if (m_toolbarHost != nullptr)
    {
        m_toolbarHost->setMiddleBarHorizontal(m_outerSplitter != nullptr
                                              && m_outerSplitter->orientation() == Qt::Vertical);
        m_toolbarHost->rebuild(this, defs);
    }
    refreshMiddleBar(defs);
}

bool MainWindow::isMiddleBarGapPosition(const QPoint& splitterPos) const
{
    if (m_outerSplitter == nullptr || m_leftContainer == nullptr || m_rightColumn == nullptr)
    {
        return false;
    }
    // The strip sits at the left container's trailing edge, so the
    // gap (splitter handle between the container and the right
    // column, at zero strip width while hidden) is measured from the
    // container's edge, not the left column's.
    const int tolerance = m_outerSplitter->handleWidth() + 2;
    if (m_outerSplitter->orientation() == Qt::Horizontal)
    {
        const int leftRight = m_leftContainer->x() + m_leftContainer->width();
        const int rightLeft = m_rightColumn->x();
        return splitterPos.x() >= leftRight - tolerance && splitterPos.x() < rightLeft + tolerance;
    }
    const int topBottom = m_leftContainer->y() + m_leftContainer->height();
    const int bottomTop = m_rightColumn->y();
    return splitterPos.y() >= topBottom - tolerance && splitterPos.y() < bottomTop + tolerance;
}

void MainWindow::showMiddleBarContextMenu(const QPoint& globalPos)
{
    bool shown = false;
    for (const ToolbarDef& def : ToolbarDefinitions::load())
    {
        if (!def.visible || def.position != QStringLiteral("middle"))
        {
            continue;
        }
        for (const ToolbarButtonDef& button : def.buttons)
        {
            if (!(button.type == ToolbarButtonType::Separator && button.separatorStyle == 2))
            {
                shown = true;
                break;
            }
        }
        if (shown)
        {
            break;
        }
    }

    QMenu menu(this);
    auto* showAction = menu.addAction(tr("Show Middle Bar"));
    showAction->setCheckable(true);
    showAction->setChecked(shown);
    menu.addSeparator();
    auto* customizeAction = menu.addAction(tr("Customize Toolbars..."));
    QAction* picked = menu.exec(globalPos);
    if (picked == showAction)
    {
        setMiddleBarVisible(showAction->isChecked());
    }
    else if (picked == customizeAction)
    {
        customizeToolbars();
    }
}

void MainWindow::fixMiddleSplitter()
{
    if (m_middleHost == nullptr || m_outerSplitter == nullptr || m_leftContainerLayout == nullptr)
    {
        return;
    }
    // The middle strip lives inside the left container at its trailing
    // edge: the right edge for side-by-side panels (vertical strip in
    // the column under the left pane's "+" button), the bottom edge
    // for stacked panels (horizontal strip). Its thickness along the
    // panels axis is fixed by ToolbarHost (40px while shown, 0 while
    // hidden), so no outer-splitter sizes need enforcing here: the
    // outer splitter only splits the container from the right column.
    const bool stacked = m_outerSplitter->orientation() == Qt::Vertical;
    m_leftContainerLayout->setDirection(stacked ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    const QString borderStyle = stacked
        ? QStringLiteral("QWidget#middleBarHost { border-top: 1px solid palette(mid); }")
        : QStringLiteral("QWidget#middleBarHost { border-left: 1px solid palette(mid); }");
    if (m_middleHost->styleSheet() != borderStyle)
    {
        m_middleHost->setStyleSheet(borderStyle);
    }
    if (m_panes[0] != nullptr)
    {
        // Side-by-side with the strip shown: pane0's "+" is centered
        // over the strip column, exactly on the vertical line of the
        // middle-bar buttons below it. Otherwise (strip hidden, or
        // stacked panels) it sits flush with the pane's right edge,
        // with no reserved empty column inside the pane either way.
        const int columnWidth = (!stacked && m_middleBarShown) ? kMiddleBarThickness : 0;
        m_panes[0]->setNewTabButtonExternal(m_leftContainer, columnWidth, m_middleLayout);
    }
}

void MainWindow::unlockMasterPasswordAtStartup()
{
    if (!m_primary || m_masterPasswordStore == nullptr)
    {
        return;
    }
    if (!Settings::instance().value(QStringLiteral("vault/enabled"), false).toBool())
    {
        return;
    }
    if (m_masterPasswordStore->isUnlocked()
        || !QFileInfo::exists(m_masterPasswordStore->vaultPath()))
    {
        return;
    }
    bool ok = false;
    const QString password = QInputDialog::getText(
        this, tr("Master password"),
        tr("Unlock the master password vault (%1):")
            .arg(QDir::toNativeSeparators(m_masterPasswordStore->vaultPath())),
        QLineEdit::Password, QString(), &ok);
    if (!ok || password.isEmpty())
    {
        return; // stay locked; the vault can be unlocked later in Settings
    }
    if (!m_masterPasswordStore->unlock(password))
    {
        QMessageBox::warning(this, tr("Master password"),
                             tr("Could not unlock the vault:\n%1").arg(m_masterPasswordStore->lastError()));
    }
}

void MainWindow::openSettings()
{
    if (settingsDialog)
    {
        if (settingsDialog->isMinimized())
        {
            settingsDialog->showNormal();
        }
        settingsDialog->show();
        settingsDialog->raise();
        settingsDialog->activateWindow();
        return;
    }
    auto* dialog = new SettingsDialog(this);
    settingsDialog = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowModality(Qt::NonModal);
    connect(dialog, &QDialog::finished, dialog, [dialog] {
        if (settingsDialog == dialog)
        {
            activeIconSnapshots.reset();
            settingsDialog.clear();
        }
    });
    dialog->setMasterPasswordStore(m_masterPasswordStore);
    QStringList knownIds = m_toolbarActions.keys();
    std::sort(knownIds.begin(), knownIds.end());
    dialog->setToolbarActionIds(knownIds);
    dialog->setToolbarActionCategories(toolbarActionCategories());
    dialog->setContextProvider([this] {
        return placeholderContextForPanel(m_activePanel.data(),
                                          m_activePanel != nullptr ? m_activePanel->selectedPaths() : QStringList{});
    });
    QList<QPair<QString, QString>> iconTargets;
    iconTargets.reserve(m_toolbarActions.size());
    for (auto it = m_toolbarActions.cbegin(); it != m_toolbarActions.cend(); ++it)
    {
        iconTargets.append({it.key(), it.value()->text().remove(u'&')});
    }
    std::sort(iconTargets.begin(), iconTargets.end(),
              [](const QPair<QString, QString>& lhs, const QPair<QString, QString>& rhs) {
                  return lhs.second.toLower() < rhs.second.toLower();
              });
    dialog->setActionIconTargets(iconTargets);
    const auto icons = std::make_shared<QList<IconSnapshot>>();
    activeIconSnapshots = icons;
    const auto windows = [] {
        QList<QPointer<MainWindow>> result;
        for (QWidget* widget : QApplication::topLevelWidgets())
        {
            if (auto* window = qobject_cast<MainWindow*>(widget))
            {
                result.append(QPointer<MainWindow>(window));
            }
        }
        return result;
    };
    for (const auto& window : windows())
    {
        for (PanelTabs* pane : window->m_panes)
        {
            if (pane == nullptr)
            {
                continue;
            }
            for (PanelWidget* panel : pane->panels())
            {
                const int pixels = panelIconOverride(panel);
                icons->append(IconSnapshot{panel, pixels, pixels});
            }
        }
    }
    const auto dispatch = [windows, icons](void (MainWindow::*updateWindow)()) {
        // Wheel/menu edits made between previews become the new rollback values.
        for (IconSnapshot& entry : *icons)
        {
            if (entry.panel && panelIconOverride(entry.panel) != entry.lastApplied)
            {
                entry.original = panelIconOverride(entry.panel);
            }
        }
        for (const auto& window : windows())
        {
            if (window)
            {
                (window.data()->*updateWindow)();
            }
        }
        for (IconSnapshot& entry : *icons)
        {
            if (entry.panel)
            {
                entry.lastApplied = panelIconOverride(entry.panel);
            }
        }
    };
    connect(dialog, &SettingsDialog::settingsApplied, dialog, [dispatch] { dispatch(&MainWindow::applySettings); });
    connect(dialog, &SettingsDialog::appearancePreview, dialog, [dispatch] { dispatch(&MainWindow::refreshAppearance); });
    connect(dialog, &QDialog::rejected, dialog, [icons] {
        // done() already restored the global setting. The per-panel setter writes
        // that same key, so preserve its final value (including an external edit).
        Settings& settings = Settings::instance();
        const QString key = QStringLiteral("view/iconSizePx");
        const QVariant global = settings.value(key);
        const QSignalBlocker blocker(settings);
        for (const IconSnapshot& entry : *icons)
        {
            if (entry.panel && entry.original && *entry.original != entry.lastApplied
                && panelIconOverride(entry.panel) == entry.lastApplied)
            {
                setPanelIconOverride(entry.panel, *entry.original);
            }
        }
        if (settings.value(key) != global)
        {
            if (global.isValid())
            {
                settings.setValue(key, global);
            }
            else
            {
                settings.remove(key);
            }
        }
    });
    connect(dialog, &SettingsDialog::toolbarsPreview, this,
            [this](const QList<ToolbarDef>& defs) {
                QTimer::singleShot(0, this, [this, defs] {
                    if (m_toolbarHost != nullptr)
                    {
                        m_toolbarHost->rebuild(this, defs);
                        refreshMiddleBar(defs);
                        fixMiddleSplitter();
                    }
                });
            });
    dialog->show();
}

void MainWindow::refreshAppearance()
{
    Settings& settings = Settings::instance();
    m_fontZoom = std::clamp(settings.value(QStringLiteral("view/fontZoom"), 100).toInt(), 50, 250);
    m_zoomSyncState = settings.value(QStringLiteral("view/synchronizeZoom"), false).toBool();
    setFont(interfaceFont(m_fontZoom));
    if (m_columnBrowser != nullptr)
    {
        // Column zoom is per-column and independent of the window font zoom.
        m_columnBrowser->setBaseFont(interfaceFont(100));
        m_columnBrowser->refreshStyle();
    }

    const QVariant iconSizeValue = settings.value(QStringLiteral("view/iconSizePx"));
    const int iconPixels = iconSizeValue.isValid() ? std::clamp(iconSizeValue.toInt(), 16, 256) : -1;
    const bool iconSizeChanged = iconPixels != m_lastAppliedIconSize;
    m_lastAppliedIconSize = iconPixels;
    for (std::size_t index = 0; index < m_panes.size(); ++index)
    {
        PanelTabs* pane = m_panes[index];
        if (pane == nullptr)
        {
            continue;
        }
        // Synchronization temporarily masks independent overrides, including during preview.
        const int zoom = m_zoomSyncState ? m_fontZoom
            : settings.value(QStringLiteral("view/fontZoomPane%1").arg(static_cast<int>(index)), m_fontZoom).toInt();
        for (PanelWidget* panel : pane->panels())
        {
            if (panel->fontZoomPercent() != zoom)
            {
                panel->setFontZoomPercent(zoom);
            }
            if (iconSizeChanged)
            {
                setPanelIconOverride(panel, iconPixels);
            }
            panel->refreshAppearance();
        }
    }
    if (m_columnTabs != nullptr)
    {
        for (PanelWidget* panel : m_columnTabs->panels())
        {
            if (panel->fontZoomPercent() != m_fontZoom)
            {
                panel->setFontZoomPercent(m_fontZoom);
            }
            if (iconSizeChanged)
            {
                setPanelIconOverride(panel, iconPixels);
            }
            panel->refreshAppearance();
        }
    }
    if (m_systemMonitorBar != nullptr)
    {
        m_systemMonitorBar->refreshAppearance();
    }
    updateOperationStatus();
}

void MainWindow::applySettings()
{
    Settings& settings = Settings::instance();
    if (m_commandLineBar != nullptr)
    {
        m_commandLineBar->setVisible(settings.value(QStringLiteral("behavior/showCommandLine"), true).toBool());
    }
    updateTrayIcon();
    m_queue->setMaxParallelOperations(settings.value(QStringLiteral("operations/maxParallel"), 2).toInt());
    refreshAppearance();
    applySystemMonitorPlacement();

    const auto orientation =
        static_cast<Qt::Orientation>(settings.value(QStringLiteral("layout/orientation"),
                                                     static_cast<int>(Qt::Horizontal))
                                         .toInt());
    if (m_outerSplitter != nullptr && m_outerSplitter->orientation() != orientation)
    {
        m_outerSplitter->setOrientation(orientation);
    }
    const int paneCount = settings.value(QStringLiteral("layout/paneCount"), 2).toInt();
    if (m_fourPanesAction != nullptr && m_fourPanesAction->isChecked() != (paneCount == 4))
    {
        m_fourPanesAction->setChecked(paneCount == 4);
    }
    if (m_columnModeAction != nullptr && m_columnModeAction->isChecked() != m_columnModeActive)
    {
        const QSignalBlocker blocker(m_columnModeAction);
        m_columnModeAction->setChecked(m_columnModeActive);
    }

    // The global view/modeV2 is only the default for newly created panels.
    // Existing panels keep their own modes: forcing one global mode onto
    // every panel here would flatten a deliberate "left Details, right
    // Icons" setup whenever any unrelated setting is applied.

    const bool showHidden =
        settings.value(QLatin1String(settingsKey::behaviorShowHidden), false).toBool();
    for (PanelTabs* pane : m_panes)
    {
        if (pane == nullptr)
        {
            continue;
        }
        for (PanelWidget* panel : pane->panels())
        {
            // Cancel can emit settingsApplied after rolling back appearance only.
            if (panel->model()->showHidden() != showHidden)
            {
                panel->model()->setShowHidden(showHidden);
                panel->refresh();
            }
        }
    }

    // Per-action icon overrides may have changed in Settings.
    for (auto it = m_toolbarActions.cbegin(); it != m_toolbarActions.cend(); ++it)
    {
        it.value()->setIcon(toolbarActionIcon(it.key()));
    }

    // Toolbars were persisted by the Settings dialog (toolbars.json).
    if (m_toolbarHost != nullptr)
    {
        m_toolbarHost->setMiddleBarHorizontal(orientation == Qt::Vertical);
        const QList<ToolbarDef> defs = ToolbarDefinitions::load();
        // No base icon size is passed: the toolbar keeps its own base size.
        // Deriving it from the active panel made the toolbar icons change
        // size whenever any setting was applied, even unchanged ones.
        m_toolbarHost->rebuild(this, defs);
        refreshMiddleBar(defs);
        fixMiddleSplitter();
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
