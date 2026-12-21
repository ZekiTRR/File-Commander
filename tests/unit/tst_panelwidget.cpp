#include "fccore/Settings.h"
#include "fccore/TimeUtils.h"
#include "../../src/fcui/src/RecentHighlight.h"
#include "fcui/ActionIcons.h"
#include "fcui/CommandLineBar.h"
#include "fcui/ColumnBrowserWidget.h"
#include "fcui/ContextMenuItems.h"
#include "fcui/DirectorySizeService.h"
#include "fcui/GitGraphLayout.h"
#include "fcui/HexEditorView.h"
#include "fcui/SmartWorkspace.h"
#include "fcui/DirectoryTreeListModel.h"
#include "fcui/DirectoryTreeModel.h"
#include "fcui/DiskAnalyzerDialog.h"
#include "fcui/ImageDecodeService.h"
#include "fcui/ImageViewerWidget.h"
#include "fcui/QuickAccessPanel.h"
#include "fcui/FileTableModel.h"
#include "fcui/FindPanel.h"
#include "fcui/IconService.h"
#include "fcui/PanelTabs.h"
#include "fcui/PanelWidget.h"
#include "fcui/LuaScriptEngine.h"
#include "fcui/MainWindow.h"
#include "fcui/SettingsDialog.h"
#include "fcui/TerminalWidget.h"
#include "fcui/FileTags.h"
#include "fcui/GitStatusService.h"
#include "fcui/PlaceholderExpander.h"
#include "fcui/PreviewPane.h"
#include "fcui/SystemMonitor.h"
#include "fcui/ToolbarDefinitions.h"
#include "fcui/ToolbarHost.h"
#include "fcui/ToolbarTcBar.h"
#include "fcui/ToolbarDcBar.h"
#include "fcui/ViewerWindow.h"
#include "fcsearch/FileIndex.h"
#include "fcwin/DirectoryChangeWatcher.h"
#include "fcwin/SystemMetrics.h"
#include "fpfs/ArchiveProvider.h"

#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QBoxLayout>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDockWidget>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QTableView>
#include <QSpinBox>
#include <QPointer>
#include <QCryptographicHash>
#include <QMainWindow>
#include <QToolBar>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QListWidget>
#include <QFontMetrics>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMessageBox>
#include <QMenu>
#include <QMouseEvent>
#include <QSignalSpy>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QScrollBar>
#include <QTreeView>
#include <QTabBar>
#include <QTabWidget>
#include <QToolButton>
#include <QIcon>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPixmap>
#include <QSplitter>
#include <QStackedWidget>
#include <QStorageInfo>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QPushButton>
#include <QUuid>
#include <QTextBrowser>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>

namespace {

// Sends a mouse event with explicit button state: QTest::mouseMove cannot
// hold the left button down, but a real drag needs MouseMove events with
// buttons == LeftButton.
void sendMouseEvent(QWidget* target, QEvent::Type type, const QPoint& position, Qt::MouseButton button,
                    Qt::MouseButtons buttons)
{
    QMouseEvent event(type, QPointF(position), QPointF(target->mapToGlobal(position)), button, buttons,
                      Qt::NoModifier);
    QApplication::sendEvent(target, &event);
}

// Re-grab the right border on every call because each drag moves it.
void dragColumnBorder(QHeaderView* header, int logical, int deltaX)
{
    const int y = header->height() / 2;
    const int borderX = header->sectionViewportPosition(logical) + header->sectionSize(logical) - 2;
    sendMouseEvent(header->viewport(), QEvent::MouseButtonPress, QPoint(borderX, y), Qt::LeftButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseMove, QPoint(borderX + deltaX, y), Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseButtonRelease, QPoint(borderX + deltaX, y),
                   Qt::LeftButton, Qt::NoButton);
}

void dragNameBorder(QHeaderView* header, int deltaX)
{
    dragColumnBorder(header, fc::FileTableModel::NameColumn, deltaX);
}

bool chooseColumnProfile(QHeaderView* header, const QString& name)
{
    bool triggered = false;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, header, [&] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu)
            return;
        for (auto* action : menu->findChildren<QAction*>())
        {
            if (action->isCheckable() && action->text() == name)
            {
                action->trigger();
                triggered = true;
                break;
            }
        }
        menu->close();
    });
    timer.start(0);
    header->customContextMenuRequested(QPoint(5, 5));
    return triggered;
}

// Settings is an exe-local singleton. Run just this slot beside a disposable
// profile, even when the parent process has already initialized Settings.
template<typename Test>
void withTemporaryPanelProfile(Test test)
{
    const QString bin = QCoreApplication::applicationDirPath();
    if (qEnvironmentVariableIsSet("FC_PANEL_TEST_DIR"))
    {
        QCOMPARE(bin, qEnvironmentVariable("FC_PANEL_TEST_DIR"));
        fc::Settings::instance().initialize();
        test();
        return;
    }

    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    const QString exe = profile.filePath(QStringLiteral("panel-test.exe"));
    QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), exe));
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("FC_PANEL_TEST_DIR"), profile.path());
    env.insert(QStringLiteral("PATH"), QDir::toNativeSeparators(bin) + QDir::listSeparator()
                                          + env.value(QStringLiteral("PATH")));
    env.insert(QStringLiteral("QT_PLUGIN_PATH"), QCoreApplication::libraryPaths().join(QDir::listSeparator()));
    QProcess child;
    child.setProcessEnvironment(env);
    child.setProcessChannelMode(QProcess::MergedChannels);
    child.start(exe, {QString::fromLatin1(QTest::currentTestFunction())});
    const bool finished = child.waitForFinished(120000);
    if (!finished)
    {
        const QString reason = child.errorString();
        child.kill();
        child.waitForFinished(5000);
        const QByteArray output = child.readAll();
        QVERIFY2(false, qPrintable(reason + QStringLiteral("\n") + QString::fromLocal8Bit(output)));
    }
    const QByteArray output = child.readAll();
    QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0, output.constData());
}

const QStringList& monitorSettingKeys()
{
    static const QStringList keys = {
        QStringLiteral("monitor/order"),      QStringLiteral("monitor/cpuEnabled"),
        QStringLiteral("monitor/ramEnabled"), QStringLiteral("monitor/gpuEnabled"),
    };
    return keys;
}

const QStringList& legacyMonitorSettingKeys()
{
    static const QStringList keys = {
        QStringLiteral("monitor/position"), QStringLiteral("monitor/cpuMode"),
        QStringLiteral("monitor/ramMode"),  QStringLiteral("monitor/gpuMode"),
    };
    return keys;
}

QHash<QString, QVariant> snapshotMonitorSettings(fc::Settings& settings)
{
    QHash<QString, QVariant> snapshot;
    for (const QString& key : monitorSettingKeys())
    {
        snapshot.insert(key, settings.value(key));
    }
    return snapshot;
}

void restoreMonitorSettings(fc::Settings& settings, const QHash<QString, QVariant>& snapshot)
{
    for (const QString& key : monitorSettingKeys())
    {
        const QVariant original = snapshot.value(key);
        if (original.isValid())
        {
            settings.setValue(key, original);
        }
        else
        {
            settings.remove(key);
        }
    }
}

fc::win::SystemMetricsSample fixedMonitorSample()
{
    fc::win::SystemMetricsSample sample;
    sample.cpuPercent = 23.0;
    sample.memoryTotalBytes = 16ULL * 1024ULL * 1024ULL * 1024ULL;
    sample.memoryUsedBytes = 4ULL * 1024ULL * 1024ULL * 1024ULL;
    sample.memoryFreeBytes = 12ULL * 1024ULL * 1024ULL * 1024ULL;
    sample.gpuPercent = 7.0;
    sample.gpuAvailable = true;
    return sample;
}

} // namespace

class PanelWidgetTest final : public QObject
{
    Q_OBJECT

private slots:
    void manualWidthSurvivesRefreshAndRestoreThenDoubleClickFits();
    void columnProfilesRestorePixelWidthsAcrossPanelSizes();
    void refreshAppearanceRecomputesMetricsWithoutChangingZoom();
    void flatTransitionsDoNotMarkExistingItemsAsNew();
    void settingsDialogIsNonModalAndEscapeRevertsPreview();
    void nameColumnDragResizesNormally();
    void nameColumnDragKeepsPaneFilled();
    void nameColumnDragWhenLastCompensatesLeft();
    void nameColumnCanBeMadeVeryNarrow();
    void startupAutoFitsColumnsToContent();
    void startupAutoFitShrinksNameBeforeOthers();
    void selectedSizeShownInStatus();
    void iconPixelSizeAppliesToListView();
    void treeListModelExpandsLazily();
    void previewPaneShowsTextContent();
    void iconsAvailableForDllAndShortcut();
    void wheelScrollsByRowsInIconMode();
    void fontZoomScalesPanelFont();
    void panelSizesStableOnNavigate();
    void sideButtonsNavigateHistory();
    void hiddenPanelStopsDirectoryPollTimer();
    void failedNavigationRollsBack();
    void hexEditorRejectsOversizedFile();
    void hexEditorFontChangeUpdatesPageStepAndPreservesSelection();
    void tabPinAndLock();
    void tabSessionStatesRoundtrip();
    void tabDetachRemovesTab();
    void reopenClosedTabRoundtrip();
    void minimizeToTrayHidesInsteadOfClosing();
    void fileTagsRoundtrip();
    void highlightNewItemsColorsRecentEntries();
    void recentHighlightBoundaries();
    void oldFolderDoesNotInheritChildHighlight();
    void upRowHasTcIcon();
    void directoryTreeKeepsRootsAndHighlightsNew();
    void quickAccessModeSwitchDoesNotRebuild();
    void quickAccessOpenPanelTracksPlacesFontZoom();
    void placesRecycleBinHasIcon();
    void gitStatusColumnReflectsRepo();
    void viewerOpensImageInImageMode();
    void viewerTextEditingRoundtrip();
    void viewerImageEditingRoundtrip();
    void viewerOpensPdfAsRawBytes();
    void deleteKeyMirrorsF8();
    void flatViewUpEntryAndExitToCursor();
    void flatViewHotkeyIsRebindable();
    void selectionPreservedAcrossRefresh();
    void externalDeletionRefreshesPanel();
    void cursorFallbackAndToggleSelection();
    void selectPathsNormalizeAndIgnoreStaleAfterNavigation();
    void spaceMarksFirstFileImmediately();
    void diskAnalyzerShowsLegendAndTables();
    void imageViewerWidgetZoomAndTransform();
    void imageViewerRestoresPanAfterShrinkToFitIsCancelled();
    void imageDecodeServiceLoadsAndCaches();
    void viewerNavigatesFolderImages();
    void folderSizeServiceToggle();
    void smartWorkspaceRoundtrip();
    void gitGraphLanesBasic();
    void actionIconsDistinct();
    void newTabButtonMatchesTabBarHeight();
    void newTabButtonHidesOnTabOverflow();
    void newTabButtonNeverCoversScrollArrows();
    void findPanelLiveFilterAndSearch();
    void findPanelCtrlFEndToEnd();
    void typedFilterDoesNotOpenFolders();
    void typedFilterPreservesSelectionAndCursor();
    void typedFilterInvalidPatternMarksBadgeOnly();
    void typedFilterSyncsWithFindPanel();
    void typedFilterInTreeListMode();
    void pendingSelectRevealsHiddenTargets();
    void pendingSelectSurvivesReload();
    void navigationDoesNotFlashOldFilter();
    void driveComboInHeaderLeftOfTree();
    void topRuleSpansCentralWidth();
    void tabBarTopEdgeErasedOutsideTabs();
    void inactivePaneTabsAreGray();
    void columnVisibilityToggle();
    void hashColumnActivationCopiesHash();
    void newTabButtonExternalAlignsWithStripColumn();
    void newTabButtonFollowsPaneVisibility();
    void middleBarAlignsUnderNewTabButton();
    void contextMenuCustomItemsMatchAndExpand();
    void actionIconOverridesRoundtrip();
    void tcBarImportExportRoundtrip();
    void dcBarImportExportRoundtrip();
    void toolbarRelativePathsResolve();
    void middleBarHostShowsButtons();
    void middleBarButtonsVisibleInGutter();
    void middleBarThicknessFollowsOrientation();
    void functionKeysBarFollowsSettingAndMigration();
    void hotPathsBarFollowsSettingAndMigration();
    void settingsDialogTracksExternalFKeyBarChange();
    void windowTitleAlwaysShowsMonitorSuffix();
    void settingsDialogSystemMonitorPageLivePreview();
    void middleBarMaterializesFromToggle();
    void placeholderExpanderCore();
    void luaScriptEngineBasic();
    void accessibilityNamesPresent();
    void embeddedTerminalEchoes();
    void globalIndexWatcherUpdates();
    void taskbarIconAssociates();
    void quickViewReplacesOppositePane();
    void columnBrowserZoomPersistsPerDirectory();
    void columnModeShowsPlacesDock();
    void columnModePreviewWidthPersists();
    void commandLineExpandCommand();
    void commandLineBarActiveContext();
};

void PanelWidgetTest::manualWidthSurvivesRefreshAndRestoreThenDoubleClickFits()
{
    withTemporaryPanelProfile([] {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QFile(dir.filePath(QStringLiteral("a.txt"))).open(QIODevice::WriteOnly));
        fc::IconService icons;
        int manualWidth = 0;
        for (int pass = 0; pass < 2; ++pass)
        {
            fc::PanelWidget panel(&icons);
            panel.resize(1100, 500);
            panel.show();
            QVERIFY(QTest::qWaitForWindowExposed(&panel));
            panel.navigateTo(dir.path());
            QTRY_COMPARE(panel.model()->rowCount(), 2 + pass);
            auto* table = panel.findChild<QTableView*>();
            QVERIFY(table);
            auto* header = table->horizontalHeader();
            constexpr int name = fc::FileTableModel::NameColumn;
            if (pass == 0)
            {
                const int initial = header->sectionSize(name);
                QVERIFY(initial > 200);
                dragNameBorder(header, -80);
                manualWidth = header->sectionSize(name);
                QVERIFY(manualWidth < initial);
                QVERIFY(QFile(dir.filePath(QStringLiteral("b.txt"))).open(QIODevice::WriteOnly));
                panel.refresh();
                QTRY_COMPARE(panel.model()->rowCount(), 3);
                QCOMPARE(header->sectionSize(name), manualWidth);
                panel.saveViewState();
                continue;
            }
            QTRY_COMPARE(header->sectionSize(name), manualWidth);
            const int x = header->sectionViewportPosition(name) + manualWidth - 2;
            QTest::mouseDClick(header->viewport(), Qt::LeftButton, Qt::NoModifier,
                               QPoint(x, header->height() / 2));
            QTRY_VERIFY(header->sectionSize(name) < manualWidth);
            QVERIFY(header->sectionSize(name) >= table->fontMetrics().horizontalAdvance(QStringLiteral("a.txt")));
        }
    });
}

void PanelWidgetTest::columnProfilesRestorePixelWidthsAcrossPanelSizes()
{
    withTemporaryPanelProfile([] {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString file = dir.filePath(QStringLiteral("profile.txt"));
        QVERIFY(QFile(file).open(QIODevice::WriteOnly));
        fc::IconService icons;
        constexpr int name = fc::FileTableModel::NameColumn;
        constexpr int size = fc::FileTableModel::SizeColumn;
        constexpr int type = fc::FileTableModel::TypeColumn;
        int defaultWidth = 0;
        int explorerWidth = 0;
        int firstViewportWidth = 0;
        for (int width : {1100, 800})
        {
            fc::PanelWidget panel(&icons);
            panel.resize(width, 500);
            panel.show();
            QVERIFY(QTest::qWaitForWindowExposed(&panel));
            panel.navigateTo(dir.path());
            QTRY_VERIFY(panel.model()->rowForPath(file) >= 0);
            auto* table = panel.findChild<QTableView*>();
            QVERIFY(table);
            auto* header = table->horizontalHeader();
            QVERIFY(header->isSectionHidden(type));
            if (width == 1100)
            {
                firstViewportWidth = table->viewport()->width();
                const int initial = header->sectionSize(name);
                QVERIFY(initial > 200);
                dragNameBorder(header, -90);
                defaultWidth = header->sectionSize(name);
                QVERIFY(defaultWidth < initial);
                QVERIFY(header->sectionSize(size) > 10);
                dragColumnBorder(header, size, -header->sectionSize(size));
            }
            else
            {
                QVERIFY(table->viewport()->width() < firstViewportWidth);
            }
            QCOMPARE(header->sectionSize(name), defaultWidth);
            QCOMPARE(header->sectionSize(size), 10);

            QVERIFY(chooseColumnProfile(header, QStringLiteral("Explorer")));
            QVERIFY(!header->isSectionHidden(type));
            if (width == 1100)
            {
                const int initial = header->sectionSize(name);
                const int target = initial == 180 || defaultWidth == 180
                    ? (initial == 240 || defaultWidth == 240 ? 300 : 240)
                    : 180;
                dragNameBorder(header, target - initial);
                explorerWidth = header->sectionSize(name);
                QCOMPARE(explorerWidth, target);
            }
            QCOMPARE(header->sectionSize(name), explorerWidth);
            QVERIFY(chooseColumnProfile(header, QStringLiteral("Default")));
            QVERIFY(header->isSectionHidden(type));
            QCOMPARE(header->sectionSize(name), defaultWidth);
            QCOMPARE(header->sectionSize(size), 10);
            panel.saveViewState();
        }
    });
}

void PanelWidgetTest::refreshAppearanceRecomputesMetricsWithoutChangingZoom()
{
    withTemporaryPanelProfile([] {
        fc::IconService icons;
        fc::PanelWidget panel(&icons);
        panel.setFontZoomPercent(150);
        auto* table = panel.findChild<QTableView*>();
        QVERIFY(table);
        const QFont font = table->font();
        const int rowHeight = table->verticalHeader()->defaultSectionSize();
        const int headerHeight = table->horizontalHeader()->height();
        table->verticalHeader()->setDefaultSectionSize(rowHeight + 20);
        table->horizontalHeader()->setFixedHeight(headerHeight + 20);
        panel.refreshAppearance();
        panel.refreshAppearance();
        QCOMPARE(panel.fontZoomPercent(), 150);
        QCOMPARE(table->font(), font);
        QCOMPARE(table->verticalHeader()->defaultSectionSize(), rowHeight);
        QCOMPARE(table->horizontalHeader()->height(), headerHeight);
    });
}

void PanelWidgetTest::flatTransitionsDoNotMarkExistingItemsAsNew()
{
    withTemporaryPanelProfile([] {
        // An empty setting loads the default *.txt color in Details mode.
        // Use an explicit empty rule list to isolate recent-item highlighting.
        fc::Settings::instance().setValue(QStringLiteral("view/fileColorsV1"), QStringLiteral("[]"));
        fc::Settings::instance().setValue(QStringLiteral("view/highlightNewItems"), false);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sub = dir.filePath(QStringLiteral("sub"));
        const QString inner = dir.filePath(QStringLiteral("sub/inner.txt"));
        const QString created = dir.filePath(QStringLiteral("sub/created.txt"));
        QVERIFY(QDir().mkpath(sub));
        // The cursor target must not be the default first file on exit.
        QVERIFY(QFile(dir.filePath(QStringLiteral("sub/alpha.txt"))).open(QIODevice::WriteOnly));
        QVERIFY(QFile(inner).open(QIODevice::WriteOnly));
        fc::IconService icons;
        fc::PanelWidget panel(&icons);
        panel.resize(900, 500);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        auto* table = panel.findChild<QTableView*>();
        QVERIFY(table);
        auto* model = panel.model();
        const auto indexFor = [model](const QString& path) {
            return model->index(model->rowForPath(path), fc::FileTableModel::NameColumn);
        };
        const auto hasForeground = [&indexFor](const QString& path) {
            return indexFor(path).data(Qt::ForegroundRole).value<QBrush>().style() != Qt::NoBrush;
        };
        panel.navigateTo(dir.path());
        QTRY_VERIFY(indexFor(sub).isValid());
        const QBrush folderBrush = indexFor(sub).data(Qt::ForegroundRole).value<QBrush>();
        panel.toggleFlatView();
        QTRY_VERIFY(indexFor(inner).isValid());
        QCOMPARE(panel.currentViewMode(), int(fc::PanelWidget::FlatMode));
        QVERIFY(indexFor(sub).isValid());
        QCOMPARE(indexFor(sub).data(Qt::ForegroundRole).value<QBrush>(), folderBrush);
        QVERIFY(!hasForeground(inner));
        table->setCurrentIndex(indexFor(inner));
        panel.restoreViewMode(fc::PanelWidget::DetailsMode);
        QTRY_COMPARE(model->rowCount(), 3);
        QCOMPARE(QDir::cleanPath(panel.currentPath()), sub);
        QTRY_COMPARE(QDir::cleanPath(panel.currentItemPath()), inner);
        QCOMPARE(panel.currentViewMode(), int(fc::PanelWidget::DetailsMode));
        QVERIFY(indexFor(inner).isValid());
        QVERIFY(!hasForeground(inner));
        QVERIFY(QFile(created).open(QIODevice::WriteOnly));
        panel.refresh();
        QTRY_VERIFY(indexFor(created).isValid());
        QVERIFY(indexFor(inner).isValid());
        QVERIFY(!hasForeground(created));
        QVERIFY(!hasForeground(inner));

        // A newly arrived file with an old mtime stays uncolored even when enabled.
        fc::Settings::instance().setValue(QStringLiteral("view/highlightNewItems"), true);
        QTRY_COMPARE(indexFor(created).data(Qt::ForegroundRole).value<QBrush>(),
                     QBrush(::fc::recent::color(::fc::recent::Age::Hour)));
        QFile incoming(dir.filePath(QStringLiteral("incoming.txt")));
        QVERIFY(incoming.open(QIODevice::WriteOnly));
        QVERIFY(incoming.setFileTime(QDateTime::currentDateTimeUtc().addDays(-3), QFileDevice::FileModificationTime));
        incoming.close();
        const QString arrived = dir.filePath(QStringLiteral("sub/incoming.txt"));
        QVERIFY(incoming.rename(arrived));
        panel.refresh();
        QTRY_VERIFY(indexFor(arrived).isValid());
        QVERIFY(!hasForeground(arrived));
    });
}

void PanelWidgetTest::settingsDialogIsNonModalAndEscapeRevertsPreview()
{
    withTemporaryPanelProfile([] {
        auto& settings = fc::Settings::instance();
        const QString key = QStringLiteral("view/iconSizePx");
        const QString syncKey = QStringLiteral("view/synchronizeZoom");
        const QVariantMap original{{key, settings.value(key)}, {syncKey, settings.value(syncKey)}};
        const auto restore = qScopeGuard([&] {
            for (auto it = original.cbegin(); it != original.cend(); ++it)
            {
                if (it.value().isValid())
                    settings.setValue(it.key(), it.value());
                else
                    settings.remove(it.key());
            }
        });
        settings.setValue(syncKey, false);
        fc::MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        fc::MainWindow secondWindow(false, &window);
        secondWindow.show();
        QVERIFY(QTest::qWaitForWindowExposed(&secondWindow));
        const QList<int> originalSizes{32, 64, 40, 72};
        QList<QPointer<QListView>> views;
        for (auto* owner : {&window, &secondWindow})
        {
            const auto start = views.size();
            for (auto* pane : owner->findChildren<fc::PanelTabs*>())
            {
                if (pane->window() != owner || !pane->isVisible())
                    continue;
                auto* panel = pane->currentPanel();
                QVERIFY(panel);
                QVERIFY(views.size() < originalSizes.size());
                panel->restoreViewMode(fc::PanelWidget::IconsMode);
                panel->setIconPixelSize(originalSizes.at(views.size()));
                for (auto* view : panel->findChildren<QListView*>())
                {
                    if (view->model() == panel->model() && view->isVisible())
                    {
                        views.append(QPointer<QListView>(view));
                        break;
                    }
                }
            }
            QCOMPARE(views.size() - start, 2);
        }
        const auto sizesMatch = [&views](const QList<int>& sizes) {
            for (qsizetype i = 0; i < views.size(); ++i)
            {
                if (!views[i] || !views[i]->isVisible() || views[i]->iconSize() != QSize(sizes[i], sizes[i]))
                    return false;
            }
            return true;
        };
        QVERIFY(sizesMatch(originalSizes));
        const QVariant beforePreview = settings.value(key);
        const auto settingsAction = [](fc::MainWindow& owner) -> QAction* {
            for (auto* candidate : owner.findChildren<QAction*>(QString(), Qt::FindDirectChildrenOnly))
            {
                if (candidate->shortcut() == QKeySequence(QStringLiteral("Ctrl+,")))
                    return candidate;
            }
            return nullptr;
        };
        auto* action = settingsAction(window);
        auto* secondAction = settingsAction(secondWindow);
        QVERIFY(action);
        QVERIFY(secondAction && secondAction != action);

        // Unwind a nested exec() if either trigger regresses to a modal dialog.
        QTimer watchdog;
        connect(&watchdog, &QTimer::timeout, &window, [] {
            if (auto* modal = qobject_cast<fc::SettingsDialog*>(QApplication::activeModalWidget()))
                modal->reject();
        });
        watchdog.start(1000);
        action->trigger();
        QPointer<fc::SettingsDialog> dialog = window.findChild<fc::SettingsDialog*>();
        QVERIFY(dialog && dialog->isVisible());
        QCOMPARE(dialog->windowModality(), Qt::NonModal);
        QVERIFY(!dialog->isModal());
        action->trigger();
        QVERIFY(dialog && dialog->isVisible());
        dialog->hide();
        secondAction->trigger();
        watchdog.stop();
        QVERIFY(dialog && dialog->isVisible());
        QVERIFY(!dialog->isModal());
        int dialogCount = 0;
        for (auto* widget : QApplication::topLevelWidgets())
        {
            if (auto* found = qobject_cast<fc::SettingsDialog*>(widget))
            {
                QCOMPARE(found, dialog.data());
                ++dialogCount;
            }
        }
        QCOMPARE(dialogCount, 1);

        QSpinBox* iconSize = nullptr;
        for (auto* spin : dialog->findChildren<QSpinBox*>())
        {
            if (spin->minimum() == 16 && spin->maximum() == 256)
            {
                QVERIFY(!iconSize);
                iconSize = spin;
            }
        }
        QVERIFY(iconSize);
        QVERIFY(sizesMatch(originalSizes));
        iconSize->setValue(96);
        QTRY_COMPARE(settings.value(key).toInt(), 96);
        const QList<int> previewSizes{96, 96, 96, 96};
        QTRY_VERIFY(sizesMatch(previewSizes));
        QVERIFY(dialog);
        QTest::keyClick(dialog.data(), Qt::Key_Escape);
        QTRY_VERIFY(dialog.isNull());
        QTRY_VERIFY(sizesMatch(originalSizes));
        QCOMPARE(settings.value(key), beforePreview);
        QVERIFY(!settings.value(syncKey).toBool());
    });
}

static void checkNameColumnDragResizesNormally()
{
    fc::IconService icons;
    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    QHeaderView* header = table->horizontalHeader();
    QVERIFY(header != nullptr);

    const int nameColumn = 0;
    const int initialName = header->sectionSize(nameColumn);
    QVERIFY(initialName > 200);

    QSignalSpy spy(header, &QHeaderView::sectionResized);

    // Grab the right border of Name (inside its right half, so the header
    // resizes Name) and drag 80 px to the right: Name must grow.
    const int y = header->height() / 2;
    const int borderX = header->sectionViewportPosition(nameColumn) + initialName - 2;
    sendMouseEvent(header->viewport(), QEvent::MouseButtonPress, QPoint(borderX, y), Qt::LeftButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseMove, QPoint(borderX + 80, y), Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseButtonRelease, QPoint(borderX + 80, y), Qt::LeftButton,
                   Qt::NoButton);
    const int grownName = header->sectionSize(nameColumn);
    QStringList spyDump;
    for (const QList<QVariant>& args : spy)
    {
        spyDump.append(QStringLiteral("(%1,%2,%3)")
                           .arg(args.at(0).toInt())
                           .arg(args.at(1).toInt())
                           .arg(args.at(2).toInt()));
    }
    QVERIFY2(grownName > initialName + 40,
             qPrintable(QStringLiteral("expected Name to grow, %1 -> %2; sectionResized: %3")
                            .arg(initialName)
                            .arg(grownName)
                            .arg(spyDump.join(u' '))));

    // Drag the border 80 px to the left: Name must shrink back.
    const int borderX2 = header->sectionViewportPosition(nameColumn) + grownName - 2;
    sendMouseEvent(header->viewport(), QEvent::MouseButtonPress, QPoint(borderX2, y), Qt::LeftButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseMove, QPoint(borderX2 - 80, y), Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseButtonRelease, QPoint(borderX2 - 80, y), Qt::LeftButton,
                   Qt::NoButton);
    const int shrunkName = header->sectionSize(nameColumn);
    QVERIFY2(shrunkName < grownName - 20,
             qPrintable(QStringLiteral("expected Name to shrink, %1 -> %2").arg(grownName).arg(shrunkName)));
}

void PanelWidgetTest::nameColumnDragResizesNormally()
{
    withTemporaryPanelProfile(checkNameColumnDragResizesNormally);
}

static void checkNameColumnDragKeepsPaneFilled()
{
    fc::IconService icons;
    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    QHeaderView* header = table->horizontalHeader();

    const auto visibleTotal = [header] {
        int total = 0;
        for (int logical = 0; logical < header->count(); ++logical)
        {
            if (!header->isSectionHidden(logical))
            {
                total += header->sectionSize(logical);
            }
        }
        return total;
    };

    const int initialTotal = visibleTotal();
    const int y = header->height() / 2;
    const int borderX = header->sectionViewportPosition(0) + header->sectionSize(0) - 2;
    sendMouseEvent(header->viewport(), QEvent::MouseButtonPress, QPoint(borderX, y), Qt::LeftButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseMove, QPoint(borderX + 60, y), Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseMove, QPoint(borderX + 120, y), Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseButtonRelease, QPoint(borderX + 120, y), Qt::LeftButton,
                   Qt::NoButton);

    // The Name/neighbor pair trade keeps the sum constant: no dead space and
    // no scrollbar appears from the drag itself.
    QCOMPARE(visibleTotal(), initialTotal);
}

void PanelWidgetTest::nameColumnDragKeepsPaneFilled()
{
    withTemporaryPanelProfile(checkNameColumnDragKeepsPaneFilled);
}

void PanelWidgetTest::nameColumnDragWhenLastCompensatesLeft()
{
    withTemporaryPanelProfile([] {
        fc::IconService icons;
        fc::PanelWidget panel(&icons);
        panel.resize(900, 500);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        auto* table = panel.findChild<QTableView*>();
        QVERIFY(table);
        auto* header = table->horizontalHeader();
        constexpr int name = fc::FileTableModel::NameColumn;
        header->moveSection(header->visualIndex(name), header->count() - 1);
        QCOMPARE(header->visualIndex(name), header->count() - 1);
        const int left = header->logicalIndexAt(header->sectionViewportPosition(name) - 1);
        QVERIFY(left >= 0 && left != name);
        const int initialName = header->sectionSize(name);
        const int initialLeft = header->sectionSize(left);
        QVERIFY(initialName > 100);
        QVERIFY(initialLeft >= 10);
        const int pairWidth = initialName + initialLeft;
        const int viewportWidth = table->viewport()->width();
        QCOMPARE(header->length(), viewportWidth);

        const auto checkWidths = [&](int expectedName) {
            QCOMPARE(header->sectionSize(name), expectedName);
            QCOMPARE(header->sectionSize(left), pairWidth - expectedName);
            QCOMPARE(header->length(), viewportWidth);
            QCOMPARE(header->sectionViewportPosition(name) + expectedName, viewportWidth);
            QTRY_COMPARE(table->horizontalScrollBar()->maximum(), 0);
            QVERIFY(!table->horizontalScrollBar()->isVisible());
        };
        dragNameBorder(header, -60);
        checkWidths(initialName - 60);
        dragNameBorder(header, 40);
        checkWidths(initialName - 20);

        // Drag beyond each limit. The opposite section must absorb only the available width.
        dragNameBorder(header, -initialName);
        checkWidths(10);
        dragNameBorder(header, pairWidth);
        checkWidths(pairWidth - 10);
    });
}

static void checkNameColumnCanBeMadeVeryNarrow()
{
    fc::IconService icons;
    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    QHeaderView* header = table->horizontalHeader();
    QVERIFY(header != nullptr);

    // There must be no special Name minimum: repeated leftward drags keep
    // shrinking Name well below the old 140 px floor (and below 44 px).
    int previous = header->sectionSize(0);
    QVERIFY(previous > 200);
    for (int step = 0; step < 10 && previous > 60; ++step)
    {
        dragNameBorder(header, -70);
        const int current = header->sectionSize(0);
        QVERIFY2(current < previous,
                 qPrintable(QStringLiteral("expected Name to keep shrinking, %1 -> %2").arg(previous).arg(current)));
        previous = current;
    }
    QVERIFY2(previous < 44,
             qPrintable(QStringLiteral("expected Name below the old limits, got %1").arg(previous)));
}

void PanelWidgetTest::nameColumnCanBeMadeVeryNarrow()
{
    withTemporaryPanelProfile(checkNameColumnCanBeMadeVeryNarrow);
}

static void checkStartupAutoFitsColumnsToContent()
{
    fc::IconService icons;

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const auto makeFile = [&tempDir](const QString& name, qsizetype bytes) {
        QFile file(QDir(tempDir.path()).filePath(name));
        return file.open(QIODevice::WriteOnly) && file.write(QByteArray(bytes, 'x')) == bytes;
    };
    QVERIFY(makeFile(QStringLiteral("a.txt"), 5));
    QVERIFY(makeFile(QStringLiteral("a-very-long-file-name-for-autofit.txt"), 2048));

    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    QHeaderView* header = table->horizontalHeader();
    QVERIFY(header != nullptr);
    QCOMPARE(header->count(), fc::FileTableModel::ColumnCount);
    int visibleColumns = 0;
    for (int logical = 0; logical < header->count(); ++logical)
    {
        visibleColumns += header->isSectionHidden(logical) ? 0 : 1;
    }
    QCOMPARE(visibleColumns, 4); // Default (TC) profile: Name/Size/Date/Attr only

    panel.navigateTo(tempDir.path());
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 3, 5000); // ".." + 2 files

    const auto contentMaxAdvance = [&panel, table](int logical) {
        const QFontMetrics metrics(table->font());
        int widest = 0;
        for (int row = 0; row < panel.model()->rowCount(); ++row)
        {
            widest = std::max(widest,
                              metrics.horizontalAdvance(
                                  panel.model()->index(row, logical).data().toString()));
        }
        return widest;
    };
    const QFontMetrics headerMetrics(header->font());

    // The first load auto-fits the columns: the visible total fills the
    // viewport exactly (Name absorbs the leftover, as usual).
    const auto fillsViewport = [header, table] {
        int total = 0;
        for (int logical = 0; logical < header->count(); ++logical)
        {
            if (!header->isSectionHidden(logical))
            {
                total += header->sectionSize(logical);
            }
        }
        return total == table->viewport()->width();
    };
    QTRY_VERIFY_WITH_TIMEOUT(fillsViewport(), 5000);

    // Fixed columns match their content (plus the 8px-per-side cell inset),
    // not the inherited default pixel widths.
    const int modifiedExpected = contentMaxAdvance(fc::FileTableModel::ModifiedColumn) + 16;
    QVERIFY2(qAbs(header->sectionSize(fc::FileTableModel::ModifiedColumn) - modifiedExpected) <= 32,
             qPrintable(QStringLiteral("Modified: got %1, content needs ~%2")
                            .arg(header->sectionSize(fc::FileTableModel::ModifiedColumn))
                            .arg(modifiedExpected)));
    const int attributesExpected =
        std::max(contentMaxAdvance(fc::FileTableModel::AttributesColumn),
                 headerMetrics.horizontalAdvance(QStringLiteral("Attr")))
        + 16;
    QVERIFY2(qAbs(header->sectionSize(fc::FileTableModel::AttributesColumn) - attributesExpected) <= 32,
             qPrintable(QStringLiteral("Attributes: got %1, content needs ~%2")
                            .arg(header->sectionSize(fc::FileTableModel::AttributesColumn))
                            .arg(attributesExpected)));

    // Name is at least wide enough for the longest file name (plus icon).
    QVERIFY(header->sectionSize(fc::FileTableModel::NameColumn)
            >= contentMaxAdvance(fc::FileTableModel::NameColumn) + 20);
}

void PanelWidgetTest::startupAutoFitsColumnsToContent()
{
    withTemporaryPanelProfile(checkStartupAutoFitsColumnsToContent);
}

static void checkStartupAutoFitShrinksNameBeforeOthers()
{
    fc::IconService icons;

    // Short path on purpose: the breadcrumb bar sets the panel's minimum
    // width, and a deep %TEMP% path would keep the panel wide.
    QDir root(QStringLiteral("C:/fcwtest-af"));
    root.removeRecursively();
    QVERIFY(root.mkpath(QStringLiteral(".")));
    const auto makeFile = [&root](const QString& name, qsizetype bytes) {
        QFile file(root.filePath(name));
        return file.open(QIODevice::WriteOnly) && file.write(QByteArray(bytes, 'x')) == bytes;
    };
    QVERIFY(makeFile(QStringLiteral("a.txt"), 5));
    QVERIFY(makeFile(QStringLiteral("a-very-long-file-name-for-autofit-") + QString(120, u'x') + QStringLiteral(".txt"),
                     2048));

    // Narrow pane: the long name cannot fit alongside the other columns.
    // The fixed columns must keep their content widths and Name (the
    // AutoFill column, middle-elided) absorbs the excess instead.
    fc::PanelWidget panel(&icons);
    panel.resize(500, 400);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    QHeaderView* header = table->horizontalHeader();
    QVERIFY(header != nullptr);

    panel.navigateTo(root.path());
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 3, 5000); // ".." + 2 files
    QTest::qWait(400); // let the deferred/forced auto-fit passes run

    const auto contentMaxAdvance = [&panel, table](int logical) {
        const QFontMetrics cellMetrics(table->font());
        int widest = 0;
        for (int row = 0; row < panel.model()->rowCount(); ++row)
        {
            widest = std::max(widest, cellMetrics.horizontalAdvance(
                                          panel.model()->index(row, logical).data().toString()));
        }
        return widest;
    };

    const int modifiedExpected = contentMaxAdvance(fc::FileTableModel::ModifiedColumn) + 20;
    QVERIFY2(qAbs(header->sectionSize(fc::FileTableModel::ModifiedColumn) - modifiedExpected) <= 32,
             qPrintable(QStringLiteral("Modified: got %1, content needs ~%2")
                            .arg(header->sectionSize(fc::FileTableModel::ModifiedColumn))
                            .arg(modifiedExpected)));
    QVERIFY2(header->sectionSize(fc::FileTableModel::NameColumn)
                 < contentMaxAdvance(fc::FileTableModel::NameColumn),
             qPrintable(QStringLiteral("expected Name to absorb the overflow, got %1 for content %2")
                            .arg(header->sectionSize(fc::FileTableModel::NameColumn))
                            .arg(contentMaxAdvance(fc::FileTableModel::NameColumn))));
    root.removeRecursively();
}

void PanelWidgetTest::startupAutoFitShrinksNameBeforeOthers()
{
    withTemporaryPanelProfile(checkStartupAutoFitShrinksNameBeforeOthers);
}

void PanelWidgetTest::selectedSizeShownInStatus()
{
    fc::IconService icons;
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const auto makeFile = [&tempDir](const QString& name, qsizetype bytes) {
        QFile file(QDir(tempDir.path()).filePath(name));
        return file.open(QIODevice::WriteOnly) && file.write(QByteArray(bytes, 'x')) == bytes;
    };
    QVERIFY(makeFile(QStringLiteral("a.txt"), 5));
    QVERIFY(makeFile(QStringLiteral("b.bin"), 2048));

    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    panel.navigateTo(tempDir.path());
    // ".." up row + a.txt + b.bin
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 3, 5000);

    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    const QModelIndex first = panel.model()->index(1, fc::FileTableModel::NameColumn);
    table->selectionModel()->select(first, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);

    // Status format: selected / total size (5 B / 2053 B -> 2.0 KB), then
    // selected/total files and folders with proper plural forms.
    const auto statusShowsSize = [&panel] {
        for (const QLabel* label : panel.findChildren<QLabel*>())
        {
            if (label->text()
                == QStringLiteral("5 B / 2.0 KB selected · 1 / 2 files · 0 / 0 folders"))
            {
                return true;
            }
        }
        return false;
    };
    QTRY_VERIFY_WITH_TIMEOUT(statusShowsSize(), 5000);
}

void PanelWidgetTest::iconPixelSizeAppliesToListView()
{
    withTemporaryPanelProfile([] {
        fc::IconService icons;
        fc::PanelWidget panel(&icons);
        panel.resize(900, 500);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));

        QComboBox* modeCombo = nullptr;
        for (QComboBox* combo : panel.findChildren<QComboBox*>())
        {
            if (combo->count() == 10)
            {
                modeCombo = combo;
                break;
            }
        }
        QVERIFY(modeCombo != nullptr);
        const int iconsIndex = modeCombo->findData(fc::PanelWidget::IconsMode);
        QVERIFY(iconsIndex >= 0);
        modeCombo->setCurrentIndex(iconsIndex);

        panel.setIconPixelSize(128);
        QCOMPARE(panel.iconPixelSize(), 128);

        QListView* listView = nullptr;
        for (QListView* candidate : panel.findChildren<QListView*>())
        {
            if (candidate->model() == panel.model())
            {
                listView = candidate;
                break;
            }
        }
        QVERIFY(listView != nullptr);
        QCOMPARE(listView->iconSize(), QSize(128, 128));
        QCOMPARE(listView->gridSize(), QSize(200, 166));
    });
}

void PanelWidgetTest::treeListModelExpandsLazily()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    QVERIFY(QDir(tempDir.path()).mkpath(QStringLiteral("sub")));
    {
        QFile inner(QDir(tempDir.path()).filePath(QStringLiteral("sub/inner.txt")));
        QVERIFY(inner.open(QIODevice::WriteOnly));
        QVERIFY(inner.write("data") == 4);
    }

    fc::DirectoryTreeListModel model;
    model.setRoot(tempDir.path(),
                  {{QStringLiteral("sub"), true}, {QStringLiteral("a.txt"), false}});
    QCOMPARE(model.rowCount(), 2);

    const QModelIndex subIndex = model.index(0, 0);
    QVERIFY(model.isDirectoryIndex(subIndex));
    QVERIFY(model.canFetchMore(subIndex));
    model.fetchMore(subIndex);
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(subIndex), 1, 5000);

    const QModelIndex child = model.index(0, 0, subIndex);
    QVERIFY(child.isValid());
    QCOMPARE(model.data(child, Qt::DisplayRole).toString(), QStringLiteral("inner.txt"));
    QVERIFY(!model.isDirectoryIndex(child));
    QVERIFY(model.pathForIndex(child).endsWith(QStringLiteral("sub/inner.txt")));
}

void PanelWidgetTest::previewPaneShowsTextContent()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString filePath = QDir(tempDir.path()).filePath(QStringLiteral("note.txt"));
    {
        QFile file(filePath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("hello preview world") == 19);
    }

    fc::PreviewPane pane;
    pane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&pane));
    pane.setFilePath(filePath);

    auto* browser = pane.findChild<QTextBrowser*>();
    QVERIFY(browser != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(browser->toPlainText().contains(QStringLiteral("hello preview")), 5000);
}

void PanelWidgetTest::iconsAvailableForDllAndShortcut()
{
    fc::IconService service;
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const auto makeEmpty = [&tempDir](const QString& name) {
        QFile file(QDir(tempDir.path()).filePath(name));
        return file.open(QIODevice::WriteOnly);
    };
    QVERIFY(makeEmpty(QStringLiteral("library.dll")));
    QVERIFY(makeEmpty(QStringLiteral("broken.lnk")));

    // Master-size cache: first call schedules the load, a later call returns
    // the downscaled pixmap at exactly the requested size.
    const auto iconBecomesAvailable = [&service, &tempDir](const QString& name, int size) {
        return !service.iconFor(tempDir.path(), name, false, size, 1.0).isNull();
    };
    QTRY_VERIFY_WITH_TIMEOUT(iconBecomesAvailable(QStringLiteral("library.dll"), 48), 5000);
    QCOMPARE(service.iconFor(tempDir.path(), QStringLiteral("library.dll"), false, 48, 1.0).width(), 48);
    QTRY_VERIFY_WITH_TIMEOUT(iconBecomesAvailable(QStringLiteral("broken.lnk"), 48), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(iconBecomesAvailable(QStringLiteral("library.dll"), 256), 5000);
    QCOMPARE(service.iconFor(tempDir.path(), QStringLiteral("library.dll"), false, 256, 1.0).width(), 256);

    // Thumbnails fall back to the file icon when the shell has no preview.
    const auto thumbnailBecomesAvailable = [&service, &tempDir] {
        return !service.thumbnailFor(tempDir.path(), QStringLiteral("library.dll"), 128, 1.0).isNull();
    };
    QTRY_VERIFY_WITH_TIMEOUT(thumbnailBecomesAvailable(), 5000);
}

void PanelWidgetTest::wheelScrollsByRowsInIconMode()
{
    withTemporaryPanelProfile([] {
        fc::IconService icons;
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        for (int i = 0; i < 200; ++i)
        {
            QFile file(QDir(tempDir.path()).filePath(QStringLiteral("file%1.txt").arg(i, 3, 10, u'0')));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("x");
        }

        fc::PanelWidget panel(&icons);
        panel.resize(900, 500);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));

        QComboBox* modeCombo = nullptr;
        for (QComboBox* combo : panel.findChildren<QComboBox*>())
        {
            if (combo->count() == 10)
            {
                modeCombo = combo;
                break;
            }
        }
        QVERIFY(modeCombo != nullptr);
        modeCombo->setCurrentIndex(modeCombo->findData(fc::PanelWidget::IconsMode));

        panel.navigateTo(tempDir.path());
        QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 201, 5000); // ".." + 200 files

        QListView* listView = nullptr;
        for (QListView* candidate : panel.findChildren<QListView*>())
        {
            if (candidate->model() == panel.model())
            {
                listView = candidate;
                break;
            }
        }
        QVERIFY(listView != nullptr);
        QScrollBar* bar = listView->verticalScrollBar();
        QVERIFY(bar != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(bar->maximum() > 0, 5000);
        bar->setValue(bar->maximum());
        const int before = bar->value();
        const int cellHeight = listView->gridSize().height();
        QVERIFY(cellHeight > 0);

        const QPoint pos = listView->viewport()->rect().center();
        QWheelEvent wheel(QPointF(pos), listView->viewport()->mapToGlobal(pos), QPoint(), QPoint(0, 120),
                          Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(listView->viewport(), &wheel);

        // One notch must jump by whole rows (at least two cells), not pixels.
        QVERIFY2(before - bar->value() >= 2 * cellHeight,
                 qPrintable(QStringLiteral("wheel moved %1 px, cell height %2").arg(before - bar->value()).arg(cellHeight)));
    });
}

void PanelWidgetTest::fontZoomScalesPanelFont()
{
    fc::IconService icons;
    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    const qreal baseSize = table->font().pointSizeF();

    panel.setFontZoomPercent(150);
    QCOMPARE(panel.fontZoomPercent(), 150);
    QVERIFY(table->font().pointSizeF() > baseSize * 1.4);
    QVERIFY(table->verticalHeader()->defaultSectionSize() > 30);

    panel.setFontZoomPercent(100);
    QVERIFY(table->font().pointSizeF() < baseSize * 1.1);
}

static void checkPanelSizesStableOnNavigate()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString longName =
        QStringLiteral("a very long file name used to exercise column fitting in a narrow pane.txt");
    const QString dirA = temp.path() + QStringLiteral("/alpha");
    const QString dirB = temp.path() + QStringLiteral("/beta");
    QVERIFY(QDir().mkpath(dirA));
    QVERIFY(QDir().mkpath(dirB));
    {
        QFile file(dirA + u'/' + longName);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("payload") == 7);
    }
    {
        QFile file(dirB + QStringLiteral("/small.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("x") == 1);
    }
    const QString zipPath = temp.path() + QStringLiteral("/bundle.zip");
    QVERIFY(fc::ArchiveProvider::createArchive(zipPath, {dirA}).has_value());

    fc::IconService icons;
    QSplitter splitter(Qt::Horizontal);
    auto* left = new fc::PanelWidget(&icons, &splitter);
    auto* right = new fc::PanelWidget(&icons, &splitter);
    splitter.addWidget(left);
    splitter.addWidget(right);
    splitter.resize(900, 500);
    splitter.show();
    QVERIFY(QTest::qWaitForWindowExposed(&splitter));

    left->navigateTo(dirB);
    right->navigateTo(dirB);
    QVERIFY(QTest::qWaitFor([&left] { return left->model()->rowCount() > 0; }, 5000));
    QTest::qWait(600); // let column auto-fit timers settle

    const QList<int> before = splitter.sizes();
    QVERIFY(before.size() == 2 && before.at(0) > 0 && before.at(1) > 0);

    // Navigating into a folder with very long names must not resize panes.
    left->navigateTo(dirA);
    QVERIFY(QTest::qWaitFor([&left, &longName] {
        for (int row = 0; row < left->model()->rowCount(); ++row)
        {
            if (left->model()->nameView(left->model()->index(row, 0)).toString().contains(longName.left(4)))
            {
                return true;
            }
        }
        return false;
    }, 5000));
    QTest::qWait(600);
    QCOMPARE(splitter.sizes(), before);

    // Nor must entering an archive.
    left->navigateTo(QStringLiteral("archive://") + zipPath);
    QVERIFY(QTest::qWaitFor([&left] { return left->model()->rowCount() > 0; }, 5000));
    QTest::qWait(600);
    QCOMPARE(splitter.sizes(), before);
    QVERIFY(left->isArchivePath());
}

void PanelWidgetTest::panelSizesStableOnNavigate()
{
    withTemporaryPanelProfile(checkPanelSizesStableOnNavigate);
}

void PanelWidgetTest::sideButtonsNavigateHistory()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dirA = temp.path() + QStringLiteral("/alpha");
    const QString dirB = temp.path() + QStringLiteral("/beta");
    QVERIFY(QDir().mkpath(dirA));
    QVERIFY(QDir().mkpath(dirB));
    {
        QFile file(dirA + QStringLiteral("/a.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("a") == 1);
    }
    {
        QFile file(dirB + QStringLiteral("/b.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("b") == 1);
    }

    fc::IconService icons;
    fc::PanelWidget panel(&icons);
    panel.resize(800, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    auto* viewport = panel.findChild<QTableView*>()->viewport();
    QVERIFY(viewport != nullptr);

    panel.navigateTo(dirA);
    QVERIFY(QTest::qWaitFor([&panel] { return panel.model()->rowCount() > 0; }, 5000));
    panel.navigateTo(dirB);
    QVERIFY(QTest::qWaitFor([&panel, &dirB] { return panel.currentPath() == QDir::cleanPath(dirB); }, 5000));

    sendMouseEvent(viewport, QEvent::MouseButtonPress, QPoint(10, 10), Qt::XButton1, Qt::XButton1);
    QCOMPARE(panel.currentPath(), QDir::cleanPath(dirA));

    sendMouseEvent(viewport, QEvent::MouseButtonPress, QPoint(10, 10), Qt::XButton2, Qt::XButton2);
    QCOMPARE(panel.currentPath(), QDir::cleanPath(dirB));
}

void PanelWidgetTest::hiddenPanelStopsDirectoryPollTimer()
{
    withTemporaryPanelProfile([] {
        fc::IconService icons;
        fc::PanelWidget panel(&icons);
        auto* timer = panel.findChild<QTimer*>(QStringLiteral("panelDirectoryPollTimer"));
        QVERIFY(timer != nullptr);
        QCOMPARE(timer->interval(), 1000);

        // A panel that was never shown (inactive tab) must not poll.
        QVERIFY(!timer->isActive());

        panel.resize(800, 500);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        QVERIFY(timer->isActive());

        panel.hide();
        QVERIFY(!timer->isActive());

        // Showing the tab again resumes polling.
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        QVERIFY(timer->isActive());
    });
}

void PanelWidgetTest::failedNavigationRollsBack()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dirA = temp.path() + QStringLiteral("/alpha");
    const QString dirB = temp.path() + QStringLiteral("/beta");
    QVERIFY(QDir().mkpath(dirA));
    QVERIFY(QDir().mkpath(dirB));
    {
        QFile file(dirA + QStringLiteral("/a.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("a") == 1);
    }

    fc::IconService icons;
    fc::PanelWidget panel(&icons);
    panel.resize(800, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    panel.navigateTo(dirA);
    QVERIFY(QTest::qWaitFor([&panel] { return panel.model()->rowCount() > 0; }, 5000));
    QCOMPARE(panel.currentPath(), QDir::cleanPath(dirA));

    // Navigating to a missing folder must roll back: path, history and the
    // still-displayed listing of the last good directory stay consistent.
    panel.navigateTo(temp.path() + QStringLiteral("/missing-folder"));
    QVERIFY(QTest::qWaitFor([&panel, &dirA] { return panel.currentPath() == QDir::cleanPath(dirA); }, 5000));
    QCOMPARE(panel.model()->rowCount(), 2); // ".." + a.txt

    // History was restored too: Back is a no-op now.
    panel.goBack();
    QCOMPARE(panel.currentPath(), QDir::cleanPath(dirA));

    // A subsequent good navigation still works.
    panel.navigateTo(dirB);
    QVERIFY(QTest::qWaitFor([&panel, &dirB] { return panel.currentPath() == QDir::cleanPath(dirB); }, 5000));
}

void PanelWidgetTest::hexEditorFontChangeUpdatesPageStepAndPreservesSelection()
{
    withTemporaryPanelProfile([] {
        fc::HexEditorView editor;
        editor.resize(640, 420);
        editor.setReadOnly(false);
        const QByteArray prefix(2048, 'a');
        const QByteArray needle("selected");
        const QByteArray suffix(4096, 'b');
        editor.setData(prefix + needle + suffix);
        editor.show();
        QVERIFY(QTest::qWaitForWindowExposed(&editor));
        editor.findNext(needle);
        auto* scroll = editor.verticalScrollBar();
        QVERIFY(scroll->maximum() > 0);
        const int originalPage = scroll->pageStep();
        QVERIFY(originalPage > 1);
        const QFont original = editor.font();
        QFont larger = original;
        larger.setPixelSize(editor.fontMetrics().height() * 2);
        editor.setFont(larger);
        QTRY_VERIFY(scroll->pageStep() > 0 && scroll->pageStep() < originalPage);
        editor.setFont(original);
        QTRY_COMPARE(scroll->pageStep(), originalPage);

        // Delete must consume the entire match, even after both font changes.
        QTest::keyClick(&editor, Qt::Key_Delete);
        QCOMPARE(editor.data(), prefix + suffix);
    });
}

void PanelWidgetTest::hexEditorRejectsOversizedFile()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString bigPath = temp.path() + QStringLiteral("/big.bin");
    {
        QFile big(bigPath);
        QVERIFY(big.open(QIODevice::WriteOnly));
        QVERIFY(big.resize(512ll * 1024 * 1024 + 1)); // sparse on NTFS
    }

    fc::HexEditorView editor;
    editor.loadFile(bigPath);
    QVERIFY(editor.data().isEmpty());
    QVERIFY2(editor.lastError().contains(QStringLiteral("too large")), qPrintable(editor.lastError()));

    const QString smallPath = temp.path() + QStringLiteral("/small.bin");
    {
        QFile small(smallPath);
        QVERIFY(small.open(QIODevice::WriteOnly));
        QVERIFY(small.write("AB") == 2);
    }
    editor.loadFile(smallPath);
    QCOMPARE(editor.data(), QByteArray("AB"));
    QVERIFY(editor.lastError().isEmpty());
}

void PanelWidgetTest::tabPinAndLock()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dirA = temp.path() + QStringLiteral("/alpha");
    const QString dirB = temp.path() + QStringLiteral("/beta");
    QVERIFY(QDir().mkpath(dirA));
    QVERIFY(QDir().mkpath(dirB));

    fc::IconService icons;
    fc::PanelTabs tabs(&icons);
    tabs.resize(800, 500);
    tabs.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tabs));

    tabs.addTab(dirA);
    tabs.addTab(dirB);
    QVERIFY(QTest::qWaitFor([&tabs, &dirB] {
        return tabs.currentPanel() != nullptr && tabs.currentPanel()->currentPath() == QDir::cleanPath(dirB);
    }, 5000));
    const int count = tabs.tabCount();
    QVERIFY(count >= 2);
    const int pinnedIndex = tabs.currentIndex();

    // Pinned tabs refuse to close.
    tabs.setTabPinned(pinnedIndex, true);
    QVERIFY(tabs.isTabPinned(pinnedIndex));
    tabs.closeTab(pinnedIndex);
    QCOMPARE(tabs.tabCount(), count);

    // Locked tabs refuse navigation (via PanelTabs and directly), then
    // navigate normally again after unlocking.
    tabs.setTabLocked(pinnedIndex, true);
    QVERIFY(tabs.isTabLocked(pinnedIndex));
    tabs.navigateTo(dirA);
    QCOMPARE(tabs.currentPanel()->currentPath(), QDir::cleanPath(dirB));
    tabs.setTabLocked(pinnedIndex, false);
    tabs.navigateTo(dirA);
    QVERIFY(QTest::qWaitFor([&tabs, &dirA] {
        return tabs.currentPanel() != nullptr && tabs.currentPanel()->currentPath() == QDir::cleanPath(dirA);
    }, 5000));
    QVERIFY(tabs.isTabPinned(pinnedIndex));

    // Tab color round-trips through the setter and resets with invalid.
    tabs.setTabColor(pinnedIndex, QColor(QStringLiteral("#c0392b")));
    QCOMPARE(tabs.tabColor(pinnedIndex).name(), QStringLiteral("#c0392b"));
    tabs.setTabColor(pinnedIndex, QColor());
    QVERIFY(!tabs.tabColor(pinnedIndex).isValid());

    // Named groups: assignment overrides the direct color effectively.
    fc::Settings::instance().initialize();
    const QString groupName =
        QStringLiteral("Group") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    const fc::TabGroupDef created = fc::PanelTabs::addTabGroup(groupName, QColor(QStringLiteral("#2471a3")));
    QCOMPARE(created.name, groupName);
    tabs.setTabGroup(pinnedIndex, groupName);
    QCOMPARE(tabs.tabGroup(pinnedIndex), groupName);
    QCOMPARE(tabs.effectiveTabColor(pinnedIndex).name(), QStringLiteral("#2471a3"));
    tabs.setTabGroup(pinnedIndex, QString());
    QVERIFY(tabs.tabGroup(pinnedIndex).isEmpty());
}

void PanelWidgetTest::tabSessionStatesRoundtrip()
{
    withTemporaryPanelProfile([] {
        // Group persistence goes through Settings (see tabPinAndLock).
        fc::Settings::instance().initialize();
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString dirA = temp.path() + QStringLiteral("/alpha");
        const QString dirB = temp.path() + QStringLiteral("/beta");
        QVERIFY(QDir().mkpath(dirA));
        QVERIFY(QDir().mkpath(dirB));
        const QStringList expectedPaths{QDir::cleanPath(dirA), QDir::cleanPath(dirB)};

        fc::IconService icons;
        fc::PanelTabs tabs(&icons);
        tabs.resize(800, 500);
        tabs.show();
        QVERIFY(QTest::qWaitForWindowExposed(&tabs));

        tabs.addTab(dirA);
        tabs.addTab(dirB);
        QVERIFY(QTest::qWaitFor([&tabs, &expectedPaths] { return tabs.tabPaths() == expectedPaths; }, 5000));
        QCOMPARE(tabs.tabCount(), 2);

        // Per-tab view modes: tab A Details (explicit 0), tab B Icons.
        tabs.panels().at(0)->restoreViewMode(fc::PanelWidget::DetailsMode);
        tabs.panels().at(1)->restoreViewMode(fc::PanelWidget::IconsMode);

        // Pin tab A; lock, color and group tab B.
        const QString groupName =
            QStringLiteral("Group") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
        const fc::TabGroupDef created = fc::PanelTabs::addTabGroup(groupName, QColor(QStringLiteral("#2471a3")));
        QCOMPARE(created.name, groupName);
        tabs.setTabPinned(0, true);
        tabs.setTabLocked(1, true);
        tabs.setTabColor(1, QColor(QStringLiteral("#c0392b")));
        tabs.setTabGroup(1, groupName);

        const QList<fc::TabSessionState> states = tabs.tabSessionStates();
        QCOMPARE(states.size(), 2);
        QCOMPARE(states.at(0).path, expectedPaths.at(0));
        QVERIFY(states.at(0).pinned);
        QVERIFY(!states.at(0).locked);
        QVERIFY(states.at(0).color.isEmpty());
        QVERIFY(states.at(0).group.isEmpty());
        QCOMPARE(states.at(1).path, expectedPaths.at(1));
        QVERIFY(!states.at(1).pinned);
        QVERIFY(states.at(1).locked);
        QCOMPARE(states.at(1).color, QStringLiteral("#c0392b"));
        QCOMPARE(states.at(1).group, groupName);
        QCOMPARE(states.at(0).viewMode, static_cast<int>(fc::PanelWidget::DetailsMode));
        QCOMPARE(states.at(1).viewMode, static_cast<int>(fc::PanelWidget::IconsMode));

        const QString serialized = fc::PanelTabs::serializeTabStates(states);
        // Explicit Details (0) must be written, not omitted like the bools:
        // absent (-1, legacy) and explicit 0 are different states.
        QVERIFY(serialized.contains(QStringLiteral("\"viewMode\":0")));
        QVERIFY(!serialized.isEmpty());
        const QList<fc::TabSessionState> deserialized = fc::PanelTabs::deserializeTabStates(serialized);
        QCOMPARE(deserialized.size(), 2);
        QVERIFY(deserialized.at(0).pinned);
        QVERIFY(deserialized.at(1).locked);
        QCOMPARE(deserialized.at(1).color, QStringLiteral("#c0392b"));
        QCOMPARE(deserialized.at(1).group, groupName);
        QCOMPARE(deserialized.at(0).viewMode, static_cast<int>(fc::PanelWidget::DetailsMode));
        QCOMPARE(deserialized.at(1).viewMode, static_cast<int>(fc::PanelWidget::IconsMode));
        // Legacy states without the key stay absent (-1), never forced to Details.
        const QList<fc::TabSessionState> legacy =
            fc::PanelTabs::deserializeTabStates(QStringLiteral("[{\"path\":\"C:/x\",\"pinned\":true}]"));
        QCOMPARE(legacy.size(), 1);
        QCOMPARE(legacy.at(0).viewMode, -1);
        const QList<fc::TabSessionState> clamped =
            fc::PanelTabs::deserializeTabStates(QStringLiteral("[{\"path\":\"C:/x\",\"viewMode\":99}]"));
        QCOMPARE(clamped.at(0).viewMode, static_cast<int>(fc::PanelWidget::BranchMode));

        // A fresh PanelTabs restored with the same paths takes the state by
        // index without navigating (the locked tab stays put).
        fc::PanelTabs restoredTabs(&icons);
        restoredTabs.resize(800, 500);
        restoredTabs.show();
        QVERIFY(QTest::qWaitForWindowExposed(&restoredTabs));
        restoredTabs.restoreTabs(expectedPaths, 1);
        QVERIFY(QTest::qWaitFor([&restoredTabs, &expectedPaths] {
            return restoredTabs.tabPaths() == expectedPaths;
        }, 5000));
        restoredTabs.applyTabSessionStates(deserialized);

        QVERIFY(restoredTabs.isTabPinned(0));
        QVERIFY(!restoredTabs.isTabPinned(1));
        QVERIFY(!restoredTabs.isTabLocked(0));
        QVERIFY(restoredTabs.isTabLocked(1));
        QVERIFY(!restoredTabs.tabColor(0).isValid());
        QCOMPARE(restoredTabs.tabColor(1).name(), QStringLiteral("#c0392b"));
        QVERIFY(restoredTabs.tabGroup(0).isEmpty());
        QCOMPARE(restoredTabs.tabGroup(1), groupName);
        QCOMPARE(restoredTabs.tabPaths(), expectedPaths);
        QCOMPARE(restoredTabs.panels().at(0)->currentViewMode(),
                 static_cast<int>(fc::PanelWidget::DetailsMode));
        QCOMPARE(restoredTabs.panels().at(1)->currentViewMode(),
                 static_cast<int>(fc::PanelWidget::IconsMode));
    });
}

void PanelWidgetTest::minimizeToTrayHidesInsteadOfClosing()
{
    fc::MainWindow window;
    QSignalSpy closedSpy(&window, &fc::MainWindow::primaryWindowClosed);
    QVERIFY(closedSpy.isValid());
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    // Settings stores values only after initialize() (done by main()).
    fc::Settings::instance().initialize();
    fc::Settings::instance().setValue(QStringLiteral("behavior/minimizeToTray"), true);
    window.close();
    QCOMPARE(closedSpy.count(), 0);
    QVERIFY(window.isHidden());

    fc::Settings::instance().setValue(QStringLiteral("behavior/minimizeToTray"), false);
    window.show();
    window.close();
    QCOMPARE(closedSpy.count(), 1);
}

void PanelWidgetTest::fileTagsRoundtrip()
{
    fc::Settings::instance().initialize();
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString pathA = temp.path() + QStringLiteral("/tagged-a.txt");
    const QString pathB = temp.path() + QStringLiteral("/tagged-b.txt");
    fc::FileTags::setTagsForPath(pathA, {});
    fc::FileTags::setTagsForPath(pathB, {});

    const QList<fc::TagDefinition> definitions = fc::FileTags::definitions();
    QVERIFY(!definitions.isEmpty());
    QVERIFY(std::any_of(definitions.cbegin(), definitions.cend(),
                        [](const fc::TagDefinition& def) { return def.name == QStringLiteral("Important"); }));

    // Toggle on for a mixed selection adds everywhere; toggling again
    // (all present) removes everywhere.
    fc::FileTags::toggleTag({pathA, pathB}, QStringLiteral("Important"));
    QVERIFY(fc::FileTags::hasTag({pathA, pathB}, QStringLiteral("Important")));
    QCOMPARE(fc::FileTags::tagsForPath(pathA), QStringList{QStringLiteral("Important")});
    QVERIFY(fc::FileTags::colorForTag(QStringLiteral("Important")).isValid());
    fc::FileTags::toggleTag({pathA, pathB}, QStringLiteral("Important"));
    QVERIFY(!fc::FileTags::hasTag({pathA, pathB}, QStringLiteral("Important")));
    QVERIFY(fc::FileTags::tagsForPath(pathA).isEmpty());

    // Case-insensitive path keys and definition de-duplication.
    fc::FileTags::setTagsForPath(pathA.toUpper(), {QStringLiteral("Work")});
    QCOMPARE(fc::FileTags::tagsForPath(pathA), QStringList{QStringLiteral("Work")});
    const int definitionCount = fc::FileTags::definitions().size();
    const QString uniqueTag = QStringLiteral("ZebraTag") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    const fc::TagDefinition created =
        fc::FileTags::addDefinition(uniqueTag, QColor(QStringLiteral("#123456")));
    QCOMPARE(created.name, uniqueTag);
    QCOMPARE(fc::FileTags::addDefinition(uniqueTag.toLower(), QColor(QStringLiteral("#654321"))).color.name(),
             QStringLiteral("#123456"));
    QCOMPARE(fc::FileTags::definitions().size(), definitionCount + 1);

    fc::FileTags::setTagsForPath(pathA, {});
}

void PanelWidgetTest::highlightNewItemsColorsRecentEntries()
{
    // Deliberately disagree on creation and modification time.
    constexpr std::int64_t nowTicks = 133485408000000000LL; // 2024-01-01 00:00 UTC
    const auto ticksAgo = [](qint64 seconds) {
        return nowTicks - seconds * 10000000LL;
    };
    struct ItemSpec
    {
        const char* name;
        bool isDirectory;
        std::int64_t creation;
        std::int64_t modified;
    };
    const QList<ItemSpec> specs = {
        {"fresh-dir", true, ticksAgo(48 * 3600), ticksAgo(30 * 60)},
        {"recent2h.txt", false, ticksAgo(60), ticksAgo(2 * 3600)},
        {"old-file.txt", false, ticksAgo(60), ticksAgo(48 * 3600)},
        {"no-time.txt", false, ticksAgo(60), 0},
        {"future.txt", false, ticksAgo(60), ticksAgo(-3600)},
    };
    std::vector<fc::Entry> entries;
    std::vector<char16_t> arena;
    for (const ItemSpec& spec : specs)
    {
        fc::Entry entry;
        entry.kind = spec.isDirectory ? fc::EntryKind::Directory : fc::EntryKind::File;
        entry.times.creation = spec.creation;
        entry.times.modified = spec.modified;
        const QString name = QString::fromLatin1(spec.name);
        entry.nameOffset = static_cast<std::uint32_t>(arena.size());
        entry.nameLength = static_cast<std::uint16_t>(name.size());
        for (int i = 0; i < name.size(); ++i)
        {
            arena.push_back(name.at(i).unicode());
        }
        entries.push_back(entry);
    }
    auto snapshot = std::make_shared<const fc::DirectorySnapshot>(std::move(entries), std::move(arena));

    fc::FileTableModel model;
    model.setDirectory(QDir::tempPath());
    model.setSnapshot(snapshot);

    const auto rowOf = [&model](const QString& name) {
        for (int row = 0; row < model.rowCount(); ++row)
        {
            if (model.data(model.index(row, fc::FileTableModel::NameColumn), Qt::DisplayRole).toString() == name)
            {
                return row;
            }
        }
        return -1;
    };
    const auto foregroundOf = [&model, &rowOf](const QString& name) {
        const int row = rowOf(name);
        if (row < 0)
        {
            return QColor();
        }
        const QVariant foreground =
            model.data(model.index(row, fc::FileTableModel::NameColumn), Qt::ForegroundRole);
        // QBrush().color() is valid black even for a NoBrush brush, so
        // validity must be judged on the QVariant/brush style, not the color.
        return foreground.isValid() && foreground.value<QBrush>().style() != Qt::NoBrush
            ? foreground.value<QBrush>().color()
            : QColor();
    };

    for (const ItemSpec& spec : specs)
    {
        QVERIFY(rowOf(QString::fromLatin1(spec.name)) >= 0);
    }
    const QColor hour = ::fc::recent::color(::fc::recent::Age::Hour);
    const QColor day = ::fc::recent::color(::fc::recent::Age::Day);
    const QString folder = QStringLiteral("fresh-dir");
    const QColor normalFolder = foregroundOf(folder);

    model.setHighlightNewItems(true, 24);
    model.refreshRecentHighlights(nowTicks);
    QCOMPARE(foregroundOf(folder), hour);
    QCOMPARE(foregroundOf(QStringLiteral("recent2h.txt")), day);
    QVERIFY(!foregroundOf(QStringLiteral("old-file.txt")).isValid());
    QVERIFY(!foregroundOf(QStringLiteral("no-time.txt")).isValid());
    QVERIFY(!foregroundOf(QStringLiteral("future.txt")).isValid());

    // Simulate timer ticks at exactly one and 24 hours since the folder changed.
    QSignalSpy changes(&model, &QAbstractItemModel::dataChanged);
    QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
    constexpr quint64 hourTicks = 3600ULL * 10000000;
    const auto modified = static_cast<quint64>(specs.first().modified);
    model.refreshRecentHighlights(modified + hourTicks);
    QVERIFY(!changes.isEmpty());
    QCOMPARE(foregroundOf(folder), day);
    changes.clear();
    model.refreshRecentHighlights(modified + 24 * hourTicks);
    QVERIFY(!changes.isEmpty());
    QCOMPARE(foregroundOf(folder), normalFolder);
    QVERIFY(resets.isEmpty());
    QVERIFY(model.snapshot() == snapshot);

    model.setHighlightNewItems(true, 1);
    model.refreshRecentHighlights(nowTicks);
    QCOMPARE(foregroundOf(folder), hour);
    QVERIFY(!foregroundOf(QStringLiteral("recent2h.txt")).isValid());

    // Cut takes precedence over recent colors, then file color rules.
    model.setHighlightNewItems(true, 24);
    model.setFileColorRules({{QStringLiteral("*"), QColor(0, 0, 255)}});
    model.refreshRecentHighlights(nowTicks);
    QCOMPARE(foregroundOf(folder), hour);
    QCOMPARE(foregroundOf(QStringLiteral("recent2h.txt")), day);
    model.setCutPaths({QDir::cleanPath(QDir::tempPath() + QStringLiteral("/fresh-dir"))});
    QCOMPARE(foregroundOf(folder), fcappearance::customColor(QStringLiteral("panels"), QStringLiteral("CutFile"),
                                                            QColor(128, 128, 128)));

    model.setCutPaths({});
    model.setFileColorRules({});
    model.setHighlightNewItems(false, 24);
    model.refreshRecentHighlights(nowTicks);
    QCOMPARE(foregroundOf(folder), normalFolder);
    QVERIFY(!foregroundOf(QStringLiteral("recent2h.txt")).isValid());
}

void PanelWidgetTest::recentHighlightBoundaries()
{
    using fc::recent::Age;
    using fc::recent::classify;
    constexpr quint64 hour = 3600ULL * 10000000;
    constexpr quint64 now = 100 * hour;
    QCOMPARE(classify(0, now, 24), Age::Normal);
    QCOMPARE(classify(now + 1, now, 24), Age::Normal);
    QCOMPARE(classify(now, now, 24), Age::Hour);
    QCOMPARE(classify(now - hour + 1, now, 24), Age::Hour);
    QCOMPARE(classify(now - hour, now, 24), Age::Day);
    QCOMPARE(classify(now - 24 * hour + 1, now, 24), Age::Day);
    QCOMPARE(classify(now - 24 * hour, now, 24), Age::Normal);
    QCOMPARE(classify(now - hour, now, 1), Age::Normal);
    QCOMPARE(classify(now - 3 * hour + 1, now, 3), Age::Day);
    QCOMPARE(classify(now - 3 * hour, now, 3), Age::Normal);
}

void PanelWidgetTest::oldFolderDoesNotInheritChildHighlight()
{
    withTemporaryPanelProfile([] {
        auto& settings = fc::Settings::instance();
        settings.setValue(QStringLiteral("view/highlightNewItems"), true);
        settings.setValue(QStringLiteral("view/highlightNewMaxAgeHours"), 24);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("sub-dir"))));
        QVERIFY(QFile(dir.filePath(QStringLiteral("sub-dir/fresh.txt"))).open(QIODevice::WriteOnly));

        // Supply an old directory mtime independently of the filesystem's update on child creation.
        const auto old = fc::dateTimeToFileTime(QDateTime::fromSecsSinceEpoch(946684800)); // 2000-01-01 UTC
        fc::DirectoryTreeListModel tree;
        tree.setRoot(dir.path(), {{QStringLiteral("sub-dir"), true, old}});
        const QModelIndex folder = tree.index(0, 0);
        QVERIFY(folder.isValid());
        QVERIFY(tree.canFetchMore(folder));
        tree.fetchMore(folder);
        QTRY_COMPARE(tree.rowCount(folder), 1);
        const QModelIndex child = tree.index(0, 0, folder);
        QCOMPARE(child.data(Qt::ForegroundRole).value<QBrush>(), QBrush(::fc::recent::color(::fc::recent::Age::Hour)));
        QCOMPARE(folder.data(Qt::ForegroundRole).value<QBrush>().style(), Qt::NoBrush);
        settings.setValue(QStringLiteral("view/highlightNewItems"), false);
        QCOMPARE(child.data(Qt::ForegroundRole).value<QBrush>().style(), Qt::NoBrush);
    });
}

void PanelWidgetTest::upRowHasTcIcon()
{
    // The synthetic ".." row carries Total Commander's parent arrow
    // (WCMICONS idx015 via resolvedActionIcon("up")) as its decoration.
    fc::IconService icons;
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    panel.navigateTo(tempDir.path());
    QTRY_VERIFY_WITH_TIMEOUT(panel.model()->isUpRow(0), 5000);

    const QIcon icon =
        panel.model()->data(panel.model()->index(0, fc::FileTableModel::NameColumn), Qt::DecorationRole).value<QIcon>();
    QVERIFY(!icon.isNull());
    QVERIFY(!icon.pixmap(32, 32).isNull());
}

void PanelWidgetTest::directoryTreeKeepsRootsAndHighlightsNew()
{
    fc::Settings::instance().initialize();
    fc::Settings::instance().setValue(QStringLiteral("view/highlightNewItems"), true);
    const auto resetHighlight = qScopeGuard([] {
        fc::Settings::instance().setValue(QStringLiteral("view/highlightNewItems"), false);
    });

    // Need two mounted drives to exercise cross-drive root retention.
    QStringList roots;
    for (const QStorageInfo& storage : QStorageInfo::mountedVolumes())
    {
        if (storage.isValid() && storage.isReady() && !storage.rootPath().isEmpty())
        {
            const QString root = QDir::toNativeSeparators(storage.rootPath());
            if (!roots.contains(root))
            {
                roots.append(root);
            }
        }
    }
    if (roots.size() < 2)
    {
        QSKIP("test needs at least two mounted drives");
    }
    QTemporaryDir dirA(QDir(roots.at(0)).filePath(QStringLiteral("fc-tree-a-XXXXXX")));
    QTemporaryDir dirB(QDir(roots.at(1)).filePath(QStringLiteral("fc-tree-b-XXXXXX")));
    QVERIFY(dirA.isValid());
    QVERIFY(dirB.isValid());
    const QString deepA = QDir::toNativeSeparators(dirA.path()) + QStringLiteral("/sub/newfolder");
    const QString deepB = QDir::toNativeSeparators(dirB.path()) + QStringLiteral("/sub");
    QVERIFY(QDir().mkpath(deepA));
    QVERIFY(QDir().mkpath(deepB));

    fc::DirectoryTreeModel model;
    const auto resolve = [&model](const QString& path) {
        QModelIndex result;
        const bool ok = QTest::qWaitFor([&model, &path, &result] {
            result = model.indexForPath(path);
            return result.isValid();
        }, 15000);
        return ok ? result : QModelIndex{};
    };

    model.ensureRootForPath(deepA);
    const QModelIndex indexA = resolve(deepA);
    QVERIFY(indexA.isValid());
    QCOMPARE(QDir::cleanPath(QDir::fromNativeSeparators(model.data(indexA, Qt::UserRole).toString())),
             QDir::cleanPath(QDir::fromNativeSeparators(deepA)));

    // The folder was just modified and falls in the first hour.
    QCOMPARE(model.data(indexA, Qt::ForegroundRole).value<QBrush>(),
             QBrush(::fc::recent::color(::fc::recent::Age::Hour)));

    // Switching to the other drive adds its root without resetting the
    // model: the first drive's subtree stays resolved from cache.
    model.ensureRootForPath(deepB);
    const QModelIndex indexB = resolve(deepB);
    QVERIFY(indexB.isValid());
    QVERIFY(model.rowCount({}) >= 2);
    QVERIFY(model.indexForPath(deepA).isValid());

    // Turning the setting off removes the highlight via the model's
    // Settings listener (no refetch involved).
    fc::Settings::instance().setValue(QStringLiteral("view/highlightNewItems"), false);
    const QVariant foregroundAfterOff = model.data(indexA, Qt::ForegroundRole);
    QVERIFY(!foregroundAfterOff.isValid() || foregroundAfterOff.value<QBrush>().style() == Qt::NoBrush);
}

void PanelWidgetTest::quickAccessOpenPanelTracksPlacesFontZoom()
{
    withTemporaryPanelProfile([] {
        auto& settings = fc::Settings::instance();
        const QString key = QStringLiteral("view/placesFontZoom");
        settings.setValue(QStringLiteral("places/mode"), QStringLiteral("places"));
        settings.setValue(key, 100);
        fc::IconService icons;
        fc::QuickAccessPanel panel(&icons);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        QPointer<QTreeWidget> tree = panel.findChild<QTreeWidget*>(QStringLiteral("quickAccessTree"));
        QVERIFY(tree && tree->isVisible());
        QCOMPARE(panel.zoomPercent(), 100);
        const int height = tree->fontMetrics().height();
        const QSize iconSize = tree->iconSize();

        settings.setValue(key, 175);
        QTRY_COMPARE(panel.zoomPercent(), 175);
        QTRY_VERIFY(tree && tree->fontMetrics().height() > height && tree->iconSize().width() > iconSize.width());
        settings.setValue(key, 100);
        QTRY_COMPARE(panel.zoomPercent(), 100);
        QTRY_VERIFY(tree && tree->fontMetrics().height() == height && tree->iconSize() == iconSize);
    });
}

void PanelWidgetTest::placesRecycleBinHasIcon()
{
    fc::Settings::instance().initialize();
    auto& settings = fc::Settings::instance();
    settings.setValue(QStringLiteral("places/sections/system"), true);
    settings.setValue(QStringLiteral("places/showIcons"), true);
    fc::IconService icons;
    fc::QuickAccessPanel panel(&icons);
    auto* tree = panel.findChild<QTreeWidget*>(QStringLiteral("quickAccessTree"));
    QVERIFY(tree != nullptr);

    QTreeWidgetItem* recycleBin = nullptr;
    for (int groupIndex = 0; groupIndex < tree->topLevelItemCount() && recycleBin == nullptr; ++groupIndex)
    {
        QTreeWidgetItem* group = tree->topLevelItem(groupIndex);
        for (int childIndex = 0; childIndex < group->childCount(); ++childIndex)
        {
            QTreeWidgetItem* child = group->child(childIndex);
            if (child->text(0) == QStringLiteral("Recycle Bin"))
            {
                recycleBin = child;
                break;
            }
        }
    }
    QVERIFY(recycleBin != nullptr);
    QVERIFY(!recycleBin->icon(0).isNull());
    QCOMPARE(recycleBin->data(0, Qt::UserRole).toString(), QStringLiteral("recyclebin://"));
}

void PanelWidgetTest::quickAccessModeSwitchDoesNotRebuild()
{
    fc::Settings::instance().initialize();
    const auto restoreMode = qScopeGuard([] {
        fc::Settings::instance().setValue(QStringLiteral("places/mode"), QStringLiteral("places"));
    });

    for (const auto* section : {"quickAccess", "custom", "pinned", "drives", "recent", "system",
                                "remote", "smart", "collections"})
    {
        fc::Settings::instance().setValue(QStringLiteral("places/sections/%1").arg(QLatin1String(section)),
                                          true);
    }
    fc::IconService icons;
    fc::QuickAccessPanel panel(&icons);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    QCoreApplication::processEvents();
    QTest::qWait(50);

    auto* tree = panel.findChild<QTreeWidget*>(QStringLiteral("quickAccessTree"));
    QVERIFY(tree != nullptr);
    QVERIFY(tree->topLevelItemCount() > 0);
    auto* stack = panel.findChild<QStackedWidget*>();
    QVERIFY(stack != nullptr);

    // Marker on a live item object: a rebuild (clear + repopulate)
    // would delete it and the marker would be gone from the new item
    // at the same path.
    constexpr int markerRole = Qt::UserRole + 100;
    QTreeWidgetItem* firstGroup = tree->topLevelItem(0);
    firstGroup->setData(0, markerRole, QStringLiteral("marker"));
    QTreeWidgetItem* childItem = firstGroup->childCount() > 0 ? firstGroup->child(0) : nullptr;
    if (childItem != nullptr)
    {
        childItem->setData(0, markerRole, QStringLiteral("marker"));
        tree->setCurrentItem(childItem);
    }

    // Switching modes only re-parents/shows already-built pages; the
    // Places model must not be cleared or rebuilt.
    fc::Settings::instance().setValue(QStringLiteral("places/mode"), QStringLiteral("tree"));
    QCoreApplication::processEvents();
    QCOMPARE(stack->currentIndex(), 1);
    fc::Settings::instance().setValue(QStringLiteral("places/mode"), QStringLiteral("both"));
    QCoreApplication::processEvents();
    QCOMPARE(stack->currentIndex(), 2);
    fc::Settings::instance().setValue(QStringLiteral("places/mode"), QStringLiteral("places"));
    QCoreApplication::processEvents();
    QCOMPARE(stack->currentIndex(), 0);
    QCOMPARE(tree->topLevelItem(0), firstGroup);
    QCOMPARE(tree->topLevelItem(0)->data(0, markerRole).toString(), QStringLiteral("marker"));
    if (childItem != nullptr)
    {
        QCOMPARE(tree->currentItem(), childItem);
    }
}

void PanelWidgetTest::gitStatusColumnReflectsRepo()
{
    const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
    if (git.isEmpty())
    {
        QSKIP("git executable not available");
    }
    const auto runGit = [&git](const QString& dir, const QStringList& args) {
        QProcess process;
        process.setProgram(git);
        process.setArguments(QStringList{QStringLiteral("-C"), dir} + args);
        process.start();
        const bool finished = process.waitForFinished(30000);
        return finished && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
    };

    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString repo = temp.path();
    QVERIFY(runGit(repo, {QStringLiteral("init")}));
    const auto writeText = [](const QString& path, const char* content) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(content) == static_cast<qint64>(qstrlen(content));
    };
    QVERIFY(QDir().mkpath(repo + QStringLiteral("/sub")));
    QVERIFY(writeText(repo + QStringLiteral("/clean.txt"), "clean"));
    QVERIFY(writeText(repo + QStringLiteral("/sub/modified.txt"), "before"));
    QVERIFY(runGit(repo, {QStringLiteral("add"), QStringLiteral("-A")}));
    QVERIFY(runGit(repo, {QStringLiteral("-c"), QStringLiteral("user.name=Test"),
                          QStringLiteral("-c"), QStringLiteral("user.email=test@example.com"),
                          QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("init")}));
    QVERIFY(writeText(repo + QStringLiteral("/sub/modified.txt"), "after"));
    QVERIFY(writeText(repo + QStringLiteral("/untracked.txt"), "new"));

    fc::GitStatusService service;
    QSignalSpy readySpy(&service, &fc::GitStatusService::statusReady);
    service.request(repo);
    QVERIFY(QTest::qWaitFor([&readySpy] { return !readySpy.isEmpty(); }, 15000));

    QCOMPARE(service.cachedStatus(repo, repo + QStringLiteral("/sub/modified.txt")).value_or(QStringLiteral("<none>")),
             QStringLiteral("M"));
    QCOMPARE(service.cachedStatus(repo, repo + QStringLiteral("/untracked.txt")).value_or(QStringLiteral("<none>")),
             QStringLiteral("??"));
    // Tracked and unmodified entries report "=" (the column shows it).
    QCOMPARE(service.cachedStatus(repo, repo + QStringLiteral("/clean.txt")).value_or(QStringLiteral("<none>")),
             QStringLiteral("="));
    QCOMPARE(service.cachedStatus(repo, repo + QStringLiteral("/sub")).value_or(QStringLiteral("<none>")),
             QStringLiteral("*"));

    // Non-repository directories report a known-empty status once scanned.
    QTemporaryDir plain;
    QVERIFY(plain.isValid());
    service.request(plain.path());
    QVERIFY(QTest::qWaitFor([&readySpy] { return readySpy.count() >= 2; }, 15000));
    QCOMPARE(service.cachedStatus(plain.path(), plain.path()).value_or(QStringLiteral("<none>")), QStringLiteral(""));

    // invalidate() drops the cached scan so the next request rescans.
    QVERIFY(writeText(repo + QStringLiteral("/clean.txt"), "changed"));
    service.invalidate(repo);
    QVERIFY(!service.cachedStatus(repo, repo + QStringLiteral("/clean.txt")).has_value());
    service.request(repo);
    QVERIFY(QTest::qWaitFor([&readySpy] { return readySpy.count() >= 3; }, 15000));
    QCOMPARE(service.cachedStatus(repo, repo + QStringLiteral("/clean.txt")).value_or(QStringLiteral("<none>")),
             QStringLiteral("M"));
}

void PanelWidgetTest::tabDetachRemovesTab()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dirA = temp.path() + QStringLiteral("/alpha");
    const QString dirB = temp.path() + QStringLiteral("/beta");
    QVERIFY(QDir().mkpath(dirA));
    QVERIFY(QDir().mkpath(dirB));

    fc::IconService icons;
    fc::PanelTabs tabs(&icons);
    tabs.addTab(dirA);
    tabs.addTab(dirB);
    const int count = tabs.tabCount();
    QVERIFY(count >= 2);
    const int index = tabs.currentIndex();

    QSignalSpy detachedSpy(&tabs, &fc::PanelTabs::detachTabRequested);
    QVERIFY(detachedSpy.isValid());
    // Pinning does not block detach (it is a move, not a close).
    tabs.setTabPinned(index, true);
    const QString detached = tabs.detachTab(index);
    QCOMPARE(detached, QDir::cleanPath(dirB));
    QCOMPARE(tabs.tabCount(), count - 1);
    QCOMPARE(detachedSpy.count(), 1);
    QCOMPARE(detachedSpy.first().at(0).toString(), QDir::cleanPath(dirB));
}

void PanelWidgetTest::reopenClosedTabRoundtrip()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dirA = temp.path() + QStringLiteral("/alpha");
    const QString dirB = temp.path() + QStringLiteral("/beta");
    QVERIFY(QDir().mkpath(dirA));
    QVERIFY(QDir().mkpath(dirB));

    fc::IconService icons;
    fc::PanelTabs tabs(&icons);
    tabs.addTab(dirA);
    tabs.addTab(dirB);
    const int count = tabs.tabCount();
    QVERIFY(count >= 2);
    QVERIFY(!tabs.hasClosedTabs());
    QVERIFY(!tabs.reopenClosedTab());

    tabs.closeTab(tabs.currentIndex());
    QCOMPARE(tabs.tabCount(), count - 1);
    QVERIFY(tabs.hasClosedTabs());

    QVERIFY(tabs.reopenClosedTab());
    QCOMPARE(tabs.tabCount(), count);
    QCOMPARE(tabs.currentPanel()->currentPath(), QDir::cleanPath(dirB));
    QVERIFY(!tabs.hasClosedTabs());
}

void PanelWidgetTest::viewerOpensImageInImageMode()
{
    // Regression: an image file used to land in Hex mode because
    // applyContent fell through to the text/hex decision after loading
    // the image. Stack order is Text=0, Hex=1, Image=2.
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString imagePath = temp.path() + QStringLiteral("/picture.png");
    {
        QImage image(8, 8, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(imagePath, "PNG"));
    }

    fc::ViewerWindow viewer(imagePath);
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));

    auto* stack = viewer.findChild<QStackedWidget*>();
    QVERIFY(stack != nullptr);
    QVERIFY(QTest::qWaitFor([stack] { return stack->currentIndex() == 2; }, 5000));
}

void PanelWidgetTest::viewerTextEditingRoundtrip()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.path() + QStringLiteral("/notes.txt");
    const QString original = QStringLiteral("hello\r\nworld\r\n");
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        const std::u16string wide = original.toStdU16String();
        QByteArray bytes("\xFF\xFE", 2);
        bytes.append(reinterpret_cast<const char*>(wide.data()), static_cast<qsizetype>(wide.size() * 2));
        QCOMPARE(file.write(bytes), static_cast<qint64>(bytes.size()));
    }

    fc::ViewerWindow viewer(path);
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));

    auto* stack = viewer.findChild<QStackedWidget*>();
    QVERIFY(stack != nullptr);
    auto* textEdit = qobject_cast<QPlainTextEdit*>(stack->widget(0));
    QVERIFY(textEdit != nullptr);
    QVERIFY(QTest::qWaitFor([textEdit] { return textEdit->toPlainText().contains(QStringLiteral("hello")); }, 5000));
    // Plain construction is view mode (F3): text is read-only until the
    // viewer is switched to edit mode (F4), also after the load landed.
    QVERIFY(textEdit->isReadOnly());
    viewer.openForEditing();
    QTRY_VERIFY_WITH_TIMEOUT(!textEdit->isReadOnly(), 5000);

    QPushButton* saveButton = nullptr;
    for (QPushButton* button : viewer.findChildren<QPushButton*>())
    {
        if (button->text() == QStringLiteral("Save"))
        {
            saveButton = button;
            break;
        }
    }
    QVERIFY(saveButton != nullptr);
    QVERIFY(!saveButton->isEnabled());

    textEdit->setPlainText(QStringLiteral("edited\ntext\n"));
    QVERIFY(saveButton->isEnabled());

    // Confirm the modal Save/Cancel question from a timer (we are inside
    // its nested event loop while the click is processed).
    QTimer::singleShot(250, &viewer, [&viewer] {
        if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
        {
            if (auto* save = box->button(QMessageBox::Save))
            {
                save->click();
            }
        }
    });
    QTest::mouseClick(saveButton, Qt::LeftButton);

    QVERIFY(QTest::qWaitFor([&path] {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) && file.readAll().startsWith(QByteArray("\xFF\xFE", 2));
    }, 5000));

    // UTF-16LE BOM and CRLF line endings round-trip; .bak holds the original.
    QByteArray savedBytes;
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        savedBytes = file.readAll();
    }
    QVERIFY(savedBytes.startsWith(QByteArray("\xFF\xFE", 2)));
    const QString savedText = QString::fromUtf16(reinterpret_cast<const char16_t*>(savedBytes.constData() + 2),
                                                 (savedBytes.size() - 2) / 2);
    QCOMPARE(savedText, QStringLiteral("edited\r\ntext\r\n"));

    const QString backup = path + QStringLiteral(".bak");
    QVERIFY(QFile::exists(backup));
    QByteArray backupBytes;
    {
        QFile file(backup);
        QVERIFY(file.open(QIODevice::ReadOnly));
        backupBytes = file.readAll();
    }
    const QString backupText = QString::fromUtf16(reinterpret_cast<const char16_t*>(backupBytes.constData() + 2),
                                                  (backupBytes.size() - 2) / 2);
    QCOMPARE(backupText, original);
}

void PanelWidgetTest::viewerImageEditingRoundtrip()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.path() + QStringLiteral("/picture.png");
    {
        QImage image(8, 4, QImage::Format_RGB32);
        image.fill(Qt::red);
        image.setPixel(0, 0, QColor(Qt::blue).rgb());
        QVERIFY(image.save(path, "PNG"));
    }

    fc::ViewerWindow viewer(path);
    viewer.openForEditing(); // F4 path: edit mode must stick across the async image load
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));

    auto* stack = viewer.findChild<QStackedWidget*>();
    QVERIFY(stack != nullptr);
    QVERIFY(QTest::qWaitFor([stack] { return stack->currentIndex() == 2; }, 5000));

    QAction* rotateRight = nullptr;
    QAction* saveImage = nullptr;
    for (QAction* action : viewer.findChildren<QAction*>())
    {
        if (action->text() == QStringLiteral("Rotate Right"))
        {
            rotateRight = action;
        }
        else if (action->text() == QStringLiteral("Save Image"))
        {
            saveImage = action;
        }
    }
    QVERIFY(rotateRight != nullptr);
    QVERIFY(saveImage != nullptr);
    QVERIFY(rotateRight->isEnabled());
    QVERIFY(!saveImage->isEnabled());

    rotateRight->trigger();
    QVERIFY(saveImage->isEnabled());

    QTimer::singleShot(250, &viewer, [&viewer] {
        if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
        {
            if (auto* save = box->button(QMessageBox::Save))
            {
                save->click();
            }
        }
    });
    saveImage->trigger();

    QVERIFY(QTest::qWaitFor([&path] {
        QImage image(path);
        return !image.isNull() && image.size() == QSize(4, 8);
    }, 5000));
    QVERIFY(QFile::exists(path + QStringLiteral(".bak")));
    QVERIFY(!saveImage->isEnabled());

    QImage rotated(path);
    QCOMPARE(rotated.size(), QSize(4, 8));
    // Clockwise rotation moves the top-left blue pixel to the top-right.
    QCOMPARE(QColor(rotated.pixel(3, 0)), QColor(Qt::blue));
}

void PanelWidgetTest::viewerOpensPdfAsRawBytes()
{
    // There is deliberately no dedicated PDF viewer: PDFs open as raw
    // bytes on the Text/Hex pages (read-only Text), or in a WLX plugin
    // when one is configured. Modes in the combo:
    // Text=0/Hex=1/Image=2/PE=3/Media=4/Plugin=5.
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.path() + QStringLiteral("/document.pdf");
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("%PDF-1.4\n1 0 obj\n<<>>\nendobj\n%%EOF\n") > 0);
    }

    fc::ViewerWindow viewer(path);
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));

    auto* stack = viewer.findChild<QStackedWidget*>();
    QVERIFY(stack != nullptr);
    QCOMPARE(stack->count(), 6);
    auto* combo = viewer.findChild<QComboBox*>();
    QVERIFY(combo != nullptr);
    QCOMPARE(combo->count(), 6);
    // No WLX plugin is configured in tests: raw bytes land read-only on Text.
    auto* textEdit = qobject_cast<QPlainTextEdit*>(stack->widget(0));
    QVERIFY(textEdit != nullptr);
    QVERIFY(QTest::qWaitFor([stack, textEdit] {
        return stack->currentIndex() == 0 && textEdit->toPlainText().contains(QStringLiteral("%PDF-"));
    }, 5000));
    QVERIFY(textEdit->isReadOnly());
    QVERIFY(textEdit->toPlainText().contains(QStringLiteral("%PDF-")));
}

void PanelWidgetTest::deleteKeyMirrorsF8()
{
    // Regression: the stored binding for "delete" is just "F8" (the
    // Settings dialog default writes a single sequence), and
    // applyHotkeys() used to replace the action shortcuts with it,
    // dropping the plain Delete key. Delete must always mirror F8.
    fc::Settings::instance().initialize();
    fc::Settings::instance().setValue(QStringLiteral("shortcuts/delete"), QStringLiteral("F8"));
    const auto cleanup = qScopeGuard([] {
        fc::Settings::instance().remove(QStringLiteral("shortcuts/delete"));
    });

    fc::MainWindow window;
    QAction* deleteAction = nullptr;
    for (QAction* action : window.findChildren<QAction*>())
    {
        if (action->text() == QStringLiteral("Delete to Recycle Bin"))
        {
            deleteAction = action;
            break;
        }
    }
    QVERIFY(deleteAction != nullptr);
    QVERIFY(deleteAction->shortcuts().contains(QKeySequence(Qt::Key_F8)));
    QVERIFY(deleteAction->shortcuts().contains(QKeySequence(Qt::Key_Delete)));
}

void PanelWidgetTest::flatViewUpEntryAndExitToCursor()
{
    fc::IconService icons;
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = QDir::cleanPath(temp.path());
    const QString sub = root + QStringLiteral("/sub");
    QVERIFY(QDir().mkpath(sub));
    const auto makeFile = [](const QString& path) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write("x") == 1;
    };
    QVERIFY(makeFile(root + QStringLiteral("/top.txt")));
    QVERIFY(makeFile(sub + QStringLiteral("/inner.txt")));

    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    panel.navigateTo(root);
    // ".." + sub + top.txt
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 3, 5000);
    QVERIFY(panel.model()->isUpRow(0));
    QCOMPARE(panel.model()->data(panel.model()->index(0, fc::FileTableModel::NameColumn), Qt::DisplayRole).toString(),
             QStringLiteral(".."));
    QVERIFY(panel.model()->entryAt(panel.model()->index(0, fc::FileTableModel::NameColumn)) == nullptr);

    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    const auto selectRowByName = [&panel, table](const QString& needle) {
        for (int row = 0; row < panel.model()->rowCount(); ++row)
        {
            const QModelIndex index = panel.model()->index(row, fc::FileTableModel::NameColumn);
            if (panel.model()->nameView(index).toString().contains(needle))
            {
                table->selectionModel()->select(
                    index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
                table->setCurrentIndex(index);
                return true;
            }
        }
        return false;
    };

    // Enter Flat: ".." + sub + sub/inner.txt + top.txt.
    panel.toggleFlatView();
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 4, 5000);
    QVERIFY(panel.model()->isUpRow(0));
    QVERIFY(selectRowByName(QStringLiteral("inner.txt")));

    // Switching to Details lands in the cursor file's directory.
    panel.restoreViewMode(fc::PanelWidget::DetailsMode);
    QTRY_COMPARE_WITH_TIMEOUT(QDir::cleanPath(panel.currentPath()), QDir::cleanPath(sub), 5000);

    // Re-enter Flat (root = sub now), leave the cursor on "..", and
    // switch back to Details: directory unchanged.
    panel.toggleFlatView();
    QTRY_VERIFY_WITH_TIMEOUT(panel.model()->rowCount() >= 2, 5000);
    QVERIFY(panel.model()->isUpRow(0));
    table->setCurrentIndex(panel.model()->index(0, fc::FileTableModel::NameColumn));
    panel.restoreViewMode(fc::PanelWidget::DetailsMode);
    QCoreApplication::processEvents();
    QTest::qWait(100);
    QCOMPARE(QDir::cleanPath(panel.currentPath()), QDir::cleanPath(sub));
}

void PanelWidgetTest::flatViewHotkeyIsRebindable()
{
    fc::Settings::instance().initialize();
    fc::Settings::instance().setValue(QStringLiteral("shortcuts/flatView"), QStringLiteral("Ctrl+Alt+B"));
    const auto cleanup = qScopeGuard([] {
        fc::Settings::instance().remove(QStringLiteral("shortcuts/flatView"));
    });

    fc::MainWindow window;
    QAction* flatAction = nullptr;
    for (QAction* action : window.findChildren<QAction*>())
    {
        if (action->text() == QStringLiteral("Flat View"))
        {
            flatAction = action;
            break;
        }
    }
    QVERIFY(flatAction != nullptr);
    QVERIFY(flatAction->shortcuts().contains(QKeySequence(QStringLiteral("Ctrl+Alt+B"))));
}

void PanelWidgetTest::selectionPreservedAcrossRefresh()
{
    // Reloading the same folder (watcher refresh after creating a
    // file, operation-finished refresh) must keep the selection on
    // the same path instead of dropping it.
    fc::IconService icons;
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    for (const auto* name : {"a.txt", "b.txt"})
    {
        QFile file(QDir(temp.path()).filePath(QString::fromLatin1(name)));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("x") == 1);
    }

    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    panel.navigateTo(temp.path());
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 3, 5000); // ".." + a.txt + b.txt

    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    int aRow = -1;
    for (int row = 0; row < panel.model()->rowCount(); ++row)
    {
        if (panel.model()->nameView(panel.model()->index(row, fc::FileTableModel::NameColumn))
                == QStringView(QStringLiteral("a.txt")))
        {
            aRow = row;
            break;
        }
    }
    QVERIFY(aRow > 0);
    const QModelIndex aIndex = panel.model()->index(aRow, fc::FileTableModel::NameColumn);
    table->setCurrentIndex(aIndex);
    table->selectionModel()->select(aIndex, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    const QString aPath = QDir::cleanPath(temp.path() + QStringLiteral("/a.txt"));
    QCOMPARE(panel.currentItemPath(), aPath);

    panel.refresh();
    QTRY_VERIFY_WITH_TIMEOUT(panel.currentItemPath() == aPath, 5000);
}

void PanelWidgetTest::externalDeletionRefreshesPanel()
{
    // A file removed outside the manager (another program, a shell) must
    // refresh the visible listing without any explicit refresh request.
    fc::IconService icons;
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    for (const auto* name : {"a.txt", "b.txt"})
    {
        QFile file(QDir(temp.path()).filePath(QString::fromLatin1(name)));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("x") == 1);
    }

    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    panel.navigateTo(temp.path());
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 3, 5000); // ".." + a.txt + b.txt

    const QString bPath = QDir(temp.path()).filePath(QStringLiteral("b.txt"));
    QVERIFY(QFile::remove(bPath));
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 2, 5000); // ".." + a.txt
    for (int row = 0; row < panel.model()->rowCount(); ++row)
    {
        QVERIFY(panel.model()->nameView(panel.model()->index(row, fc::FileTableModel::NameColumn))
                != QStringView(QStringLiteral("b.txt")));
    }
}

void PanelWidgetTest::cursorFallbackAndToggleSelection()
{
    // With nothing marked, file operations fall back to the cursor item
    // (never the ".." row); Space-style toggling marks the cursor row and
    // Ins-style toggling advances to the next row.
    fc::IconService icons;
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    for (const auto* name : {"a.txt", "b.txt"})
    {
        QFile file(QDir(temp.path()).filePath(QString::fromLatin1(name)));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("x") == 1);
    }

    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    panel.navigateTo(temp.path());
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 3, 5000); // ".." + a.txt + b.txt

    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    const auto rowOf = [&panel](const QString& name) {
        for (int row = 0; row < panel.model()->rowCount(); ++row)
        {
            if (panel.model()->nameView(panel.model()->index(row, fc::FileTableModel::NameColumn))
                == QStringView(name))
            {
                return row;
            }
        }
        return -1;
    };
    const int aRow = rowOf(QStringLiteral("a.txt"));
    const int bRow = rowOf(QStringLiteral("b.txt"));
    QVERIFY(aRow > 0 && bRow > aRow);
    const QString aPath = QDir::cleanPath(temp.path() + QStringLiteral("/a.txt"));
    const QString bPath = QDir::cleanPath(temp.path() + QStringLiteral("/b.txt"));

    // TC initial state after opening a folder: cursor on the first file,
    // nothing marked (so the first Space marks it instead of un-marking).
    QTRY_COMPARE_WITH_TIMEOUT(panel.currentItemPath(), aPath, 5000);
    QVERIFY(panel.selectedPaths().isEmpty());

    // Cursor on "..": no fallback, and Space/Ins advance to the first file
    // instead of being stuck (marking from the top starts immediately).
    const QModelIndex upIndex = panel.model()->index(0, fc::FileTableModel::NameColumn);
    table->selectionModel()->setCurrentIndex(upIndex, QItemSelectionModel::NoUpdate);
    table->selectionModel()->select(upIndex, QItemSelectionModel::Deselect | QItemSelectionModel::Rows);
    QVERIFY(panel.selectedOrCursorPaths().isEmpty());
    panel.toggleCurrentSelection(true);
    QCOMPARE(panel.currentItemPath(), aPath);
    QVERIFY(panel.selectedPaths().isEmpty());

    // Cursor on a.txt, nothing marked: fallback is a.txt only.
    const QModelIndex aIndex = panel.model()->index(aRow, fc::FileTableModel::NameColumn);
    table->selectionModel()->setCurrentIndex(aIndex, QItemSelectionModel::NoUpdate);
    table->selectionModel()->select(aIndex, QItemSelectionModel::Deselect | QItemSelectionModel::Rows);
    QCOMPARE(panel.selectedOrCursorPaths(), QStringList{aPath});

    // Toggle + advance (Ins): a.txt marked, cursor moved to b.txt.
    panel.toggleCurrentSelection(true);
    QCOMPARE(panel.selectedPaths(), QStringList{aPath});
    QCOMPARE(panel.currentItemPath(), bPath);

    // Toggle without advance (Ctrl+Space): b.txt marked too, cursor stays.
    panel.toggleCurrentSelection(false);
    QCOMPARE(panel.selectedPaths().size(), 2);
    QCOMPARE(panel.currentItemPath(), bPath);

    // With marks present the fallback is the selection, not the cursor.
    QCOMPARE(panel.selectedOrCursorPaths(), panel.selectedPaths());

    // Solo-selected cursor row (what a mouse click leaves behind): the
    // first Space must keep that mark and step on, not un-mark it.
    table->selectionModel()->clearSelection();
    table->selectionModel()->select(aIndex, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    table->selectionModel()->setCurrentIndex(aIndex, QItemSelectionModel::NoUpdate);
    QCOMPARE(panel.selectedPaths(), QStringList{aPath});
    panel.toggleCurrentSelection(true); // Space
    QCOMPARE(panel.selectedPaths(), QStringList{aPath}); // still marked
    QCOMPARE(panel.currentItemPath(), bPath); // cursor advanced
    panel.toggleCurrentSelection(true); // Space again: normal toggle marks b.txt
    QCOMPARE(panel.selectedPaths().size(), 2);
    // Ctrl+Space (no advance) still un-marks the cursor row.
    panel.toggleCurrentSelection(false);
    QCOMPARE(panel.selectedPaths(), QStringList{aPath});
}

void PanelWidgetTest::selectPathsNormalizeAndIgnoreStaleAfterNavigation()
{
    // selectPaths() resolves caller spellings through the listing's one-pass
    // index: case and separator differences select the same rows, repeated
    // calls are stable, and paths from a previously shown directory never
    // select same-named rows of the new one.
    fc::IconService icons;
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString firstDir = QDir(temp.path()).filePath(QStringLiteral("one"));
    const QString secondDir = QDir(temp.path()).filePath(QStringLiteral("two"));
    QVERIFY(QDir().mkpath(firstDir));
    QVERIFY(QDir().mkpath(secondDir));
    for (const QString& dir : {firstDir, secondDir})
    {
        for (const auto* name : {"a.txt", "b.txt"})
        {
            QFile file(QDir(dir).filePath(QString::fromLatin1(name)));
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.write("x") == 1);
        }
    }
    const QString aPath = QDir::cleanPath(firstDir + QStringLiteral("/a.txt"));
    const QString bPath = QDir::cleanPath(firstDir + QStringLiteral("/b.txt"));
    const QString secondAPath = QDir::cleanPath(secondDir + QStringLiteral("/a.txt"));
    const QString secondBPath = QDir::cleanPath(secondDir + QStringLiteral("/b.txt"));

    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    panel.navigateTo(firstDir);
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 3, 5000); // ".." + a.txt + b.txt
    QTRY_VERIFY_WITH_TIMEOUT(panel.model()->rowForPath(aPath) >= 0, 5000);

#ifdef Q_OS_WIN
    const QString spelledA = QDir::toNativeSeparators(aPath).toUpper();
    const QString spelledB = (QDir::toNativeSeparators(firstDir) + QStringLiteral("\\b.txt")).toLower();
#else
    const QString spelledA = aPath;
    const QString spelledB = bPath;
#endif
    QVERIFY(panel.selectPaths({spelledA}, false));
    QCOMPARE(panel.selectedPaths(), QStringList{aPath});

    // Repeating with both spellings and keepExisting preserves both marks.
    QVERIFY(panel.selectPaths({spelledA, spelledB}, true));
    QStringList selected = panel.selectedPaths();
    selected.sort();
    QStringList expected{aPath, bPath};
    expected.sort();
    QCOMPARE(selected, expected);

    // An unavailable path fails without touching the existing marks.
    QVERIFY(!panel.selectPaths({QDir::cleanPath(firstDir + QStringLiteral("/missing.txt"))}, false));
    selected = panel.selectedPaths();
    selected.sort();
    QCOMPARE(selected, expected);

    // Stale paths of the previous directory must not match same-named rows
    // in the new one. Navigation itself may leave a mark on same-named rows
    // (it restores the outgoing selection by path), so drop marks first:
    // a stale-path hit would then be visible as a non-empty selection.
    panel.navigateTo(secondDir);
    QTRY_VERIFY_WITH_TIMEOUT(panel.model()->rowForPath(secondAPath) >= 0, 5000);
    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    table->selectionModel()->clearSelection();
    const QStringList selectedBefore = panel.selectedPaths();
    QVERIFY(selectedBefore.isEmpty());
    QVERIFY(!selectedBefore.contains(aPath));
    QVERIFY(!selectedBefore.contains(bPath));
    QVERIFY(!panel.selectPaths({aPath, bPath}, false));
    QCOMPARE(panel.selectedPaths(), selectedBefore);
    QVERIFY(panel.selectedPaths().isEmpty());
    QVERIFY(panel.selectPaths({secondAPath}, false));
    QCOMPARE(panel.selectedPaths(), QStringList{secondAPath});

    // Multiple marked rows survive a reload (restoreSelectionAfterLoad ->
    // selectPathsExact). Add a file first so the snapshot changes and the
    // reload really resets the model (an unchanged folder keeps its rows).
    QVERIFY(panel.selectPaths({secondAPath, secondBPath}, false));
    {
        QFile extra(QDir(secondDir).filePath(QStringLiteral("c.txt")));
        QVERIFY(extra.open(QIODevice::WriteOnly));
        QVERIFY(extra.write("x") == 1);
    }
    QSignalSpy resetSpy(panel.model(), &QAbstractItemModel::modelReset);
    panel.refresh();
    QTRY_VERIFY_WITH_TIMEOUT(resetSpy.count() > 0, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(panel.model()->rowForPath(secondAPath) >= 0, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(panel.selectedPaths().size(), 2, 5000);
    selected = panel.selectedPaths();
    selected.sort();
    QStringList expectedReloaded{secondAPath, secondBPath};
    expectedReloaded.sort();
    QCOMPARE(selected, expectedReloaded);
}

void PanelWidgetTest::spaceMarksFirstFileImmediately()
{
    withTemporaryPanelProfile([] {
        // Regression: the first Space press after opening a folder was
        // swallowed (cursor file pre-selected solo by navigation, or the
        // press never reached the panel), so marking only started on the
        // second press. TC behavior: cursor on the first file with nothing
        // marked; first Space marks it and steps down.
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        for (const auto* name : {"a.txt", "b.txt"})
        {
            QFile file(QDir(temp.path()).filePath(QString::fromLatin1(name)));
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.write("x") == 1);
        }
        const QString aPath = QDir::cleanPath(temp.path() + QStringLiteral("/a.txt"));
        const QString bPath = QDir::cleanPath(temp.path() + QStringLiteral("/b.txt"));

        fc::MainWindow window;
        window.resize(1200, 700);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        const QList<fc::PanelWidget*> panels = window.findChildren<fc::PanelWidget*>();
        QVERIFY(!panels.isEmpty());
        fc::PanelWidget* panel = panels.first();
        // Real flow: Ctrl+L opens the address bar, paste the path, Enter
        // navigates. No explicit focusView() afterwards - keyboard input
        // goes to whatever owns focus after navigation, and the first
        // Space must already mark the cursor file in that state.
        panel->focusView();
        QWidget* initialFocus = QApplication::focusWidget();
        QVERIFY(initialFocus != nullptr);
        QTest::keyPress(initialFocus, Qt::Key_L, Qt::ControlModifier);
        QLineEdit* pathEdit = nullptr;
        for (QLineEdit* edit : panel->findChildren<QLineEdit*>())
        {
            if (edit->accessibleName() == QStringLiteral("Address bar"))
            {
                pathEdit = edit;
            }
        }
        QVERIFY(pathEdit != nullptr);
        QVERIFY(pathEdit->isVisible());
        QApplication::clipboard()->setText(temp.path());
        QTest::keyPress(pathEdit, Qt::Key_V, Qt::ControlModifier);
        QTest::keyPress(pathEdit, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(panel->model()->rowCount(), 3, 5000); // ".." + a.txt + b.txt
        QTRY_COMPARE_WITH_TIMEOUT(panel->currentItemPath(), aPath, 5000);
        QVERIFY(panel->selectedPaths().isEmpty());

        auto* table = panel->findChild<QTableView*>();
        QVERIFY(table != nullptr);
        QWidget* focusWidget = QApplication::focusWidget();
        QVERIFY2(focusWidget == table || (focusWidget != nullptr && table->isAncestorOf(focusWidget)),
                 qPrintable(QStringLiteral("focus after Ctrl+L navigation is %1, expected the file table")
                                .arg(focusWidget != nullptr
                                         ? QString::fromLatin1(focusWidget->metaObject()->className())
                                         : QStringLiteral("<none>"))));
        QTest::keyPress(focusWidget, Qt::Key_Space);
        QCOMPARE(panel->selectedPaths(), QStringList{aPath});
        QCOMPARE(panel->currentItemPath(), bPath);

        focusWidget = QApplication::focusWidget();
        QVERIFY(focusWidget != nullptr);
        QTest::keyPress(focusWidget, Qt::Key_Space);
        QCOMPARE(panel->selectedPaths().size(), 2);
    });
}

void PanelWidgetTest::diskAnalyzerShowsLegendAndTables()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const auto makeFile = [&temp](const QString& relative, qsizetype bytes) {
        const QString path = QDir(temp.path()).filePath(relative);
        bool ok = QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        ok = ok && file.open(QIODevice::WriteOnly) && file.write(QByteArray(bytes, 'x')) == bytes;
        return ok;
    };
    QVERIFY(makeFile(QStringLiteral("a.txt"), 100));
    QVERIFY(makeFile(QStringLiteral("b.bin"), 50));
    QVERIFY(makeFile(QStringLiteral("sub/c.txt"), 10));

    fc::DiskAnalyzerDialog dialog(temp.path());
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));

    auto* filesView = dialog.findChild<QTableView*>(QStringLiteral("largestFilesView"));
    auto* dirsView = dialog.findChild<QTableView*>(QStringLiteral("directoriesView"));
    auto* legendView = dialog.findChild<QTableView*>(QStringLiteral("extensionLegendView"));
    QVERIFY(filesView != nullptr && dirsView != nullptr && legendView != nullptr);
    QVERIFY(dialog.findChild<QWidget*>(QStringLiteral("diskTreemap")) != nullptr);

    QTRY_COMPARE_WITH_TIMEOUT(filesView->model()->rowCount(), 3, 10000);
    // .txt (110 bytes over 2 files) + .bin -- legend has both extensions.
    QTRY_VERIFY_WITH_TIMEOUT(legendView->model()->rowCount() >= 2, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(dirsView->model()->rowCount(), 1, 5000);
}

void PanelWidgetTest::imageViewerRestoresPanAfterShrinkToFitIsCancelled()
{
    withTemporaryPanelProfile([] {
        auto& settings = fc::Settings::instance();
        const QString key = QStringLiteral("viewer/shrinkToFit");
        settings.setValue(key, false);
        fc::ImageViewerWidget widget;
        widget.resize(200, 200);
        QImage image(800, 600, QImage::Format_RGB32);
        image.fill(Qt::red);
        widget.setImage(image);
        widget.zoomFit();
        widget.show();
        QVERIFY(QTest::qWaitForWindowExposed(&widget));
        QCOMPARE(widget.zoomFactor(), 1.0);

        QSignalSpy picked(&widget, &fc::ImageViewerWidget::pixelPicked);
        QVERIFY(picked.isValid());
        const QPoint center = widget.rect().center();
        const auto pickCenter = [&] {
            QTest::mouseClick(&widget, Qt::LeftButton, Qt::AltModifier, center);
        };
        pickCenter();
        QCOMPARE(picked.size(), 1);
        const QPointF initial = picked.takeFirst().at(1).toPointF();
        const QPoint delta(48, 32);
        sendMouseEvent(&widget, QEvent::MouseButtonPress, center, Qt::LeftButton, Qt::LeftButton);
        sendMouseEvent(&widget, QEvent::MouseMove, center + delta, Qt::NoButton, Qt::LeftButton);
        sendMouseEvent(&widget, QEvent::MouseButtonRelease, center + delta, Qt::LeftButton, Qt::NoButton);
        pickCenter();
        QCOMPARE(picked.size(), 1);
        const QPointF panned = picked.takeFirst().at(1).toPointF();
        QVERIFY(qAbs(initial.x() - panned.x() - delta.x()) <= 1.0);
        QVERIFY(qAbs(initial.y() - panned.y() - delta.y()) <= 1.0);

        settings.setValue(key, true);
        widget.zoomFit();
        QVERIFY(widget.zoomFactor() < 1.0);
        pickCenter();
        QCOMPARE(picked.size(), 1);
        QVERIFY(picked.takeFirst().at(1).toPointF() != panned);

        settings.setValue(key, false);
        QCOMPARE(widget.zoomFactor(), 1.0);
        pickCenter();
        QCOMPARE(picked.size(), 1);
        QCOMPARE(picked.takeFirst().at(1).toPointF(), panned);
    });
}

void PanelWidgetTest::imageViewerWidgetZoomAndTransform()
{
    fc::ImageViewerWidget widget;
    widget.resize(200, 200);
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));

    QImage image(100, 50, QImage::Format_RGB32);
    image.fill(Qt::red);
    image.setPixel(0, 0, QColor(Qt::blue).rgb());
    image.setPixel(99, 0, QColor(Qt::green).rgb());
    widget.setImage(image);
    QVERIFY(widget.hasImage());
    QVERIFY(!widget.isModified());
    // Fit: min(200/100, 200/50) = 2; Fill: max = 4; Actual: 1.
    // (Tolerance: the shown top-level size may differ by frame pixels.)
    QVERIFY(qAbs(widget.zoomFactor() - 2.0) < 0.05);
    widget.setZoomMode(fc::ImageViewerWidget::ZoomMode::Fill);
    QVERIFY(qAbs(widget.zoomFactor() - 4.0) < 0.05);
    widget.zoomActual();
    QCOMPARE(widget.zoomFactor(), 1.0);
    widget.zoomStep(true);
    QVERIFY(widget.zoomFactor() > 1.0);
    QCOMPARE(widget.zoomMode(), fc::ImageViewerWidget::ZoomMode::Custom);
    widget.zoomFit();
    QVERIFY(qAbs(widget.zoomFactor() - 2.0) < 0.05);

    // Rotate CW swaps dimensions and marks the preview modified.
    widget.rotateClockwise();
    QVERIFY(widget.isModified());
    QCOMPARE(widget.transformedImage().size(), QSize(50, 100));
    // Top-left blue pixel moves to top-right under CW rotation.
    QCOMPARE(QColor(widget.transformedImage().pixel(49, 0)), QColor(Qt::blue));

    widget.resetTransform();
    QVERIFY(!widget.isModified());
    QCOMPARE(widget.transformedImage().size(), QSize(100, 50));

    // Flip horizontal mirrors the blue pixel to the right edge.
    widget.flipHorizontal();
    QVERIFY(widget.isModified());
    QCOMPARE(QColor(widget.transformedImage().pixel(99, 0)), QColor(Qt::blue));
    widget.flipHorizontal();
    QVERIFY(!widget.isModified());
}

void PanelWidgetTest::imageDecodeServiceLoadsAndCaches()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.path() + QStringLiteral("/sample.png");
    {
        QImage image(24, 12, QImage::Format_RGB32);
        image.fill(Qt::green);
        QVERIFY(image.save(path, "PNG"));
    }

    fc::ImageDecodeService service;
    bool delivered = false;
    fc::ImageDecodeResult result;
    service.load(path, QSize(), 0, [&delivered, &result](const fc::ImageDecodeResult& r) {
        delivered = true;
        result = r;
    });
    QVERIFY(QTest::qWaitFor([&delivered] { return delivered; }, 5000));
    QVERIFY(result.ok);
    QCOMPARE(result.image.size(), QSize(24, 12));
    QCOMPARE(result.sourceSize, QSize(24, 12));
    QCOMPARE(result.format, QStringLiteral("png"));

    // Prefetch then load again: the cache hit delivers (possibly
    // synchronously) with the same pixels.
    service.prefetch(path, QSize(256, 256));
    QCoreApplication::processEvents();
    bool deliveredHit = false;
    fc::ImageDecodeResult hitResult;
    service.load(path, QSize(256, 256), 0, [&deliveredHit, &hitResult](const fc::ImageDecodeResult& r) {
        deliveredHit = true;
        hitResult = r;
    });
    QVERIFY(QTest::qWaitFor([&deliveredHit] { return deliveredHit; }, 5000));
    QVERIFY(hitResult.ok);
    QCOMPARE(hitResult.image.size(), QSize(24, 12));
}

void PanelWidgetTest::viewerNavigatesFolderImages()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QStringList paths;
    for (const auto* name : {"a.png", "b.png", "c.png"})
    {
        const QString path = temp.path() + QLatin1Char('/') + QString::fromLatin1(name);
        QImage image(8, 8, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(path, "PNG"));
        paths.append(path);
    }

    fc::ViewerWindow viewer(paths.at(0));
    viewer.setNavigationContext(paths, 0);
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));
    auto* stack = viewer.findChild<QStackedWidget*>();
    QVERIFY(stack != nullptr);
    QVERIFY(QTest::qWaitFor([stack] { return stack->currentIndex() == 2; }, 5000));

    viewer.navigateNext();
    QVERIFY(QTest::qWaitFor([&viewer] { return viewer.windowTitle().contains(QStringLiteral("b.png")); }, 5000));
    QVERIFY(QTest::qWaitFor([stack] { return stack->currentIndex() == 2; }, 5000));

    viewer.navigateNext();
    QVERIFY(QTest::qWaitFor([&viewer] { return viewer.windowTitle().contains(QStringLiteral("c.png")); }, 5000));

    // Manual navigation clamps at the end (no wrap).
    viewer.navigateNext();
    QCoreApplication::processEvents();
    QVERIFY(viewer.windowTitle().contains(QStringLiteral("c.png")));

    viewer.navigatePrevious();
    QVERIFY(QTest::qWaitFor([&viewer] { return viewer.windowTitle().contains(QStringLiteral("b.png")); }, 5000));
}

void PanelWidgetTest::folderSizeServiceToggle()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    {
        QFile file(temp.path() + QStringLiteral("/sized.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("12345") == 5);
    }

    fc::DirectorySizeService service;
    service.request(temp.path());
    QVERIFY(QTest::qWaitFor([&service, &temp] { return service.cachedSize(temp.path()).has_value(); }, 5000));
    QCOMPARE(service.cachedSize(temp.path()).value(), 5);

    QSignalSpy cleared(&service, &fc::DirectorySizeService::sizesCleared);
    service.setEnabled(false);
    QCOMPARE(cleared.count(), 1);
    QVERIFY(!service.cachedSize(temp.path()).has_value());

    service.request(temp.path()); // no-op while disabled
    QTest::qWait(300);
    QVERIFY(!service.cachedSize(temp.path()).has_value());

    service.setEnabled(true);
    service.request(temp.path());
    QVERIFY(QTest::qWaitFor([&service, &temp] { return service.cachedSize(temp.path()).has_value(); }, 5000));
    QCOMPARE(service.cachedSize(temp.path()).value(), 5);
}

void PanelWidgetTest::smartWorkspaceRoundtrip()
{
    fc::WorkspaceSnapshot snapshot;
    snapshot.geometry = QByteArrayLiteral("geo-bytes");
    snapshot.splitterState = QByteArrayLiteral("splitter-bytes");
    snapshot.paneCount = 2;
    snapshot.activePane = 1;
    snapshot.fontZoom = 120;
    snapshot.panes = {
        fc::WorkspacePaneState{{QStringLiteral("C:/one"), QStringLiteral("C:/two")}, 1, 4},
        fc::WorkspacePaneState{{QStringLiteral("D:/three")}, 0, 0},
    };

    const auto restored = fc::SmartWorkspace::fromJson(fc::SmartWorkspace::toJson(snapshot));
    QVERIFY(restored.has_value());
    QCOMPARE(restored->paneCount, 2);
    QCOMPARE(restored->activePane, 1);
    QCOMPARE(restored->fontZoom, 120);
    QCOMPARE(restored->geometry, QByteArrayLiteral("geo-bytes"));
    QCOMPARE(restored->splitterState, QByteArrayLiteral("splitter-bytes"));
    QCOMPARE(restored->panes.size(), 2);
    QCOMPARE(restored->panes.at(0).tabPaths, QStringList({QStringLiteral("C:/one"), QStringLiteral("C:/two")}));
    QCOMPARE(restored->panes.at(0).activeTab, 1);
    QCOMPARE(restored->panes.at(0).viewMode, 4);
    QCOMPARE(restored->panes.at(1).tabPaths, QStringList({QStringLiteral("D:/three")}));

    fc::WorkspaceSnapshot wild;
    wild.paneCount = 99;
    wild.fontZoom = 9999;
    const auto clamped = fc::SmartWorkspace::fromJson(fc::SmartWorkspace::toJson(wild));
    QVERIFY(clamped.has_value());
    QCOMPARE(clamped->paneCount, 4);
    QCOMPARE(clamped->fontZoom, 250);
}

void PanelWidgetTest::gitGraphLanesBasic()
{
    const auto record = [](const char* hash, const QStringList& parents) {
        fc::GitCommitRecord result;
        result.hash = QString::fromLatin1(hash);
        result.parents = parents;
        return result;
    };

    // Linear history stays in lane 0.
    const QList<fc::GitCommitRecord> linear = {
        record("c3", {QStringLiteral("c2")}),
        record("c2", {QStringLiteral("c1")}),
        record("c1", {}),
    };
    const QList<fc::GitGraphRow> linearRows = fc::computeGitGraph(linear);
    QCOMPARE(linearRows.size(), 3);
    QCOMPARE(linearRows.at(2).lane, 0);
    QCOMPARE(fc::gitGraphWidth(linearRows), 1);

    // Merge: m -> (a, b), both -> base. a keeps lane 0, b opens lane 1,
    // base is reached in lane 0.
    const QList<fc::GitCommitRecord> merge = {
        record("m", {QStringLiteral("a"), QStringLiteral("b")}),
        record("a", {QStringLiteral("base")}),
        record("b", {QStringLiteral("base")}),
        record("base", {}),
    };
    const QList<fc::GitGraphRow> rows = fc::computeGitGraph(merge);
    QCOMPARE(rows.size(), 4);
    QVERIFY(rows.at(0).isMerge);
    QCOMPARE(rows.at(0).parentLanes, QList<int>({0, 1}));
    QCOMPARE(rows.at(1).lane, 0);
    QCOMPARE(rows.at(2).lane, 1);
    QCOMPARE(rows.at(3).lane, 0);
    QCOMPARE(fc::gitGraphWidth(rows), 2);
    // Lane colors: branch lane differs from main lane and survives to its tip.
    QVERIFY(rows.at(0).laneColor != rows.at(2).laneColor);
}

void PanelWidgetTest::actionIconsDistinct()
{
    const QStringList ids = {QStringLiteral("back"),     QStringLiteral("forward"), QStringLiteral("up"),
                             QStringLiteral("refresh"),  QStringLiteral("copy"),    QStringLiteral("move"),
                             QStringLiteral("delete"),   QStringLiteral("view"),    QStringLiteral("settings"),
                             QStringLiteral("duplicate"), QStringLiteral("copyfiles"), QStringLiteral("cutfiles"),
                             QStringLiteral("pastefiles"), QStringLiteral("attributes"), QStringLiteral("runas"),
                             QStringLiteral("shortcut")};
    QList<QByteArray> images;
    for (const QString& id : ids)
    {
        const QIcon icon = fc::actionIcons::iconForActionId(id);
        QVERIFY2(!icon.isNull(), qPrintable(id));
        const QImage image = icon.pixmap(48, 48).toImage().convertToFormat(QImage::Format_RGBA8888);
        QVERIFY2(!image.isNull(), qPrintable(id));
        // The drawing must be centered in its canvas, not cropped into a
        // corner (regression: painter was scaled on top of the pixmap DPR).
        int minX = image.width();
        int minY = image.height();
        int maxX = -1;
        int maxY = -1;
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = 0; x < image.width(); ++x)
            {
                if (image.pixelColor(x, y).alpha() > 0)
                {
                    minX = qMin(minX, x);
                    minY = qMin(minY, y);
                    maxX = qMax(maxX, x);
                    maxY = qMax(maxY, y);
                }
            }
        }
        QVERIFY2(maxX >= minX, qPrintable(id));
        QVERIFY2(qAbs((minX + maxX) / 2.0 - (image.width() - 1) / 2.0) <= 4.0, qPrintable(id));
        QVERIFY2(qAbs((minY + maxY) / 2.0 - (image.height() - 1) / 2.0) <= 4.0, qPrintable(id));
        const QByteArray bytes(reinterpret_cast<const char*>(image.constBits()),
                               static_cast<qsizetype>(image.sizeInBytes()));
        QVERIFY2(!images.contains(bytes), qPrintable(QStringLiteral("icon for %1 duplicates another").arg(id)));
        images.append(bytes);
    }
    QVERIFY(fc::actionIcons::iconForActionId(QStringLiteral("no-such-action")).isNull());

    // The built-in default toolbar is the only toolbar whose popup-menu
    // entry used to collide with the legacy hidden "Main" toolbar; it now
    // carries its own distinct name.
    const QList<fc::ToolbarDef> defaults = fc::ToolbarDefinitions::defaultMainToolbar();
    QCOMPARE(defaults.size(), 1);
    QCOMPARE(defaults.first().name, QStringLiteral("Main Toolbar"));
}

void PanelWidgetTest::newTabButtonMatchesTabBarHeight()
{
    fc::IconService icons;
    fc::PanelTabs tabs(&icons, nullptr);
    tabs.addTab(QDir::tempPath());
    // A large font makes the tab bar taller than the button, which is
    // where the old fixed-height button ended up parked at the bottom.
    QFont bigFont = tabs.font();
    bigFont.setPointSize(16);
    tabs.setFont(bigFont);
    tabs.resize(480, 240);
    tabs.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tabs));
    QCoreApplication::processEvents();
    QTest::qWait(50); // let the deferred "+" positioning run

    auto* tabWidget = tabs.findChild<QTabWidget*>();
    QVERIFY(tabWidget != nullptr);
    QTabBar* tabBar = tabWidget->tabBar();
    QVERIFY(tabBar != nullptr);
    auto* button = tabs.findChild<QToolButton*>();
    QVERIFY(button != nullptr);

    QVERIFY(tabBar->height() >= button->height());
    // Vertically centered on the tab bar (in window coordinates), not
    // flush with its bottom edge.
    const QPoint buttonCenter = button->mapTo(&tabs, button->rect().center());
    const QPoint tabBarCenter = tabBar->mapTo(&tabs, tabBar->rect().center());
    const QString geometryInfo =
        QStringLiteral("btnC=%1 barC=%2 btnY=%3 btnH=%4 barY=%5 barH=%6")
            .arg(buttonCenter.y())
            .arg(tabBarCenter.y())
            .arg(button->y())
            .arg(button->height())
            .arg(tabBar->y())
            .arg(tabBar->height());
    QVERIFY2(qAbs(buttonCenter.y() - tabBarCenter.y()) <= 1, qPrintable(geometryInfo));
}

void PanelWidgetTest::newTabButtonHidesOnTabOverflow()
{
    // The "+" sits right after the last tab; when the tabs overflow the
    // bar it hides instead of spilling outside the pane (Ctrl+T remains).
    fc::IconService icons;
    fc::PanelTabs tabs(&icons);
    tabs.resize(180, 160); // 160: tab bar + panel minimums fit
    tabs.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tabs));
    for (int i = 0; i < 5; ++i)
    {
        tabs.addTab(QDir::tempPath() + QStringLiteral("/a-long-folder-name-%1").arg(i));
    }
    QTest::qWait(200);

    QToolButton* button = nullptr;
    for (QToolButton* candidate : tabs.findChildren<QToolButton*>())
    {
        if (candidate->accessibleName() == QStringLiteral("New Tab"))
        {
            button = candidate;
        }
    }
    QVERIFY(button != nullptr);
    QVERIFY(!button->isVisible());

    // Overflow must offer reachable scroll buttons: Qt's tab-bar scroll
    // buttons ("Scroll Left/Right", parented to the tab bar itself),
    // enlarged by our stylesheet to a comfortable hit area - the same
    // native one-tab-per-click scrolling Double Commander relies on.
    auto* tabWidget = tabs.findChild<QTabWidget*>();
    QVERIFY(tabWidget != nullptr);
    QTabBar* tabBar = tabWidget->tabBar();
    QVERIFY(tabBar != nullptr);
    bool anyScrollVisible = false;
    int maxScrollWidth = 0;
    for (QToolButton* candidate : tabBar->findChildren<QToolButton*>())
    {
        if (candidate->parentWidget() == tabBar
            && candidate->accessibleName().startsWith(QStringLiteral("Scroll")))
        {
            anyScrollVisible = anyScrollVisible || candidate->isVisible();
            maxScrollWidth = qMax(maxScrollWidth, candidate->width());
        }
    }
    QVERIFY(anyScrollVisible);
    QVERIFY2(maxScrollWidth >= 20,
             qPrintable(QStringLiteral("scroll button width=%1").arg(maxScrollWidth)));

    tabs.resize(1600, 160);
    QTRY_VERIFY_WITH_TIMEOUT(button->isVisible(), 5000);
}

void PanelWidgetTest::newTabButtonNeverCoversScrollArrows()
{
    // Regression: when the tabs overflowed and the last tab ended just
    // before the scroll buttons, the "+" button was placed right on top of
    // the right scroll arrow. Whenever "+" is visible it must never
    // intersect a visible scroll button at any pane width.
    fc::IconService icons;
    fc::PanelTabs tabs(&icons);
    tabs.resize(340, 160);
    tabs.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tabs));
    for (int i = 0; i < 4; ++i)
    {
        tabs.addTab(QDir::tempPath() + QStringLiteral("/folder-%1").arg(i));
    }
    QTest::qWait(150);

    auto* tabWidget = tabs.findChild<QTabWidget*>();
    QVERIFY(tabWidget != nullptr);
    QTabBar* tabBar = tabWidget->tabBar();
    QVERIFY(tabBar != nullptr);
    QToolButton* plus = nullptr;
    for (QToolButton* candidate : tabs.findChildren<QToolButton*>())
    {
        if (candidate->accessibleName() == QStringLiteral("New Tab"))
        {
            plus = candidate;
        }
    }
    QVERIFY(plus != nullptr);

    for (const int width : {200, 260, 320, 380, 440, 520})
    {
        tabs.resize(width, 160);
        QCoreApplication::processEvents();
        QTest::qWait(80);
        if (!plus->isVisible())
        {
            continue;
        }
        const QRect plusRect(plus->mapTo(&tabs, QPoint(0, 0)), plus->size());
        for (QToolButton* candidate : tabBar->findChildren<QToolButton*>())
        {
            if (candidate->parentWidget() != tabBar || !candidate->isVisible()
                || !candidate->accessibleName().startsWith(QStringLiteral("Scroll")))
            {
                continue;
            }
            const QRect scrollRect(candidate->mapTo(&tabs, QPoint(0, 0)), candidate->size());
            const QString info = QStringLiteral("width=%1 plus=(%2,%3 %4x%5) scroll=(%6,%7 %8x%9)")
                                     .arg(width)
                                     .arg(plusRect.x())
                                     .arg(plusRect.y())
                                     .arg(plusRect.width())
                                     .arg(plusRect.height())
                                     .arg(scrollRect.x())
                                     .arg(scrollRect.y())
                                     .arg(scrollRect.width())
                                     .arg(scrollRect.height());
            QVERIFY2(!plusRect.intersects(scrollRect), qPrintable(info));
        }
    }
}

void PanelWidgetTest::driveComboInHeaderLeftOfTree()
{
    // The drive combo lives in each panel's own header row, immediately
    // left of the Directory Tree button; there is no separate drive
    // strip above the tabs and no Root directory button anywhere.
    fc::IconService icons;
    fc::PanelTabs tabs(&icons);
    tabs.resize(900, 450);
    tabs.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tabs));
    tabs.addTab(QDir::tempPath());
    QTest::qWait(50);

    fc::PanelWidget* panel = tabs.currentPanel();
    QVERIFY(panel != nullptr);
    QComboBox* combo = panel->driveComboWidget();
    QVERIFY(combo != nullptr);
    QVERIFY(combo->isVisible());
    QVERIFY(panel->isAncestorOf(combo)); // stays in its own panel header

    QToolButton* treeButton = nullptr;
    for (QToolButton* candidate : panel->findChildren<QToolButton*>())
    {
        if (candidate->accessibleName() == QStringLiteral("Directory Tree"))
        {
            treeButton = candidate;
        }
    }
    QVERIFY(treeButton != nullptr);
    const QPoint comboPos = combo->mapTo(panel, QPoint(0, 0));
    const QPoint treePos = treeButton->mapTo(panel, QPoint(0, 0));
    QVERIFY2(comboPos.x() < treePos.x(),
             qPrintable(QStringLiteral("comboX=%1 treeX=%2").arg(comboPos.x()).arg(treePos.x())));
    QVERIFY(qAbs(comboPos.y() - treePos.y()) < combo->height()); // same header row

    for (QToolButton* candidate : tabs.findChildren<QToolButton*>())
    {
        QVERIFY(candidate->accessibleName() != QStringLiteral("Root directory"));
    }

    tabs.addTab(QDir::tempPath());
    QTest::qWait(50);
    fc::PanelWidget* secondPanel = tabs.currentPanel();
    QVERIFY(secondPanel != nullptr);
    QVERIFY(secondPanel != panel);
    QComboBox* secondCombo = secondPanel->driveComboWidget();
    QVERIFY(secondCombo != nullptr);
    QVERIFY(secondCombo->isVisible());
    QVERIFY(secondPanel->isAncestorOf(secondCombo));
    QVERIFY(!combo->isVisible()); // first tab's page is hidden now
}

void PanelWidgetTest::topRuleSpansCentralWidth()
{
    // One continuous 1px separator line under the top toolbars, spanning
    // the whole central width; both panes' tab bars start below it.
    fc::MainWindow window;
    window.resize(1200, 700);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QTest::qWait(50);

    QWidget* rule = window.findChild<QWidget*>(QStringLiteral("fcTopRule"));
    QVERIFY(rule != nullptr);
    QVERIFY(rule->isVisible());
    QCOMPARE(rule->height(), 1);
    QCOMPARE(rule->width(), window.centralWidget()->width());

    const int ruleBottom = rule->mapTo(&window, QPoint(0, 0)).y() + rule->height();
    const QList<fc::PanelTabs*> panes = window.findChildren<fc::PanelTabs*>();
    QVERIFY(panes.size() >= 2);
    for (fc::PanelTabs* pane : panes)
    {
        QVERIFY(pane->mapTo(&window, QPoint(0, 0)).y() >= ruleBottom);
        auto* tabWidget = pane->findChild<QTabWidget*>();
        QVERIFY(tabWidget != nullptr);
        QVERIFY(tabWidget->tabBar()->mapTo(&window, QPoint(0, 0)).y() >= ruleBottom);
    }
}

void PanelWidgetTest::tabBarTopEdgeErasedOutsideTabs()
{
    // The strip is custom painted: there are no native close buttons, and no
    // style frame line survives outside the tab on the empty stretch to the right.
    fc::IconService icons;
    fc::PanelTabs tabs(&icons);
    tabs.resize(800, 400);
    tabs.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tabs));
    tabs.addTab(QDir::tempPath());
    QTest::qWait(100);

    auto* tabWidget = tabs.findChild<QTabWidget*>();
    QVERIFY(tabWidget != nullptr);
    QTabBar* bar = tabWidget->tabBar();
    QVERIFY(bar != nullptr);
    for (QWidget* child : bar->findChildren<QWidget*>())
    {
        if (child->parentWidget() == bar)
        {
            QVERIFY(QString::fromLatin1(child->metaObject()->className()) != QStringLiteral("CloseButton"));
        }
    }
    QVERIFY(bar->tabRect(0).isValid());
    const QImage image = bar->grab().toImage();
    QVERIFY(!image.isNull());
    const int edge = bar->tabRect(0).right() + 3;
    for (int y = 0; y < 4 && y < image.height(); ++y)
    {
        const QColor reference = image.pixelColor(image.width() - 1, y);
        for (int x = edge; x < image.width(); ++x)
        {
            QVERIFY2(image.pixelColor(x, y) == reference,
                     qPrintable(QStringLiteral("row %1: stray pixel at x=%2").arg(y).arg(x)));
        }
    }
}

void PanelWidgetTest::inactivePaneTabsAreGray()
{
    // The active pane's current tab carries the accent line (palette Highlight,
    // which follows the Settings accent color); the inactive pane uses a
    // neutral line instead. The tab shape itself is painted by PanelTabBar.
    const QPalette previousPalette = QApplication::palette();
    QPalette pal = previousPalette;
    const QColor accent(QStringLiteral("#d2691e"));
    pal.setColor(QPalette::Highlight, accent);
    pal.setColor(QPalette::HighlightedText, Qt::white);
    QApplication::setPalette(pal);
    QScopeGuard restorePalette([previousPalette] { QApplication::setPalette(previousPalette); });

    fc::IconService icons;
    fc::PanelTabs tabs(&icons);
    tabs.resize(600, 300);
    tabs.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tabs));
    tabs.addTab(QDir::tempPath());
    QTest::qWait(100);

    auto* tabWidget = tabs.findChild<QTabWidget*>();
    QVERIFY(tabWidget != nullptr);
    const QString activeStyle = tabWidget->styleSheet();
    QVERIFY(activeStyle.contains(QStringLiteral("QTabWidget::pane { border: none; }")));
    QVERIFY(!activeStyle.contains(QStringLiteral("QTabBar::tab")));
    QTabBar* bar = tabWidget->tabBar();
    QVERIFY(bar != nullptr);
    QVERIFY(bar->tabRect(0).isValid());

    const auto accentPixelCount = [bar](const QColor& wanted) {
        const QImage image = bar->grab().toImage();
        const QRect r = bar->tabRect(0);
        int count = 0;
        for (int y = r.top(); y < r.top() + 3 && y < image.height(); ++y)
        {
            for (int x = r.left() + 8; x < r.right() - 8 && x < image.width(); ++x)
            {
                if (image.pixelColor(x, y) == wanted)
                {
                    ++count;
                }
            }
        }
        return count;
    };
    QVERIFY2(accentPixelCount(accent) > 20, "active pane tab must show the accent line");
    QCOMPARE(accentPixelCount(QApplication::palette().color(QPalette::WindowText)), 0);

    tabs.setPaneActive(false);
    QTest::qWait(30);
    QCOMPARE(accentPixelCount(accent), 0);

    tabs.setPaneActive(true);
    QTest::qWait(30);
    QVERIFY(accentPixelCount(accent) > 20);
}

static void checkColumnVisibilityToggle()
{
    fc::IconService icons;
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    {
        QFile file(QDir(tempDir.path()).filePath(QStringLiteral("a.txt")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("x") == 1);
    }

    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    panel.navigateTo(tempDir.path());
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 2, 5000); // ".." + a.txt

    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    QHeaderView* header = table->horizontalHeader();
    QVERIFY(header->isSectionHidden(fc::FileTableModel::OwnerColumn)); // Default profile

    panel.toggleColumnVisibility(fc::FileTableModel::OwnerColumn);
    QVERIFY(!header->isSectionHidden(fc::FileTableModel::OwnerColumn));

    panel.toggleColumnVisibility(fc::FileTableModel::OwnerColumn);
    QVERIFY(header->isSectionHidden(fc::FileTableModel::OwnerColumn));
}

void PanelWidgetTest::columnVisibilityToggle()
{
    withTemporaryPanelProfile(checkColumnVisibilityToggle);
}

void PanelWidgetTest::newTabButtonExternalAlignsWithStripColumn()
{
    // Mirror MainWindow's left-pane wiring: PanelTabs plus a 32px
    // middle-strip column in a container, with the "+" button placed
    // externally over the strip column instead of reserving an empty
    // column inside the pane.
    fc::IconService icons;
    QWidget container;
    auto* layout = new QHBoxLayout(&container);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* tabs = new fc::PanelTabs(&icons, &container);
    layout->addWidget(tabs, 1);
    auto* strip = new QWidget(&container);
    strip->setObjectName(QStringLiteral("middleBarHost"));
    strip->setFixedWidth(40);
    auto* stripLayout = new QVBoxLayout(strip);
    stripLayout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(strip);

    tabs->addTab(QDir::tempPath());
    tabs->setNewTabButtonExternal(&container, 40, stripLayout);
    container.resize(480, 240);
    container.show();
    QVERIFY(QTest::qWaitForWindowExposed(&container));
    QCoreApplication::processEvents();
    QTest::qWait(50); // let the deferred "+" positioning run

    QToolButton* button = nullptr;
    for (QToolButton* candidate : container.findChildren<QToolButton*>())
    {
        if (candidate->accessibleName() == QStringLiteral("New Tab"))
        {
            button = candidate;
            break;
        }
    }
    QVERIFY(button != nullptr);
    QCOMPARE(button->parentWidget(), &container);

    auto* tabWidget = tabs->findChild<QTabWidget*>();
    QVERIFY(tabWidget != nullptr);
    // No reserved empty column inside the pane anymore: the tab
    // widget extends all the way to the strip.
    QCOMPARE(tabWidget->width(), tabs->width());

    // "+" centered exactly over the strip column (the vertical line
    // of the middle-bar buttons below it), vertically centered on
    // the tab bar.
    const int buttonCenterX = button->mapTo(&container, button->rect().center()).x();
    const int stripCenterX = strip->x() + strip->width() / 2;
    QVERIFY2(qAbs(buttonCenterX - stripCenterX) <= 1,
             qPrintable(QStringLiteral("btnC=%1 stripC=%2").arg(buttonCenterX).arg(stripCenterX)));
    auto* tabBar = tabWidget->tabBar();
    QVERIFY(tabBar != nullptr);
    const int buttonCenterY = button->mapTo(&container, button->rect().center()).y();
    const int tabBarCenterY = tabBar->mapTo(&container, tabBar->rect().center()).y();
    QVERIFY(qAbs(buttonCenterY - tabBarCenterY) <= 1);
    // The strip layout is offset by the tab bar height so the first
    // strip button starts below "+", not behind it.
    const int tabBarBottomInStrip =
        tabBar->mapTo(&container, QPoint(0, tabBar->height())).y() - strip->y();
    const int buttonBottomInStrip =
        button->mapTo(&container, button->rect().bottomLeft()).y() - strip->y();
    // Strip offset clears both the tab bar and the "+" button itself
    // (the button can be taller than the tab bar at small fonts).
    QVERIFY2(stripLayout->contentsMargins().top() >= tabBarBottomInStrip
                 && stripLayout->contentsMargins().top() > buttonBottomInStrip,
             qPrintable(QStringLiteral("margin=%1 tabBarBottom=%2 btnBottom=%3")
                            .arg(stripLayout->contentsMargins().top())
                            .arg(tabBarBottomInStrip)
                            .arg(buttonBottomInStrip)));

    // Flush-right external mode (stacked panels / strip hidden): the
    // button's right edge ends at the pane's right edge (the strip's
    // left edge), with no reserved column either.
    tabs->setNewTabButtonExternal(&container, 0, stripLayout);
    QCoreApplication::processEvents();
    QTest::qWait(50);
    const QRect buttonRectInContainer(
        button->mapTo(&container, button->rect().topLeft()), button->size());
    // Flush-external now places the button after the last tab (like internal).
    const QTabBar* flushBar = tabWidget->tabBar();
    const QRect lastTabRect = flushBar->tabRect(flushBar->count() - 1);
    const QPoint lastRightInContainer = flushBar->mapTo(&container, QPoint(lastTabRect.right(), 0));
    QCOMPARE(buttonRectInContainer.left(), lastRightInContainer.x() + 6);
    QVERIFY(button->isVisible());
    QCOMPARE(tabWidget->width(), tabs->width());
    QCOMPARE(stripLayout->contentsMargins().top(), 0);

    // Back to internal placement: button returns into the pane and the
    // tab widget spans the full width (no reserved column anymore).
    tabs->setNewTabButtonExternal(nullptr, 0, stripLayout);
    QCoreApplication::processEvents();
    QTest::qWait(50);
    QCOMPARE(button->parentWidget(), tabs);
    QCOMPARE(stripLayout->contentsMargins().top(), 0);
    QCOMPARE(tabWidget->width(), tabs->width());
}

void PanelWidgetTest::newTabButtonFollowsPaneVisibility()
{
    // The external "+" is a child of the middle-strip container, not of the
    // pane: hiding the pane (Quick View) or the tab header must hide it too.
    fc::IconService icons;
    QWidget container;
    auto* layout = new QHBoxLayout(&container);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* tabs = new fc::PanelTabs(&icons, &container);
    layout->addWidget(tabs, 1);
    tabs->addTab(QDir::tempPath());
    tabs->setNewTabButtonExternal(&container, 0, nullptr);
    container.resize(480, 240);
    container.show();
    QVERIFY(QTest::qWaitForWindowExposed(&container));

    QToolButton* button = nullptr;
    for (QToolButton* candidate : container.findChildren<QToolButton*>())
    {
        if (candidate->accessibleName() == QStringLiteral("New Tab"))
        {
            button = candidate;
            break;
        }
    }
    QVERIFY(button != nullptr);
    QTRY_VERIFY(button->isVisible());

    // Hidden pane (Quick View replaces it with the viewer).
    tabs->hide();
    QTRY_VERIFY(!button->isVisible());

    // Restored pane: the deferred Show repositioning brings it back.
    tabs->show();
    QTRY_VERIFY(button->isVisible());

    // "Show tab header" off/on: no tab row, no "+".
    tabs->setTabHeaderVisible(false);
    QTRY_VERIFY(!button->isVisible());
    tabs->setTabHeaderVisible(true);
    QTRY_VERIFY(button->isVisible());
}

void PanelWidgetTest::contextMenuCustomItemsMatchAndExpand()
{
    auto makeItem = [](const QString& name, const QString& appliesTo, bool enabled = true) {
        fc::ContextMenuCustomItem item;
        item.name = name;
        item.command = QStringLiteral("tool.exe");
        item.appliesTo = appliesTo;
        item.enabled = enabled;
        return item;
    };
    const QList<fc::ContextMenuCustomItem> items = {
        makeItem(QStringLiteral("Any"), QStringLiteral("any")),
        makeItem(QStringLiteral("Files"), QStringLiteral("files")),
        makeItem(QStringLiteral("Folders"), QStringLiteral("folders")),
        makeItem(QStringLiteral("Background"), QStringLiteral("background")),
        makeItem(QStringLiteral("Disabled"), QStringLiteral("any"), false),
    };
    const QString dir = QDir::tempPath();
    const QString file = dir + QStringLiteral("/fc_cm_test_file.txt");
    {
        QFile created(file);
        QVERIFY(created.open(QIODevice::WriteOnly));
    }

    const auto namesOf = [](const QList<fc::ContextMenuCustomItem>& list) {
        QStringList names;
        for (const fc::ContextMenuCustomItem& item : list)
        {
            names.append(item.name);
        }
        return names;
    };

    QCOMPARE(namesOf(fc::matchingContextMenuItems(items, {file}, dir)),
             QStringList({QStringLiteral("Any"), QStringLiteral("Files")}));
    QCOMPARE(namesOf(fc::matchingContextMenuItems(items, {dir}, dir)),
             QStringList({QStringLiteral("Any"), QStringLiteral("Folders")}));
    QCOMPARE(namesOf(fc::matchingContextMenuItems(items, {}, dir)),
             QStringList({QStringLiteral("Any"), QStringLiteral("Background")}));
    QCOMPARE(namesOf(fc::matchingContextMenuItems(items, {file, dir}, dir)),
             QStringList({QStringLiteral("Any"), QStringLiteral("Files"), QStringLiteral("Folders")}));
    QFile::remove(file);

    // Placeholder expansion (single pass; unknown tokens pass through).
    const QString expanded = fc::expandContextMenuPlaceholders(
        QStringLiteral("%p|%t|%d|%f|%n|%%|%x"), QStringLiteral("C:/active"), QStringLiteral("D:/other"),
        {QStringLiteral("C:/active/a.txt"), QStringLiteral("C:/active/b.txt")}, QStringLiteral("C:/active"));
    QCOMPARE(expanded,
             QStringLiteral("C:/active|D:/other|C:/active|C:/active/a.txt|"
                            "\"C:/active/a.txt\" \"C:/active/b.txt\"|%|%x"));
    // Background clicks substitute the directory for %f/%n.
    const QString background = fc::expandContextMenuPlaceholders(
        QStringLiteral("%f|%n"), QStringLiteral("C:/active"), QString(), {}, QStringLiteral("C:/active"));
    QCOMPARE(background, QStringLiteral("C:/active|\"C:/active\""));
}

void PanelWidgetTest::actionIconOverridesRoundtrip()
{
    fc::Settings::instance().initialize();
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::red);
    const QString pngPath = temp.path() + QStringLiteral("/custom.png");
    QVERIFY(image.save(pngPath, "PNG"));

    fc::actionIcons::IconOverrides overrides;
    overrides.insert(QStringLiteral("back"), fc::actionIcons::IconOverride{pngPath, 0});
    fc::actionIcons::saveIconOverrides(overrides);

    const fc::actionIcons::IconOverrides loaded = fc::actionIcons::loadIconOverrides();
    QVERIFY(loaded.contains(QStringLiteral("back")));
    QCOMPARE(loaded.value(QStringLiteral("back")).path, pngPath);
    QCOMPARE(loaded.value(QStringLiteral("back")).index, 0);

    // Resolved icon prefers the override; other actions keep built-ins.
    QVERIFY(!fc::actionIcons::resolvedActionIcon(QStringLiteral("back")).isNull());
    QVERIFY(!fc::actionIcons::resolvedActionIcon(QStringLiteral("forward")).isNull());

    fc::actionIcons::saveIconOverrides({});
    QVERIFY(fc::actionIcons::loadIconOverrides().isEmpty());
}

void PanelWidgetTest::tcBarImportExportRoundtrip()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString barPath = temp.path() + QStringLiteral("/test.BAR");
    {
        QFile file(barPath);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
        file.write("[Buttonbar]\n"
                   "Buttoncount=4\n"
                   "button1=wcmicons.dll,62\n"
                   "cmd1=cm_Copy\n"
                   "button2=C:\\Tools\\mytool.exe,3\n"
                   "cmd2=C:\\Tools\\mytool.exe\n"
                   "param2=--flag \"%P\"\n"
                   "button3=\n"
                   "cmd3=\n"
                   "button4=wcmicons.dll,64\n"
                   "cmd4=cm_Delete\n");
    }

    const fc::TcBarImportResult imported = fc::importTcBarFile(barPath);
    QCOMPARE(imported.toolbars.size(), 1);
    const fc::ToolbarDef& bar = imported.toolbars.first();
    QCOMPARE(bar.buttons.size(), 4);
    QCOMPARE(bar.buttons.at(0).type, fc::ToolbarButtonType::Action);
    QCOMPARE(bar.buttons.at(0).id, QStringLiteral("copy"));
    QCOMPARE(bar.buttons.at(1).type, fc::ToolbarButtonType::Program);
    QCOMPARE(bar.buttons.at(1).command, QStringLiteral("C:\\Tools\\mytool.exe"));
    QCOMPARE(bar.buttons.at(2).type, fc::ToolbarButtonType::Separator);
    QCOMPARE(bar.buttons.at(3).type, fc::ToolbarButtonType::Action);
    QCOMPARE(bar.buttons.at(3).id, QStringLiteral("delete"));

    const QString exportPath = temp.path() + QStringLiteral("/export.BAR");
    QString error;
    QVERIFY2(fc::exportTcBarFile(imported.toolbars, exportPath, &error), qPrintable(error));
    const fc::TcBarImportResult roundTripped = fc::importTcBarFile(exportPath);
    QCOMPARE(roundTripped.toolbars.size(), 1);
    QCOMPARE(roundTripped.toolbars.first().buttons.size(), 4);
    QCOMPARE(roundTripped.toolbars.first().buttons.at(0).id, QStringLiteral("copy"));
    QCOMPARE(roundTripped.toolbars.first().buttons.at(3).id, QStringLiteral("delete"));
}

void PanelWidgetTest::dcBarImportExportRoundtrip()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString barPath = temp.path() + QStringLiteral("/test.toolbar");
    {
        QFile file(barPath);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
        file.write("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                   "<configuration>\n"
                   "  <Toolbars><MainToolbar><Row>\n"
                   "    <Command><ID>{11111111-1111-1111-1111-111111111111}</ID>"
                   "<Icon>C:/icons/copy.ico,2</Icon><Hint>Copy files</Hint>"
                   "<Command>cm_Copy</Command><Param>%p</Param></Command>\n"
                   "    <Program><Text>Tool</Text><Command>C:\\Tools\\mytool.exe</Command>"
                   "<Params>--flag \"%P\"</Params><StartPath>C:\\Tools</StartPath></Program>\n"
                   "    <Separator><Style>2</Style></Separator>\n"
                   "    <Menu><Text>More</Text><MenuItems>\n"
                   "      <Command><Command>cm_Delete</Command></Command>\n"
                   "    </MenuItems></Menu>\n"
                   "    <Command><Command>cm_NoSuchCommand</Command></Command>\n"
                   "  </Row></MainToolbar></Toolbars>\n"
                   "</configuration>\n");
    }

    const fc::DcBarImportResult imported = fc::importDcToolbarFile(barPath);
    QCOMPARE(imported.toolbars.size(), 1);
    const fc::ToolbarDef& bar = imported.toolbars.first();
    QCOMPARE(bar.buttons.size(), 5);
    QCOMPARE(bar.buttons.at(0).type, fc::ToolbarButtonType::Action);
    QCOMPARE(bar.buttons.at(0).id, QStringLiteral("copy"));
    QCOMPARE(bar.buttons.at(0).parameters, QStringList{QStringLiteral("%p")});
    QCOMPARE(bar.buttons.at(0).iconPath, QStringLiteral("C:/icons/copy.ico"));
    QCOMPARE(bar.buttons.at(0).iconIndex, 2);
    QCOMPARE(bar.buttons.at(1).type, fc::ToolbarButtonType::Program);
    QCOMPARE(bar.buttons.at(1).command, QStringLiteral("C:\\Tools\\mytool.exe"));
    QCOMPARE(bar.buttons.at(1).arguments, QStringList({QStringLiteral("--flag"), QStringLiteral("%P")}));
    QCOMPARE(bar.buttons.at(1).workingDirectory, QStringLiteral("C:\\Tools"));
    QCOMPARE(bar.buttons.at(2).type, fc::ToolbarButtonType::Separator);
    QCOMPARE(bar.buttons.at(2).separatorStyle, 2);
    QCOMPARE(bar.buttons.at(3).type, fc::ToolbarButtonType::Submenu);
    QCOMPARE(bar.buttons.at(3).children.size(), 1);
    QCOMPARE(bar.buttons.at(3).children.first().id, QStringLiteral("delete"));
    QCOMPARE(bar.buttons.at(4).command, QStringLiteral("???: cm_NoSuchCommand"));
    QVERIFY(!imported.warnings.isEmpty());

    const QString exportPath = temp.path() + QStringLiteral("/export.toolbar");
    QString error;
    QVERIFY2(fc::exportDcToolbarFile(imported.toolbars, exportPath, &error), qPrintable(error));

    QString exportedXml;
    {
        QFile file(exportPath);
        QVERIFY(file.open(QIODevice::ReadOnly));
        exportedXml = QString::fromUtf8(file.readAll());
    }
    QVERIFY(exportedXml.contains(QStringLiteral("<MainToolbar>")));
    QVERIFY(exportedXml.contains(QStringLiteral("<Command>cm_Copy</Command>")));
    QVERIFY(exportedXml.contains(QStringLiteral("<Style>2</Style>")));

    const fc::DcBarImportResult roundTripped = fc::importDcToolbarFile(exportPath);
    QCOMPARE(roundTripped.toolbars.size(), 1);
    QCOMPARE(roundTripped.toolbars.first().buttons.size(), 5);
    QCOMPARE(roundTripped.toolbars.first().buttons.at(0).id, QStringLiteral("copy"));
    QCOMPARE(roundTripped.toolbars.first().buttons.at(3).children.first().id, QStringLiteral("delete"));
    QCOMPARE(roundTripped.toolbars.first().buttons.at(4).command, QStringLiteral("???: cm_NoSuchCommand"));
}

void PanelWidgetTest::toolbarRelativePathsResolve()
{
    const QString baseDir = QFileInfo(fc::ToolbarDefinitions::filePath()).absolutePath();
    const QString relDir = baseDir + QStringLiteral("/fc-test-rel");
    QVERIFY(QDir().mkpath(relDir));
    const QString iconPath = relDir + QStringLiteral("/icon.png");
    {
        QImage image(4, 4, QImage::Format_RGB32);
        image.fill(Qt::green);
        QVERIFY(image.save(iconPath, "PNG"));
    }

    QCOMPARE(fc::ToolbarHost::resolvedToolbarPath(QStringLiteral("fc-test-rel/icon.png")),
             QDir::cleanPath(iconPath));
    QCOMPARE(fc::ToolbarHost::resolvedToolbarPath(iconPath), iconPath);
    QCOMPARE(fc::ToolbarHost::resolvedToolbarPath(QStringLiteral("%p/tool.exe")),
             QStringLiteral("%p/tool.exe"));
    QCOMPARE(fc::ToolbarHost::resolvedToolbarPath(QStringLiteral("fc-test-rel/missing.png")),
             QStringLiteral("fc-test-rel/missing.png"));
    QCOMPARE(fc::ToolbarHost::resolvedToolbarPath(QString()), QString());

    QDir(relDir).removeRecursively();
}

void PanelWidgetTest::middleBarHostShowsButtons()
{
    // Mirror MainWindow's wiring: a middle host widget + box layout handed
    // to ToolbarHost via setMiddleBarHost().
    QMainWindow window;
    auto* middleHost = new QWidget(&window);
    middleHost->setObjectName(QStringLiteral("middleHost"));
    auto* middleLayout = new QBoxLayout(QBoxLayout::LeftToRight, middleHost);
    window.setCentralWidget(middleHost);

    QAction original(QStringLiteral("Middle Test Action"), &window);
    bool triggered = false;
    connect(&original, &QAction::triggered, &window, [&triggered] { triggered = true; });
    QSignalSpy spy(&original, &QAction::triggered);
    QVERIFY(spy.isValid());

    fc::ToolbarHost host(&window);
    host.setActions({{QStringLiteral("testMiddleAction"), &original}});
    host.setMiddleBarHost(middleHost, middleLayout);
    host.setMiddleBarHorizontal(false);

    fc::ToolbarDef def;
    def.name = QStringLiteral("Middle Test");
    def.position = QStringLiteral("middle");
    fc::ToolbarButtonDef button;
    button.type = fc::ToolbarButtonType::Action;
    button.id = QStringLiteral("testMiddleAction");
    def.buttons.append(button);

    host.rebuild(&window, QList<fc::ToolbarDef>{def}, 24);
    window.resize(800, 600);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QVERIFY(middleHost->isVisible());

    QToolBar* toolbar = middleHost->findChild<QToolBar*>();
    QVERIFY(toolbar != nullptr);
    QCOMPARE(toolbar->actions().size(), 1);
    QWidget* widget = toolbar->widgetForAction(toolbar->actions().first());
    QVERIFY(widget != nullptr);
    QTest::mouseClick(widget, Qt::LeftButton);
    QVERIFY(triggered);
    QCOMPARE(spy.count(), 1);
}

void PanelWidgetTest::middleBarButtonsVisibleInGutter()
{
    // Mirror MainWindow's gutter: a 32px middle host between two panes
    // in a horizontal splitter, wired via setMiddleBarHost() +
    // setMiddleBarHorizontal(false) (panels side by side). Unlike
    // middleBarHostShowsButtons the host is constrained to the real
    // gutter width, so clipped/squeezed buttons fail here.
    QMainWindow window;
    auto* splitter = new QSplitter(Qt::Horizontal, &window);
    auto* leftPane = new QWidget(splitter);
    auto* rightPane = new QWidget(splitter);
    auto* middleHost = new QWidget(splitter);
    middleHost->setObjectName(QStringLiteral("middleBarHost"));
    middleHost->setMinimumWidth(40);
    middleHost->setMinimumHeight(40);
    auto* middleLayout = new QBoxLayout(QBoxLayout::TopToBottom, middleHost);
    middleLayout->setContentsMargins(0, 0, 0, 0);
    middleLayout->setSpacing(0);
    splitter->addWidget(leftPane);
    splitter->addWidget(middleHost);
    splitter->addWidget(rightPane);
    splitter->setChildrenCollapsible(false);
    window.setCentralWidget(splitter);

    QHash<QString, QAction*> actions;
    for (int index = 0; index < 3; ++index)
    {
        auto* action = new QAction(QStringLiteral("Middle Gutter Action %1").arg(index + 1), &window);
        actions.insert(QStringLiteral("testMiddleAction%1").arg(index + 1), action);
    }

    fc::ToolbarHost host(&window);
    host.setActions(actions);
    host.setMiddleBarHost(middleHost, middleLayout);
    host.setMiddleBarHorizontal(false);

    fc::ToolbarDef def;
    def.name = QStringLiteral("Middle Bar");
    def.position = QStringLiteral("middle");
    for (int index = 0; index < 3; ++index)
    {
        fc::ToolbarButtonDef button;
        button.type = fc::ToolbarButtonType::Action;
        button.id = QStringLiteral("testMiddleAction%1").arg(index + 1);
        def.buttons.append(button);
    }

    host.rebuild(&window, QList<fc::ToolbarDef>{def}, 24);
    window.resize(800, 600);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    splitter->setSizes({380, 40, 380});
    QApplication::processEvents();

    QVERIFY(middleHost->isVisible());
    QCOMPARE(middleHost->width(), 32);
    QCOMPARE(middleLayout->direction(), QBoxLayout::TopToBottom);

    QToolBar* toolbar = middleHost->findChild<QToolBar*>();
    QVERIFY(toolbar != nullptr);
    QCOMPARE(toolbar->orientation(), Qt::Vertical);
    QCOMPARE(toolbar->actions().size(), 3);

    int previousTop = -1;
    for (QAction* action : toolbar->actions())
    {
        QWidget* widget = toolbar->widgetForAction(action);
        QVERIFY(widget != nullptr);
        QVERIFY(widget->isVisible());
        QVERIFY(widget->height() > 0);
        QVERIFY(widget->width() <= middleHost->width());
        const QRect inHost(widget->mapTo(middleHost, widget->rect().topLeft()), widget->size());
        QVERIFY(middleHost->rect().contains(inHost));
        QVERIFY(inHost.top() > previousTop);
        previousTop = inHost.top();
    }

    // The strip thickness is fixed: a wide setSizes (what a splitter
    // drag or a restored wide session state amounts to) must not
    // stretch the host into a wide empty column beside the panels,
    // and the buttons must stay inside it, hugging its left edge
    // under the tab "+" instead of drifting into the empty space.
    splitter->setSizes({200, 400, 200});
    QApplication::processEvents();
    QCOMPARE(middleHost->width(), 32);
    QCOMPARE(middleHost->maximumWidth(), 32);
    QVERIFY(toolbar->width() <= 40);
    for (QAction* action : toolbar->actions())
    {
        QWidget* widget = toolbar->widgetForAction(action);
        QVERIFY(widget != nullptr);
        const QRect inHost(widget->mapTo(middleHost, widget->rect().topLeft()), widget->size());
        QVERIFY(middleHost->rect().contains(inHost));
        QVERIFY(inHost.left() < 8);
    }
}

void PanelWidgetTest::middleBarThicknessFollowsOrientation()
{
    // Stacked panels (vertical splitter): the strip is horizontal and
    // its fixed thickness is the height. Switching the strip back to
    // vertical must move the fixed dimension to the width.
    QMainWindow window;
    auto* splitter = new QSplitter(Qt::Vertical, &window);
    auto* topPane = new QWidget(splitter);
    auto* bottomPane = new QWidget(splitter);
    auto* middleHost = new QWidget(splitter);
    middleHost->setObjectName(QStringLiteral("middleBarHost"));
    middleHost->setMinimumWidth(40);
    middleHost->setMinimumHeight(40);
    auto* middleLayout = new QBoxLayout(QBoxLayout::LeftToRight, middleHost);
    middleLayout->setContentsMargins(0, 0, 0, 0);
    middleLayout->setSpacing(0);
    splitter->addWidget(topPane);
    splitter->addWidget(middleHost);
    splitter->addWidget(bottomPane);
    splitter->setChildrenCollapsible(false);
    window.setCentralWidget(splitter);

    QHash<QString, QAction*> actions;
    for (int index = 0; index < 2; ++index)
    {
        auto* action = new QAction(QStringLiteral("Stacked Middle Action %1").arg(index + 1), &window);
        actions.insert(QStringLiteral("testStackedMiddleAction%1").arg(index + 1), action);
    }

    fc::ToolbarHost host(&window);
    host.setActions(actions);
    host.setMiddleBarHost(middleHost, middleLayout);
    host.setMiddleBarHorizontal(true);

    fc::ToolbarDef def;
    def.name = QStringLiteral("Middle Bar");
    def.position = QStringLiteral("middle");
    for (int index = 0; index < 2; ++index)
    {
        fc::ToolbarButtonDef button;
        button.type = fc::ToolbarButtonType::Action;
        button.id = QStringLiteral("testStackedMiddleAction%1").arg(index + 1);
        def.buttons.append(button);
    }

    host.rebuild(&window, QList<fc::ToolbarDef>{def}, 24);
    window.resize(800, 600);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    splitter->setSizes({280, 40, 280});
    QApplication::processEvents();

    QVERIFY(middleHost->isVisible());
    QCOMPARE(middleHost->height(), 32);
    QCOMPARE(middleHost->maximumHeight(), 32);
    QCOMPARE(middleLayout->direction(), QBoxLayout::LeftToRight);

    QToolBar* toolbar = middleHost->findChild<QToolBar*>();
    QVERIFY(toolbar != nullptr);
    QCOMPARE(toolbar->orientation(), Qt::Horizontal);
    int previousLeft = -1;
    for (QAction* action : toolbar->actions())
    {
        QWidget* widget = toolbar->widgetForAction(action);
        QVERIFY(widget != nullptr);
        QVERIFY(widget->isVisible());
        const QRect inHost(widget->mapTo(middleHost, widget->rect().topLeft()), widget->size());
        QVERIFY(middleHost->rect().contains(inHost));
        QVERIFY(inHost.left() > previousLeft);
        previousLeft = inHost.left();
    }

    // A wide setSizes attempt must not stretch the strip height.
    splitter->setSizes({200, 400, 200});
    QApplication::processEvents();
    QCOMPARE(middleHost->height(), 32);

    // Switching back to a vertical strip moves the fixed dimension
    // from height to width (and releases the height again).
    host.setMiddleBarHorizontal(false);
    QCOMPARE(middleHost->maximumWidth(), 32);
    QCOMPARE(middleHost->maximumHeight(), QWIDGETSIZE_MAX);
}

void PanelWidgetTest::functionKeysBarFollowsSettingAndMigration()
{
    withTemporaryPanelProfile([] {
        fc::Settings& settings = fc::Settings::instance();
        const QString key = QStringLiteral("toolbars/fKeyBar");
        const QVariant original = settings.value(key);
        const auto restoreKey = qScopeGuard([&settings, key, original] {
            if (original.isValid())
                settings.setValue(key, original);
            else
                settings.remove(key);
        });
        const QList<fc::ToolbarDef> defs;
        QMainWindow window;
        fc::ToolbarHost host(&window);
        const auto findFKeyBar = [&window]() -> QToolBar* {
            const QList<QToolBar*> bars = window.findChildren<QToolBar*>();
            for (QToolBar* bar : bars)
            {
                if (bar->objectName().startsWith(QStringLiteral("userToolbar_fkeys")))
                    return bar;
            }
            return nullptr;
        };

        settings.setValue(key, false);
        host.rebuild(&window, defs, 24);
        QVERIFY(findFKeyBar() == nullptr);

        settings.setValue(key, true);
        host.rebuild(&window, defs, 24);
        QToolBar* fBar = findFKeyBar();
        QVERIFY(fBar != nullptr);
        QCOMPARE(fBar->contextMenuPolicy(), Qt::CustomContextMenu);

        // Old built-in toggle / restoreState path: hiding the widget without
        // touching the key used to resurrect it on the next rebuild.
        fBar->hide();
        host.rebuild(&window, defs, 24);
        QVERIFY(findFKeyBar() == nullptr);
        QCOMPARE(settings.value(key, true).toBool(), false);

        // The bar's own context menu unchecks the key and hides the bar
        // after the deferred rebuild.
        settings.setValue(key, true);
        host.rebuild(&window, defs, 24);
        fBar = findFKeyBar();
        QVERIFY(fBar != nullptr);
        bool menuTriggered = false;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &timer, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (menu == nullptr)
                return;
            const QList<QAction*> actions = menu->actions();
            for (QAction* action : actions)
            {
                if (action->isCheckable())
                {
                    menuTriggered = action->isChecked();
                    action->trigger();
                    break;
                }
            }
            menu->close();
        });
        timer.start(0);
        fBar->customContextMenuRequested(QPoint(5, 5));
        QVERIFY(menuTriggered);
        QCOMPARE(settings.value(key, true).toBool(), false);
        QTRY_VERIFY(findFKeyBar() == nullptr);
    });
}

void PanelWidgetTest::hotPathsBarFollowsSettingAndMigration()
{
    withTemporaryPanelProfile([] {
        fc::Settings& settings = fc::Settings::instance();
        const QString key = QStringLiteral("toolbars/hotPathsBar");
        const QString bookmarksKey = QLatin1String(fc::settingsKey::navigationBookmarks);
        const QVariant originalKey = settings.value(key);
        const QVariant originalBookmarks = settings.value(bookmarksKey);
        const auto restoreSettings = qScopeGuard([&settings, key, bookmarksKey, originalKey,
                                                  originalBookmarks] {
            if (originalKey.isValid())
                settings.setValue(key, originalKey);
            else
                settings.remove(key);
            if (originalBookmarks.isValid())
                settings.setValue(bookmarksKey, originalBookmarks);
            else
                settings.remove(bookmarksKey);
        });
        settings.setValue(bookmarksKey, QStringList{QStringLiteral("C:/")});
        const QList<fc::ToolbarDef> defs;
        QMainWindow window;
        fc::ToolbarHost host(&window);
        const auto findHotBar = [&window]() -> QToolBar* {
            const QList<QToolBar*> bars = window.findChildren<QToolBar*>();
            for (QToolBar* bar : bars)
            {
                if (bar->objectName().startsWith(QStringLiteral("userToolbar_hotpaths")))
                    return bar;
            }
            return nullptr;
        };

        settings.setValue(key, QStringLiteral("top"));
        host.rebuild(&window, defs, 24);
        QToolBar* hotBar = findHotBar();
        QVERIFY(hotBar != nullptr);
        QCOMPARE(hotBar->contextMenuPolicy(), Qt::CustomContextMenu);

        hotBar->hide();
        host.rebuild(&window, defs, 24);
        QVERIFY(findHotBar() == nullptr);
        QCOMPARE(settings.value(key).toString(), QStringLiteral("off"));

        settings.setValue(key, QStringLiteral("off"));
        host.rebuild(&window, defs, 24);
        QVERIFY(findHotBar() == nullptr);
    });
}

void PanelWidgetTest::settingsDialogTracksExternalFKeyBarChange()
{
    withTemporaryPanelProfile([] {
        fc::Settings& settings = fc::Settings::instance();
        const QString key = QStringLiteral("toolbars/fKeyBar");
        const QVariant original = settings.value(key);
        const auto restoreKey = qScopeGuard([&settings, key, original] {
            if (original.isValid())
                settings.setValue(key, original);
            else
                settings.remove(key);
        });
        settings.setValue(key, true);
        fc::SettingsDialog dialog;
        QCheckBox* fKeyCheck = nullptr;
        const QList<QCheckBox*> checks = dialog.findChildren<QCheckBox*>();
        for (QCheckBox* check : checks)
        {
            if (check->text().startsWith(QStringLiteral("Show bottom function-key bar")))
            {
                fKeyCheck = check;
                break;
            }
        }
        QVERIFY(fKeyCheck != nullptr);
        QVERIFY(fKeyCheck->isChecked());

        // Simulate hiding the bar from another window/context menu while this
        // non-modal dialog is open; the checkbox must follow the setting.
        settings.setValue(key, false);
        QVERIFY(!fKeyCheck->isChecked());

        // Saving from the dialog must not restore the stale checked state.
        QDialogButtonBox* box = dialog.findChild<QDialogButtonBox*>();
        QVERIFY(box != nullptr);
        QPushButton* okButton = box->button(QDialogButtonBox::Ok);
        QVERIFY(okButton != nullptr);
        okButton->click();
        QCOMPARE(settings.value(key, true).toBool(), false);
    });
}

void PanelWidgetTest::windowTitleAlwaysShowsMonitorSuffix()
{
    withTemporaryPanelProfile([] {
        fc::Settings& settings = fc::Settings::instance();
        const QHash<QString, QVariant> original = snapshotMonitorSettings(settings);
        const auto restore = qScopeGuard([&settings, original] { restoreMonitorSettings(settings, original); });
        for (const QString& key : monitorSettingKeys())
        {
            settings.remove(key);
        }
        for (const QString& key : legacyMonitorSettingKeys())
        {
            settings.remove(key);
        }
        // Legacy placement/mode keys must be ignored: metrics always appear
        // in the window title.
        settings.setValue(QStringLiteral("monitor/position"), QStringLiteral("bottom"));
        settings.setValue(QStringLiteral("monitor/cpuMode"), QStringLiteral("graph"));

        fc::MainWindow window;
        // Before the window is shown/activated no sample has been taken, so
        // the title carries no metric suffix.
        QVERIFY2(!window.windowTitle().contains(QStringLiteral(" · ")), qPrintable(window.windowTitle()));
        auto* monitor = window.findChild<fc::SystemMonitor*>();
        QVERIFY(monitor != nullptr);
        const fc::win::SystemMetricsSample sample = fixedMonitorSample();
        monitor->setSampleProvider([sample] { return sample; });

        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTest::qWait(50);

        // Showing/activating takes an immediate sample and appends the
        // enabled metrics (in order) to the window title.
        QString title = window.windowTitle();
        QVERIFY2(title.contains(QStringLiteral("CPU 23%")), qPrintable(title));
        QVERIFY2(title.contains(QStringLiteral("RAM 4.0 used / 12.0 free GB (25%)")), qPrintable(title));
        QVERIFY2(title.contains(QStringLiteral("GPU 7%")), qPrintable(title));
        QVERIFY(title.contains(QStringLiteral(" · ")));
        QVERIFY(title.indexOf(QStringLiteral("CPU")) < title.indexOf(QStringLiteral("RAM")));
        QVERIFY(title.indexOf(QStringLiteral("RAM")) < title.indexOf(QStringLiteral("GPU")));

        // Runtime order and enable changes update the suffix immediately.
        settings.setValue(QStringLiteral("monitor/order"), QStringLiteral("gpu,cpu,ram"));
        settings.setValue(QStringLiteral("monitor/ramEnabled"), false);
        QCoreApplication::processEvents();
        title = window.windowTitle();
        QVERIFY2(!title.contains(QStringLiteral("RAM")), qPrintable(title));
        QVERIFY2(title.contains(QStringLiteral("GPU 7%")), qPrintable(title));
        QVERIFY(title.indexOf(QStringLiteral("GPU")) < title.indexOf(QStringLiteral("CPU")));

        // Disabling every metric removes the suffix but keeps the base title.
        settings.setValue(QStringLiteral("monitor/cpuEnabled"), false);
        settings.setValue(QStringLiteral("monitor/gpuEnabled"), false);
        QCoreApplication::processEvents();
        title = window.windowTitle();
        QVERIFY2(!title.contains(QStringLiteral(" · ")), qPrintable(title));
        QVERIFY2(!title.contains(QStringLiteral("CPU ")), qPrintable(title));
        QVERIFY2(title.contains(QStringLiteral("FileCommander")), qPrintable(title));

        // Re-enabling restores the suffix.
        settings.setValue(QStringLiteral("monitor/order"), QStringLiteral("cpu,ram,gpu"));
        settings.setValue(QStringLiteral("monitor/cpuEnabled"), true);
        settings.setValue(QStringLiteral("monitor/ramEnabled"), true);
        settings.setValue(QStringLiteral("monitor/gpuEnabled"), true);
        QCoreApplication::processEvents();
        title = window.windowTitle();
        QVERIFY2(title.contains(QStringLiteral("CPU 23%")), qPrintable(title));
        QVERIFY2(title.contains(QStringLiteral("RAM 4.0 used / 12.0 free GB (25%)")), qPrintable(title));
        QVERIFY2(title.contains(QStringLiteral("GPU 7%")), qPrintable(title));

        // Compact mode must not remove the title suffix.
        QAction* compactAction = nullptr;
        for (QAction* action : window.findChildren<QAction*>())
        {
            if (action->text() == QStringLiteral("Compact Mode"))
            {
                compactAction = action;
                break;
            }
        }
        QVERIFY(compactAction != nullptr);
        compactAction->trigger();
        QCoreApplication::processEvents();
        QVERIFY2(window.windowTitle().contains(QStringLiteral("CPU 23%")), qPrintable(window.windowTitle()));
        compactAction->trigger();
        QCoreApplication::processEvents();
        QVERIFY2(window.windowTitle().contains(QStringLiteral("CPU 23%")), qPrintable(window.windowTitle()));

        // Hiding the window stops the monitor timer; showing it again resumes
        // sampling and keeps the suffix in the title.
        auto* monitorTimer = monitor->findChild<QTimer*>();
        QVERIFY(monitorTimer != nullptr);
        QVERIFY(monitorTimer->isActive());
        window.hide();
        QCoreApplication::processEvents();
        QVERIFY(!monitorTimer->isActive());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTRY_VERIFY_WITH_TIMEOUT(monitorTimer->isActive(), 1000);
        QVERIFY2(window.windowTitle().contains(QStringLiteral("CPU 23%")), qPrintable(window.windowTitle()));
    });
}

void PanelWidgetTest::settingsDialogSystemMonitorPageLivePreview()
{
    withTemporaryPanelProfile([] {
        fc::Settings& settings = fc::Settings::instance();
        const QHash<QString, QVariant> original = snapshotMonitorSettings(settings);
        const auto restore = qScopeGuard([&settings, original] { restoreMonitorSettings(settings, original); });
        for (const QString& key : monitorSettingKeys())
        {
            settings.remove(key);
        }
        for (const QString& key : legacyMonitorSettingKeys())
        {
            settings.remove(key);
        }
        settings.setValue(QStringLiteral("monitor/order"), QStringLiteral("cpu,ram,gpu"));
        settings.setValue(QStringLiteral("monitor/cpuEnabled"), true);
        settings.setValue(QStringLiteral("monitor/ramEnabled"), true);
        settings.setValue(QStringLiteral("monitor/gpuEnabled"), true);

        const auto orderIds = [](QListWidget* list) {
            QStringList ids;
            for (int row = 0; row < list->count(); ++row)
            {
                ids.append(list->item(row)->data(Qt::UserRole).toString());
            }
            return ids;
        };
        const QStringList defaultOrder = {QStringLiteral("cpu"), QStringLiteral("ram"), QStringLiteral("gpu")};

        {
            fc::SettingsDialog dialog;
            QSignalSpy appliedSpy(&dialog, &fc::SettingsDialog::settingsApplied);

            // Placement and display-mode controls are gone; the page has the
            // enable checkboxes and the order list only.
            QVERIFY(dialog.findChild<QComboBox*>(QStringLiteral("monitorPositionCombo")) == nullptr);
            QVERIFY(dialog.findChild<QComboBox*>(QStringLiteral("monitorCpuModeCombo")) == nullptr);
            QVERIFY(dialog.findChild<QComboBox*>(QStringLiteral("monitorRamModeCombo")) == nullptr);
            QVERIFY(dialog.findChild<QComboBox*>(QStringLiteral("monitorGpuModeCombo")) == nullptr);
            auto* cpuCheck = dialog.findChild<QCheckBox*>(QStringLiteral("monitorCpuEnabledCheck"));
            auto* ramCheck = dialog.findChild<QCheckBox*>(QStringLiteral("monitorRamEnabledCheck"));
            auto* gpuCheck = dialog.findChild<QCheckBox*>(QStringLiteral("monitorGpuEnabledCheck"));
            auto* orderList = dialog.findChild<QListWidget*>(QStringLiteral("monitorOrderList"));
            auto* upButton = dialog.findChild<QPushButton*>(QStringLiteral("monitorOrderUpButton"));
            auto* downButton = dialog.findChild<QPushButton*>(QStringLiteral("monitorOrderDownButton"));
            QVERIFY(cpuCheck != nullptr);
            QVERIFY(ramCheck != nullptr);
            QVERIFY(gpuCheck != nullptr);
            QVERIFY(orderList != nullptr);
            QVERIFY(upButton != nullptr);
            QVERIFY(downButton != nullptr);

            // Loaded state from Settings.
            QVERIFY(cpuCheck->isChecked());
            QVERIFY(ramCheck->isChecked());
            QVERIFY(gpuCheck->isChecked());
            QCOMPARE(orderIds(orderList), defaultOrder);

            // External changes while the non-modal dialog is open are mirrored
            // into the controls (no stale overwrite on save).
            settings.setValue(QStringLiteral("monitor/cpuEnabled"), false);
            QVERIFY(!cpuCheck->isChecked());
            settings.setValue(QStringLiteral("monitor/cpuEnabled"), true);
            QVERIFY(cpuCheck->isChecked());
            settings.setValue(QStringLiteral("monitor/order"), QStringLiteral("gpu,ram,cpu"));
            QCOMPARE(orderIds(orderList),
                     (QStringList{QStringLiteral("gpu"), QStringLiteral("ram"), QStringLiteral("cpu")}));
            settings.setValue(QStringLiteral("monitor/order"), QStringLiteral("cpu,ram,gpu"));
            QCOMPARE(orderIds(orderList), defaultOrder);
            // Legacy placement changes do not touch the page controls.
            settings.setValue(QStringLiteral("monitor/position"), QStringLiteral("top"));
            QCOMPARE(orderIds(orderList), defaultOrder);

            // Live preview writes Settings immediately without triggering the
            // heavy settingsApplied() (toolbar rebuild) path.
            cpuCheck->setChecked(false);
            QCOMPARE(settings.value(QStringLiteral("monitor/cpuEnabled")).toBool(), false);
            orderList->setCurrentRow(0);
            downButton->click();
            QCOMPARE(settings.value(QStringLiteral("monitor/order")).toString(),
                     QStringLiteral("ram,cpu,gpu"));
            QCOMPARE(orderIds(orderList),
                     (QStringList{QStringLiteral("ram"), QStringLiteral("cpu"), QStringLiteral("gpu")}));
            orderList->setCurrentRow(1);
            upButton->click();
            QCOMPARE(settings.value(QStringLiteral("monitor/order")).toString(),
                     QStringLiteral("cpu,ram,gpu"));
            QCOMPARE(orderIds(orderList), defaultOrder);
            QCOMPARE(appliedSpy.count(), 0);

            // Cancel/Esc rolls back every monitor key the dialog edited and
            // its controls; removed legacy keys are never written.
            dialog.reject();
            QVERIFY(settings.value(QStringLiteral("monitor/cpuEnabled")).toBool());
            QCOMPARE(settings.value(QStringLiteral("monitor/order")).toString(),
                     QStringLiteral("cpu,ram,gpu"));
            QVERIFY(cpuCheck->isChecked());
            QCOMPARE(orderIds(orderList), defaultOrder);
            QCOMPARE(settings.value(QStringLiteral("monitor/position")).toString(), QStringLiteral("top"));
            QVERIFY(!settings.value(QStringLiteral("monitor/cpuMode")).isValid());
            QVERIFY(!settings.value(QStringLiteral("monitor/ramMode")).isValid());
            QVERIFY(!settings.value(QStringLiteral("monitor/gpuMode")).isValid());
        }

        // OK persists monitor/<id>Enabled and monitor/order (and never writes
        // the removed position/mode keys).
        {
            settings.setValue(QStringLiteral("monitor/order"), QStringLiteral("cpu,ram,gpu"));
            settings.setValue(QStringLiteral("monitor/cpuEnabled"), true);
            settings.setValue(QStringLiteral("monitor/ramEnabled"), true);
            settings.setValue(QStringLiteral("monitor/gpuEnabled"), true);
            settings.setValue(QStringLiteral("monitor/position"), QStringLiteral("top"));
            settings.remove(QStringLiteral("monitor/cpuMode"));
            settings.remove(QStringLiteral("monitor/ramMode"));
            settings.remove(QStringLiteral("monitor/gpuMode"));

            fc::SettingsDialog dialog;
            auto* cpuCheck = dialog.findChild<QCheckBox*>(QStringLiteral("monitorCpuEnabledCheck"));
            auto* orderList = dialog.findChild<QListWidget*>(QStringLiteral("monitorOrderList"));
            auto* upButton = dialog.findChild<QPushButton*>(QStringLiteral("monitorOrderUpButton"));
            QVERIFY(cpuCheck != nullptr);
            QVERIFY(orderList != nullptr);
            QVERIFY(upButton != nullptr);
            QVERIFY(cpuCheck->isChecked());
            cpuCheck->setChecked(false);
            orderList->setCurrentRow(2);
            upButton->click();
            upButton->click();
            QCOMPARE(orderIds(orderList),
                     (QStringList{QStringLiteral("gpu"), QStringLiteral("cpu"), QStringLiteral("ram")}));
            QDialogButtonBox* box = dialog.findChild<QDialogButtonBox*>();
            QVERIFY(box != nullptr);
            QPushButton* okButton = box->button(QDialogButtonBox::Ok);
            QVERIFY(okButton != nullptr);
            okButton->click();
            QCOMPARE(settings.value(QStringLiteral("monitor/cpuEnabled")).toBool(), false);
            QCOMPARE(settings.value(QStringLiteral("monitor/ramEnabled")).toBool(), true);
            QCOMPARE(settings.value(QStringLiteral("monitor/gpuEnabled")).toBool(), true);
            QCOMPARE(settings.value(QStringLiteral("monitor/order")).toString(),
                     QStringLiteral("gpu,cpu,ram"));
            QCOMPARE(settings.value(QStringLiteral("monitor/position")).toString(), QStringLiteral("top"));
            QVERIFY(!settings.value(QStringLiteral("monitor/cpuMode")).isValid());
            QVERIFY(!settings.value(QStringLiteral("monitor/ramMode")).isValid());
            QVERIFY(!settings.value(QStringLiteral("monitor/gpuMode")).isValid());
        }
    });
}

void PanelWidgetTest::middleBarAlignsUnderNewTabButton()
{
    withTemporaryPanelProfile([] {
        // Real MainWindow wiring: the legacy showMiddleBar toggle makes
        // migrateLegacyMiddleBar materialize a visible Middle Bar in the
        // disposable profile. The strip lives inside the left container at its
        // trailing edge — not as a separate splitter panel — and the left
        // pane's "+" button is centered over the strip column, on the
        // same vertical line as the middle-bar buttons below it.
        fc::Settings::instance().setValue(QStringLiteral("behavior/showMiddleBar"), true);
        fc::Settings::instance().remove(QStringLiteral("tabs/middleBarInitializedV1"));
        fc::MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QCoreApplication::processEvents();
        QTest::qWait(50); // let the deferred "+" positioning run

        auto* host = window.findChild<QWidget*>(QStringLiteral("middleBarHost"));
        QVERIFY(host != nullptr);
        QVERIFY(host->isVisible());
        QWidget* container = host->parentWidget();
        QVERIFY(container != nullptr);
        QVERIFY(qobject_cast<QSplitter*>(container) == nullptr);
        auto* containerLayout = qobject_cast<QBoxLayout*>(container->layout());
        QVERIFY(containerLayout != nullptr);

        QToolButton* externalButton = nullptr;
        for (QToolButton* candidate : window.findChildren<QToolButton*>())
        {
            if (candidate->accessibleName() == QStringLiteral("New Tab")
                && candidate->parentWidget() == container)
            {
                externalButton = candidate;
                break;
            }
        }
        QVERIFY(externalButton != nullptr);

        if (containerLayout->direction() == QBoxLayout::LeftToRight)
        {
            // Side-by-side panels: vertical strip at the container's
            // right edge, "+" centered over it.
            QCOMPARE(host->width(), 32);
            const int buttonCenterX = externalButton->mapTo(&window, externalButton->rect().center()).x();
            const int hostCenterX = host->mapTo(&window, host->rect().center()).x();
            QVERIFY2(qAbs(buttonCenterX - hostCenterX) <= 1,
                     qPrintable(QStringLiteral("btnC=%1 hostC=%2").arg(buttonCenterX).arg(hostCenterX)));
            // The first middle-bar button starts below the "+" button,
            // not hidden behind it.
            auto* toolbar = host->findChild<QToolBar*>();
            QVERIFY(toolbar != nullptr);
            QVERIFY(!toolbar->actions().isEmpty());
            if (QWidget* firstButton = toolbar->widgetForAction(toolbar->actions().first()))
            {
                const int firstTopY = firstButton->mapTo(&window, firstButton->rect().topLeft()).y();
                const int plusBottomY = externalButton->mapTo(&window, externalButton->rect().bottomLeft()).y();
                QVERIFY2(firstTopY >= plusBottomY - 1,
                         qPrintable(QStringLiteral("firstTop=%1 plusBottom=%2").arg(firstTopY).arg(plusBottomY)));
            }
        }
        else
        {
            // Stacked panels: horizontal strip at the container's bottom
            // edge with the fixed thickness as its height.
            QCOMPARE(containerLayout->direction(), QBoxLayout::TopToBottom);
            QCOMPARE(host->height(), 32);
        }
    });
}

void PanelWidgetTest::middleBarMaterializesFromToggle()
{
    const QStringList bookmarks = {QStringLiteral("C:/Users/test/Documents"),
                                   QStringLiteral("D:/Projects")};
    const QStringList driveRoots = {QStringLiteral("C:/"), QStringLiteral("D:/")};

    fc::ToolbarDef mainBar;
    mainBar.name = QStringLiteral("Main Toolbar");
    mainBar.position = QStringLiteral("top");
    const QList<fc::ToolbarDef> defs{mainBar};

    // Legacy toggle off: unchanged, no middle def is created.
    const QList<fc::ToolbarDef> untouched =
        fc::MainWindow::materializeMiddleBar(defs, false, bookmarks, driveRoots);
    QCOMPARE(untouched.size(), 1);
    QCOMPARE(untouched.first().position, QStringLiteral("top"));

    // Legacy toggle on, no middle def: exactly one visible "Middle Bar"
    // with the TC vertical-bar actions (View/Edit/Copy/Move, separator,
    // Pack, New Folder); bookmarks/drives no longer seed the strip.
    const QList<fc::ToolbarDef> materialized =
        fc::MainWindow::materializeMiddleBar(defs, true, bookmarks, driveRoots);
    QCOMPARE(materialized.size(), 2);
    QCOMPARE(materialized.first().name, QStringLiteral("Main Toolbar"));
    const fc::ToolbarDef& middle = materialized.last();
    QCOMPARE(middle.name, QStringLiteral("Middle Bar"));
    QCOMPARE(middle.position, QStringLiteral("middle"));
    QVERIFY(middle.visible);
    QCOMPARE(middle.buttons.size(), 7);

    const auto checkActionButton = [](const fc::ToolbarButtonDef& button, const QString& id) {
        QVERIFY(button.type == fc::ToolbarButtonType::Action);
        QCOMPARE(button.id, id);
        QVERIFY(button.parameters.isEmpty());
    };
    checkActionButton(middle.buttons.at(0), QStringLiteral("view"));
    checkActionButton(middle.buttons.at(1), QStringLiteral("edit"));
    checkActionButton(middle.buttons.at(2), QStringLiteral("copy"));
    checkActionButton(middle.buttons.at(3), QStringLiteral("move"));
    QVERIFY(middle.buttons.at(4).type == fc::ToolbarButtonType::Separator);
    checkActionButton(middle.buttons.at(5), QStringLiteral("createArchive"));
    checkActionButton(middle.buttons.at(6), QStringLiteral("newFolder"));

    // Legacy toggle on but a middle def already exists: unchanged.
    fc::ToolbarDef existing;
    existing.name = QStringLiteral("Custom Middle");
    existing.position = QStringLiteral("middle");
    existing.visible = false;
    fc::ToolbarButtonDef customButton;
    customButton.type = fc::ToolbarButtonType::Action;
    customButton.id = QStringLiteral("testMiddleAction");
    existing.buttons.append(customButton);
    const QList<fc::ToolbarDef> withExisting{mainBar, existing};
    const QList<fc::ToolbarDef> unchanged =
        fc::MainWindow::materializeMiddleBar(withExisting, true, bookmarks, driveRoots);
    QCOMPARE(unchanged.size(), 2);
    QCOMPARE(unchanged.last().name, QStringLiteral("Custom Middle"));
    QVERIFY(!unchanged.last().visible);
    QCOMPARE(unchanged.last().buttons.size(), 1);
    QCOMPARE(unchanged.last().buttons.first().id, QStringLiteral("testMiddleAction"));
}

void PanelWidgetTest::placeholderExpanderCore()
{
    const QString dir = QDir::cleanPath(QDir::tempPath());
    fc::placeholders::Context ctx;
    ctx.activeDirectory = dir;
    ctx.otherDirectory = QStringLiteral("D:/other");
    ctx.rightDirectory = QStringLiteral("D:/right");
    ctx.selectedPaths = {dir + QStringLiteral("/alpha.txt"), dir + QStringLiteral("/beta.log")};
    ctx.cursorPath = dir + QStringLiteral("/alpha.txt");

    using fc::placeholders::expand;
    QCOMPARE(expand(QStringLiteral("%p"), ctx).text, dir);
    QCOMPARE(expand(QStringLiteral("%f"), ctx).text, dir + QStringLiteral("/alpha.txt"));
    QCOMPARE(expand(QStringLiteral("%f2"), ctx).text, dir + QStringLiteral("/beta.log"));
    QCOMPARE(expand(QStringLiteral("%o"), ctx).text, QStringLiteral("alpha"));
    QCOMPARE(expand(QStringLiteral("%e"), ctx).text, QStringLiteral("txt"));
    QCOMPARE(expand(QStringLiteral("%pr"), ctx).text, QStringLiteral("D:/right"));
    QCOMPARE(expand(QStringLiteral("$(Name)"), ctx).text, QStringLiteral("alpha.txt"));
    QCOMPARE(expand(QStringLiteral("$(NamePart)"), ctx).text, QStringLiteral("alpha"));
    QCOMPARE(expand(QStringLiteral("$(ExtPart)"), ctx).text, QStringLiteral("txt"));
    QCOMPARE(expand(QStringLiteral("$(FullPath)"), ctx).text, dir);
    QCOMPARE(expand(QStringLiteral("$(ListOfSelectedFullNames)"), ctx).text,
             dir + QStringLiteral("/alpha.txt ") + dir + QStringLiteral("/beta.log"));

    qputenv("FC_TEST_PH", "hello");
    QCOMPARE(expand(QStringLiteral("$[FC_TEST_PH]"), ctx).text, QStringLiteral("hello"));
    QCOMPARE(expand(QStringLiteral("%FC_TEST_PH%"), ctx).text, QStringLiteral("hello"));
    qunsetenv("FC_TEST_PH");

    QVERIFY(fc::placeholders::containsPerItemVariables({QStringLiteral("%f")}));
    QVERIFY(fc::placeholders::containsPerItemVariables({QStringLiteral("$(Name)")}));
    QVERIFY(!fc::placeholders::containsPerItemVariables({QStringLiteral("%p")}));
    QVERIFY(!fc::placeholders::containsPerItemVariables({QStringLiteral("%n")}));
}

void PanelWidgetTest::luaScriptEngineBasic()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString scriptPath = temp.path() + QStringLiteral("/test.lua");
    {
        QFile file(scriptPath);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
        file.write("local a, b = ...\n"
                   "DC.LogWrite(a .. \"|\" .. b)\n"
                   "DC.LogWrite(SysUtils.ExtractFileName(\"C:\\\\dir\\\\file.txt\"))\n"
                   "DC.LogWrite(tostring(DC.CurrentPanel()))\n"
                   "DC.LogWrite(SysUtils.ExpandEnv(\"$[FC_LUA_TEST]\"))\n");
    }

    QStringList logs;
    fc::lua::ScriptContext context;
    context.currentPanelIndex = [] { return 2; };
    context.logWrite = [&logs](const QString& text) { logs.append(text); };
    qputenv("FC_LUA_TEST", "envval");
    QString error;
    QVERIFY2(fc::lua::executeScript(scriptPath, {QStringLiteral("one"), QStringLiteral("two")}, context, &error),
             qPrintable(error));
    qunsetenv("FC_LUA_TEST");
    QCOMPARE(logs, QStringList({QStringLiteral("one|two"), QStringLiteral("file.txt"), QStringLiteral("2"),
                                QStringLiteral("envval")}));

    // v2 API: FindFirst/FindNext/FindClose, Char/Chr and DC.Stash*.
    fc::Settings::instance().initialize();
    fc::Settings::instance().remove(QStringLiteral("luaStash/fcTestKey"));
    const QString findDir = temp.path() + QStringLiteral("/finddir");
    QVERIFY(QDir().mkpath(findDir + QStringLiteral("/sub")));
    for (const char* name : {"a.txt", "b.txt", "c.log"})
    {
        QFile file(findDir + u'/' + QString::fromLatin1(name));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("x") == 1);
    }
    const QString script2Path = temp.path() + QStringLiteral("/test2.lua");
    {
        QFile file(script2Path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
        file.write("local d = ...\n"
                   "local count = 0\n"
                   "local names = \"\"\n"
                   "local h = SysUtils.FindFirst(d .. \"/*.txt\")\n"
                   "while h do\n"
                   "  local e = SysUtils.FindNext(h)\n"
                   "  if not e then break end\n"
                   "  count = count + 1\n"
                   "  names = names .. e.Name .. \",\"\n"
                   "end\n"
                   "SysUtils.FindClose(h)\n"
                   "DC.LogWrite(tostring(count))\n"
                   "DC.LogWrite(names)\n"
                   "local dirs = 0\n"
                   "local hd = SysUtils.FindFirst(d .. \"/*\", 16)\n"
                   "while hd do\n"
                   "  local e = SysUtils.FindNext(hd)\n"
                   "  if not e then break end\n"
                   "  dirs = dirs + 1\n"
                   "end\n"
                   "SysUtils.FindClose(hd)\n"
                   "DC.LogWrite(tostring(dirs))\n"
                   "DC.LogWrite(SysUtils.Char(72, 105))\n"
                   "DC.LogWrite(SysUtils.Chr(33))\n"
                   "DC.StashSet(\"fcTestKey\", \"stashval\")\n"
                   "DC.LogWrite(DC.StashGet(\"fcTestKey\"))\n"
                   "DC.LogWrite(tostring(DC.StashGet(\"fcTestMissing\")))\n");
    }
    logs.clear();
    error.clear();
    QVERIFY2(fc::lua::executeScript(script2Path, {QDir::toNativeSeparators(findDir)}, context, &error),
             qPrintable(error));
    QCOMPARE(logs, QStringList({QStringLiteral("2"), QStringLiteral("a.txt,b.txt,"), QStringLiteral("1"),
                                QStringLiteral("Hi"), QStringLiteral("!"), QStringLiteral("stashval"),
                                QStringLiteral("nil")}));
    fc::Settings::instance().remove(QStringLiteral("luaStash/fcTestKey"));

    // Script errors are reported, not fatal.
    const QString badPath = temp.path() + QStringLiteral("/bad.lua");
    {
        QFile file(badPath);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
        file.write("error(\"boom\")\n");
    }
    error.clear();
    QVERIFY(!fc::lua::executeScript(badPath, {}, context, &error));
    QVERIFY(error.contains(QStringLiteral("boom")));
}

void PanelWidgetTest::accessibilityNamesPresent()
{
    fc::IconService icons;

    fc::PanelWidget panel(&icons);
    panel.resize(800, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    // Only widgets owned by the panel itself: direct children, or children
    // of the header-bar container, not controls nested inside other panel
    // sub-widgets (preview pane, line-edit internals, dialogs, ...).
    const auto ownedByPanel = [&panel](const QWidget* widget) {
        const QWidget* parent = widget->parentWidget();
        return parent == &panel
            || (parent != nullptr && parent->objectName() == QLatin1String("fcHeaderBar"));
    };

    const auto findByToolTip = [&panel, &ownedByPanel](const QString& needle) {
        for (QToolButton* button : panel.findChildren<QToolButton*>())
        {
            if (ownedByPanel(button) && button->toolTip().contains(needle))
            {
                return button;
            }
        }
        return static_cast<QToolButton*>(nullptr);
    };

    // The side navigation buttons are icon-only and tooltip-only, so each
    // must carry an accessible name (the tooltip minus its shortcut hint).
    const QStringList sideButtons = {QStringLiteral("Back"), QStringLiteral("Forward"),
                                     QStringLiteral("Up"), QStringLiteral("Refresh"),
                                     QStringLiteral("Directory Tree"), QStringLiteral("Bookmarks"),
                                     QStringLiteral("Filter")};
    for (const QString& needle : sideButtons)
    {
        QToolButton* button = findByToolTip(needle);
        QVERIFY2(button != nullptr, qPrintable(QStringLiteral("no tool button with tooltip containing %1").arg(needle)));
        QVERIFY2(!button->accessibleName().trimmed().isEmpty(),
                 qPrintable(QStringLiteral("%1 button has no accessible name").arg(needle)));
    }

    // Every text-less tool button in the panel must be named for assistive
    // technology, and so must the drive/view-mode combos.
    for (QToolButton* button : panel.findChildren<QToolButton*>())
    {
        if (ownedByPanel(button) && button->text().isEmpty())
        {
            QVERIFY2(!button->accessibleName().trimmed().isEmpty(),
                     qPrintable(QStringLiteral("unnamed icon-only button: %1").arg(button->toolTip())));
        }
    }
    const QList<QComboBox*> combos = panel.findChildren<QComboBox*>();
    QVERIFY(!combos.isEmpty());
    for (QComboBox* combo : combos)
    {
        if (ownedByPanel(combo))
        {
            QVERIFY2(!combo->accessibleName().trimmed().isEmpty(), "panel combo without accessible name");
        }
    }

    // The PanelTabs "+" button is icon-only too.
    fc::PanelTabs tabs(&icons);
    tabs.resize(800, 500);
    tabs.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tabs));
    tabs.addTab(QDir::tempPath());

    QToolButton* newTabButton = nullptr;
    for (QToolButton* button : tabs.findChildren<QToolButton*>())
    {
        if (button->parentWidget() == &tabs && button->toolTip().contains(QStringLiteral("New Tab")))
        {
            newTabButton = button;
            break;
        }
    }
    QVERIFY(newTabButton != nullptr);
    QVERIFY(!newTabButton->accessibleName().trimmed().isEmpty());
}

void PanelWidgetTest::embeddedTerminalEchoes()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    fc::TerminalWidget terminal;
    terminal.resize(700, 300);
    terminal.show();
    QVERIFY(QTest::qWaitForWindowExposed(&terminal));
    QVERIFY(terminal.start(temp.path()));

    auto* output = terminal.findChild<QPlainTextEdit*>();
    auto* input = terminal.findChild<QLineEdit*>();
    QVERIFY(output != nullptr);
    QVERIFY(input != nullptr);

    QSignalSpy exitedSpy(&terminal, &fc::TerminalWidget::processExited);
    QVERIFY(exitedSpy.isValid());

    input->setText(QStringLiteral("echo hello-fc-terminal"));
    Q_EMIT input->returnPressed();
    QTRY_VERIFY_WITH_TIMEOUT(output->toPlainText().contains(QStringLiteral("hello-fc-terminal")), 15000);

    // Re-send "exit" until the shell actually leaves: a line can be echoed
    // by the line editor without being submitted if it lands mid-redraw.
    for (int attempt = 0; attempt < 4 && exitedSpy.isEmpty(); ++attempt)
    {
        input->setText(QStringLiteral("exit"));
        Q_EMIT input->returnPressed();
        (void)QTest::qWaitFor([&exitedSpy] { return exitedSpy.count() >= 1; }, 5000);
    }
    QVERIFY(exitedSpy.count() >= 1);
    QVERIFY(!terminal.start(temp.path()));
}

void PanelWidgetTest::globalIndexWatcherUpdates()
{
    fc::Settings::instance().initialize();
    const QVariant previousIndexFiles = fc::Settings::instance().value(
        QLatin1String(fc::settingsKey::behaviorIndexFiles), true);
    // Restores the setting on every exit path, including QVERIFY/QSKIP
    // early returns (declared first, so it runs after the window below).
    const auto restoreSettings = qScopeGuard([&previousIndexFiles] {
        fc::Settings::instance().setValue(QLatin1String(fc::settingsKey::behaviorIndexFiles),
                                          previousIndexFiles);
    });
    Q_UNUSED(restoreSettings);
    fc::Settings::instance().setValue(QLatin1String(fc::settingsKey::behaviorIndexFiles), true);

    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = QDir::cleanPath(temp.path());
    // Declared after root/temp so it runs before them (and after the
    // window is destroyed): drops the test root's DB from the index dir.
    const auto removeTestIndex = qScopeGuard([&root] { fc::FileIndex::removeIndex(root); });
    Q_UNUSED(removeTestIndex);

    const auto writeFile = [&root](const QString& name) {
        QFile file(QDir(root).filePath(name));
        return file.open(QIODevice::WriteOnly) && file.write("data") == 4;
    };
    QVERIFY(writeFile(QStringLiteral("seed.txt")));

    // The watcher-driven update below can only be observed where
    // DirectoryChangeWatcher can actually watch this tree.
    {
        fc::win::DirectoryChangeWatcher probe;
        if (!probe.startWatching(root))
        {
            QSKIP("DirectoryChangeWatcher cannot watch the temp root");
        }
    }

    {
        fc::FileIndex seedIndex;
        QVERIFY(seedIndex.open(root));
        QSignalSpy rebuiltSpy(&seedIndex, &fc::FileIndex::rebuildFinished);
        QVERIFY(rebuiltSpy.isValid());
        seedIndex.rebuildAsync();
        QVERIFY(QTest::qWaitFor([&rebuiltSpy] { return !rebuiltSpy.isEmpty(); }, 15000));
        QCOMPARE(rebuiltSpy.first().at(1).toBool(), true);
    }

    bool newFileIndexed = false;
    {
        fc::MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        // openPath() targets the active panel; make sure one is active
        // even if focus has not settled into a panel yet.
        if (fc::PanelWidget* panel = window.findChild<fc::PanelWidget*>())
        {
            panel->focusView();
        }

        window.openPath(root);
        const auto panelOnRoot = [&window, &root] {
            for (fc::PanelWidget* panel : window.findChildren<fc::PanelWidget*>())
            {
                if (panel->currentPath().compare(root, Qt::CaseInsensitive) == 0)
                {
                    return true;
                }
            }
            return false;
        };
        QVERIFY(QTest::qWaitFor(panelOnRoot, 15000));
        QTest::qWait(1000); // let pathChanged start the watcher + initial update

        QVERIFY(writeFile(QStringLiteral("newglobalindexfile.txt")));

        // A second FileIndex instance on the same DB observes the
        // watcher-triggered update from MainWindow's own index.
        fc::FileIndex verifier;
        QVERIFY(verifier.open(root));
        const auto findsNewFile = [&verifier] {
            fc::FileIndexQuery query;
            query.nameContains = QStringLiteral("newglobalindexfile");
            for (const fc::IndexedMatch& match : verifier.query(query))
            {
                if (QFileInfo(match.path).fileName() == QStringLiteral("newglobalindexfile.txt"))
                {
                    return true;
                }
            }
            return false;
        };
        newFileIndexed = QTest::qWaitFor(findsNewFile, 20000);
    }

    QVERIFY2(newFileIndexed, "live watcher did not update the index for a new file within 20s");
}

void PanelWidgetTest::taskbarIconAssociates()
{
    // The taskbar button icon comes from the window's own icon
    // (WM_SETICON on Windows); the MainWindow ctor must set it explicitly
    // rather than relying on the QApplication icon inheritance, which
    // does not reach the HWND and left the generic icon in the taskbar.
    fc::MainWindow window;
    QVERIFY(!window.windowIcon().isNull());
    QVERIFY(!window.windowIcon().pixmap(32, 32).isNull());
}

void PanelWidgetTest::commandLineExpandCommand()
{
    using fc::CommandLineBar;
    const QString left = QStringLiteral("C:/left");
    const QString right = QStringLiteral("D:/right");
    const QStringList selected = {QStringLiteral("C:/left/a.txt"), QStringLiteral("C:/left/b.txt")};
    const QString cursor = QStringLiteral("C:/left/cursor.txt");

    // %f (selection, space-joined), %p/%t (active/other), %a/%d (first
    // effective file / its directory), %% literal percent.
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%f"), left, right, selected, true, cursor),
             QStringLiteral("C:/left/a.txt C:/left/b.txt"));
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%p|%t"), left, right, selected, true, cursor),
             QStringLiteral("C:/left|D:/right"));
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%a"), left, right, selected, true, cursor),
             QStringLiteral("C:/left/a.txt"));
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%d"), left, right, selected, true, cursor),
             QStringLiteral("C:/left"));
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("100%% done"), left, right, selected, true, cursor),
             QStringLiteral("100% done"));
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("copy %f %t\\"), left, right, selected, true, cursor),
             QStringLiteral("copy C:/left/a.txt C:/left/b.txt D:/right\\"));
    // The 4-argument form defaults to active = left, no cursor file.
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%p %f"), left, right, selected),
             QStringLiteral("C:/left C:/left/a.txt C:/left/b.txt"));

    // Unknown tokens (including uppercase) and a trailing '%' pass through.
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%x %F"), left, right, selected, true, cursor),
             QStringLiteral("%x %F"));
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("end%"), left, right, selected, true, cursor),
             QStringLiteral("end%"));

    // Effective-list fallback: with no selection the cursor file feeds
    // %f/%a/%d.
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%f %a %d"), left, right, {}, true, cursor),
             QStringLiteral("C:/left/cursor.txt C:/left/cursor.txt C:/left"));

    // No effective file at all: %f expands to nothing, %a to an empty
    // quoted argument, %d falls back to the active panel path.
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("[%f]"), left, right, {}, true),
             QStringLiteral("[]"));
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%a"), left, right, {}, true),
             QStringLiteral("\"\""));
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%d"), left, right, {}, true), left);

    // Active-panel swap (setActiveIsLeft(false) semantics, pure form):
    // %p/%t trade places and the %d fallback follows the active (right)
    // panel.
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%p|%t"), left, right, selected, false, cursor),
             QStringLiteral("D:/right|C:/left"));
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%d"), left, right, {}, false), right);

    // %d edge cases: a bare file name has no directory -> active panel;
    // a drive-root file keeps the root ("C:/").
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%d"), left, right, {}, true,
                                           QStringLiteral("bare.txt")),
             left);
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%d"), left, right, {}, true,
                                           QStringLiteral("C:/file.txt")),
             QStringLiteral("C:/"));

    // Quoting: values containing a space, tab or quote are wrapped in
    // double quotes; embedded quotes are backslash-escaped and a trailing
    // backslash is doubled so it cannot escape the closing quote.
    const QString spacedLeft = QStringLiteral("C:/Left Dir");
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%p"), spacedLeft, right, selected, true, cursor),
             QStringLiteral("\"C:/Left Dir\""));
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%f"), left, right,
                                           {QStringLiteral("C:/My Dir/a file.txt")}, true),
             QStringLiteral("\"C:/My Dir/a file.txt\""));
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%d"), left, right,
                                           {QStringLiteral("C:/My Dir/a file.txt")}, true),
             QStringLiteral("\"C:/My Dir\""));
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%f"), left, right,
                                           {QStringLiteral("a\"b.txt")}, true),
             QStringLiteral("\"a\\\"b.txt\""));
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%f"), left, right, {QStringLiteral("a\tb.txt")}, true),
             QStringLiteral("\"a\tb.txt\""));
    QCOMPARE(CommandLineBar::expandCommand(QStringLiteral("%f"), left, right,
                                           {QStringLiteral("C:/My Dir/sub\\")}, true),
             QStringLiteral("\"C:/My Dir/sub\\\\\""));

    QCOMPARE(CommandLineBar::supportedPlaceholders(),
             QStringList({QStringLiteral("%f"), QStringLiteral("%p"), QStringLiteral("%t"),
                          QStringLiteral("%d"), QStringLiteral("%a"), QStringLiteral("%%")}));
}

void PanelWidgetTest::commandLineBarActiveContext()
{
    // Widget-level semantics: the bar stores the pushed panel context,
    // defaults to active = left, swaps %p/%t with setActiveIsLeft(false),
    // and expandedText() expands the raw line against that context.
    fc::CommandLineBar bar;
    QVERIFY(bar.activeIsLeft()); // documented default
    bar.setContextPaths(QStringLiteral("C:/left"), QStringLiteral("D:/right"),
                        {QStringLiteral("C:/left/selected.txt")}, QStringLiteral("C:/left/cursor.txt"));
    QCOMPARE(bar.leftPath(), QStringLiteral("C:/left"));
    QCOMPARE(bar.rightPath(), QStringLiteral("D:/right"));
    QCOMPARE(bar.selectedFiles(), QStringList{QStringLiteral("C:/left/selected.txt")});
    QCOMPARE(bar.cursorFile(), QStringLiteral("C:/left/cursor.txt"));

    bar.setText(QStringLiteral("go %p %t %f %a"));
    QCOMPARE(bar.text(), QStringLiteral("go %p %t %f %a")); // raw text intact
    QCOMPARE(bar.expandedText(),
             QStringLiteral("go C:/left D:/right C:/left/selected.txt C:/left/selected.txt"));

    bar.setActiveIsLeft(false);
    QVERIFY(!bar.activeIsLeft());
    QCOMPARE(bar.expandedText(),
             QStringLiteral("go D:/right C:/left C:/left/selected.txt C:/left/selected.txt"));

    // With the selection cleared, the cursor file becomes effective.
    bar.setContextPaths(QStringLiteral("C:/left"), QStringLiteral("D:/right"), {}, QStringLiteral("C:/left/cursor.txt"));
    QCOMPARE(bar.expandedText(), QStringLiteral("go D:/right C:/left C:/left/cursor.txt C:/left/cursor.txt"));
}

void PanelWidgetTest::quickViewReplacesOppositePane()
{
    withTemporaryPanelProfile([] {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile sample(dir.filePath(QStringLiteral("sample.txt")));
        QVERIFY(sample.open(QIODevice::WriteOnly));
        sample.write("quick view payload");
        sample.close();

        fc::MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        window.openPath(dir.path());

        fc::PanelWidget* active = nullptr;
        QVERIFY(QTest::qWaitFor(
            [&window, &dir, &active] {
                for (fc::PanelWidget* panel : window.findChildren<fc::PanelWidget*>())
                {
                    if (panel->currentPath().compare(dir.path(), Qt::CaseInsensitive) == 0)
                    {
                        active = panel;
                        return true;
                    }
                }
                return false;
            },
            15000));
        QVERIFY(active != nullptr);

        QTableView* view = nullptr;
        for (QTableView* candidate : active->findChildren<QTableView*>())
        {
            if (candidate->isVisible())
            {
                view = candidate;
                break;
            }
        }
        QVERIFY(view != nullptr);
        QVERIFY(view->model() != nullptr);
        int sampleRow = -1;
        const auto findSampleRow = [&] {
            for (int row = 0; row < view->model()->rowCount(); ++row)
            {
                if (view->model()->index(row, 0).data().toString() == QStringLiteral("sample.txt"))
                {
                    sampleRow = row;
                    return true;
                }
            }
            return false;
        };
        // The panel path is updated before its async listing arrives.
        QVERIFY(QTest::qWaitFor(findSampleRow, 15000));
        const QModelIndex sampleIndex = view->model()->index(sampleRow, 0);
        view->selectionModel()->select(sampleIndex,
                                      QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        view->setCurrentIndex(sampleIndex);

        QAction* toggle = nullptr;
        for (QAction* action : window.findChildren<QAction*>())
        {
            if (action->shortcut() == QKeySequence(Qt::CTRL | Qt::Key_Q))
            {
                toggle = action;
                break;
            }
        }
        QVERIFY(toggle != nullptr);

        const auto visiblePaneCount = [&window] {
            int visible = 0;
            for (fc::PanelTabs* tabs : window.findChildren<fc::PanelTabs*>())
            {
                if (tabs->isVisible())
                {
                    ++visible;
                }
            }
            return visible;
        };
        QCOMPARE(visiblePaneCount(), 2);

        toggle->trigger();
        QTRY_VERIFY(!window.findChildren<fc::ViewerWindow*>().isEmpty());
        fc::ViewerWindow* viewer = window.findChildren<fc::ViewerWindow*>().constFirst();
        QVERIFY(!viewer->isWindow()); // embedded in the opposite column, not a popup
        QCOMPARE(visiblePaneCount(), 1);

        toggle->trigger();
        QTRY_VERIFY(window.findChildren<fc::ViewerWindow*>().isEmpty());
        QCOMPARE(visiblePaneCount(), 2);
    });
}

void PanelWidgetTest::columnBrowserZoomPersistsPerDirectory()
{
    withTemporaryPanelProfile([] {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir(dir.path()).mkdir(QStringLiteral("child")));
        const QString rootPath = QDir::cleanPath(dir.path());
        const QString childPath = QDir::cleanPath(QDir(dir.path()).filePath(QStringLiteral("child")));
        const QString rootKey = QDir::cleanPath(QDir::fromNativeSeparators(rootPath)).toLower();
        const QString childKey = QDir::cleanPath(QDir::fromNativeSeparators(childPath)).toLower();
        fc::Settings& settings = fc::Settings::instance();
        settings.remove(QStringLiteral("view/columnBrowserZoomV1"));

        {
            fc::ColumnBrowserWidget browser;
            browser.resize(1000, 500);
            browser.show();
            QVERIFY(QTest::qWaitForWindowExposed(&browser));
            browser.setCurrentPath(rootPath);
            const int columnCount = browser.columnCount();
            QVERIFY(columnCount >= 1);
            for (int index = 0; index < columnCount; ++index)
            {
                QCOMPARE(browser.columnZoomPercent(index), 100);
            }

            // Zooms only the active (last) column of the current directory.
            browser.zoomActiveColumn(3);
            QCOMPARE(browser.columnZoomPercent(columnCount - 1), 130);
            for (int index = 0; index < columnCount - 1; ++index)
            {
                QCOMPARE(browser.columnZoomPercent(index), 100);
            }
            const QJsonDocument document = QJsonDocument::fromJson(
                settings.value(QStringLiteral("view/columnBrowserZoomV1")).toString().toUtf8());
            QVERIFY(document.isObject());
            QCOMPARE(document.object().value(rootKey).toInt(), 130);
            QCOMPARE(static_cast<int>(document.object().size()), 1);

            // Rebuilding the column chain restores the stored per-directory zoom.
            browser.refresh();
            QCOMPARE(browser.columnCount(), columnCount);
            QCOMPARE(browser.columnZoomPercent(columnCount - 1), 130);
            for (int index = 0; index < columnCount - 1; ++index)
            {
                QCOMPARE(browser.columnZoomPercent(index), 100);
            }

            // Navigating into a child keeps the parent column zoom and starts
            // the new child column at 100.
            browser.setCurrentPath(childPath);
            QCOMPARE(browser.columnCount(), columnCount + 1);
            QCOMPARE(browser.columnZoomPercent(columnCount - 1), 130);
            QCOMPARE(browser.columnZoomPercent(columnCount), 100);
        }

        // A recreated widget (e.g. new column-mode session) loads the stored
        // zooms for existing directories only.
        {
            fc::ColumnBrowserWidget browser;
            browser.resize(1000, 500);
            browser.show();
            QVERIFY(QTest::qWaitForWindowExposed(&browser));
            browser.setCurrentPath(childPath);
            const int childColumn = browser.columnCount() - 1;
            QVERIFY(childColumn >= 1);
            QCOMPARE(browser.columnZoomPercent(childColumn), 100);
            QCOMPARE(browser.columnZoomPercent(childColumn - 1), 130);

            browser.zoomActiveColumn(1);
            QCOMPARE(browser.columnZoomPercent(childColumn), 110);
            const QJsonDocument document = QJsonDocument::fromJson(
                settings.value(QStringLiteral("view/columnBrowserZoomV1")).toString().toUtf8());
            QVERIFY(document.isObject());
            QCOMPARE(document.object().value(childKey).toInt(), 110);
            QCOMPARE(document.object().value(rootKey).toInt(), 130);

            // Reset removes only the active directory's entry.
            browser.resetActiveColumnZoom();
            QCOMPARE(browser.columnZoomPercent(childColumn), 100);
            const QJsonDocument resetDocument = QJsonDocument::fromJson(
                settings.value(QStringLiteral("view/columnBrowserZoomV1")).toString().toUtf8());
            QVERIFY(resetDocument.isObject());
            QVERIFY(!resetDocument.object().contains(childKey));
            QCOMPARE(resetDocument.object().value(rootKey).toInt(), 130);

            // Navigating back makes the root column active again; resetting it
            // drops the last entry and removes the settings key entirely.
            browser.setCurrentPath(rootPath);
            QCOMPARE(browser.columnZoomPercent(browser.columnCount() - 1), 130);
            browser.resetActiveColumnZoom();
            QCOMPARE(browser.columnZoomPercent(browser.columnCount() - 1), 100);
            QVERIFY(!settings.value(QStringLiteral("view/columnBrowserZoomV1")).isValid());
        }

        // Placeholder columns have no directory and never write zoom entries.
        {
            fc::ColumnBrowserWidget browser;
            browser.resize(1000, 500);
            browser.show();
            QVERIFY(QTest::qWaitForWindowExposed(&browser));
            browser.setCurrentPath(QStringLiteral("archive://placeholder"));
            QCOMPARE(browser.columnCount(), 1);
            browser.zoomActiveColumn(2);
            QVERIFY(!settings.value(QStringLiteral("view/columnBrowserZoomV1")).isValid());
        }
    });
}

void PanelWidgetTest::columnModeShowsPlacesDock()
{
    withTemporaryPanelProfile([] {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        fc::Settings::instance().setValue(QStringLiteral("layout/placesDockWidth"), 340);

        fc::MainWindow window;
        window.resize(1400, 900);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QCoreApplication::processEvents();

        auto* dock = window.findChild<QDockWidget*>(QStringLiteral("quickAccessDock"));
        QVERIFY(dock != nullptr);
        QVERIFY(!dock->isVisible()); // hidden by default on a fresh profile

        QAction* columnModeAction = nullptr;
        for (QAction* action : window.findChildren<QAction*>())
        {
            if (action->shortcut() == QKeySequence(Qt::Key_QuoteLeft))
            {
                columnModeAction = action;
                break;
            }
        }
        QVERIFY(columnModeAction != nullptr);

        columnModeAction->trigger();
        QTRY_VERIFY(dock->isVisible());
        QVERIFY(!dock->isFloating());
        QTRY_VERIFY(dock->width() >= 200);
        // The saved width (340) is restored, not the default 260.
        QTRY_VERIFY(dock->width() >= 300 && dock->width() <= 400);

        // Leaving column mode restores the previous (hidden) visibility and
        // persists the dock width.
        columnModeAction->trigger();
        QTRY_VERIFY(!dock->isVisible());
        const QVariant stored = fc::Settings::instance().value(QStringLiteral("layout/placesDockWidth"));
        QVERIFY(stored.isValid());
        QVERIFY(stored.toInt() >= 200 && stored.toInt() <= 480);
    });
}

void PanelWidgetTest::columnModePreviewWidthPersists()
{
    withTemporaryPanelProfile([] {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        fc::MainWindow window;
        window.resize(1400, 900);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QCoreApplication::processEvents();

        QAction* columnModeAction = nullptr;
        QAction* togglePreviewAction = nullptr;
        for (QAction* action : window.findChildren<QAction*>())
        {
            if (action->shortcut() == QKeySequence(Qt::Key_QuoteLeft))
            {
                columnModeAction = action;
            }
            else if (action->shortcut() == QKeySequence(Qt::CTRL | Qt::Key_Q))
            {
                togglePreviewAction = action;
            }
        }
        QVERIFY(columnModeAction != nullptr);
        QVERIFY(togglePreviewAction != nullptr);

        auto* dock = window.findChild<QDockWidget*>(QStringLiteral("quickAccessDock"));
        QVERIFY(dock != nullptr);

        columnModeAction->trigger();
        QTRY_VERIFY(window.findChild<QWidget*>(QStringLiteral("columnModeRoot")) != nullptr);
        auto* mainSplitter = window.findChild<QSplitter*>(QStringLiteral("columnMainSplitter"));
        auto* preview = window.findChild<QWidget*>(QStringLiteral("columnPreviewPanel"));
        QVERIFY(mainSplitter != nullptr);
        QVERIFY(preview != nullptr);
        QVERIFY(window.findChild<QSplitter*>(QStringLiteral("columnModeSplitter")) != nullptr);
        QTRY_VERIFY(dock->isVisible());

        togglePreviewAction->trigger();
        QTRY_VERIFY(preview->isVisible());
        QTRY_VERIFY(mainSplitter->sizes().value(0) > 0 && mainSplitter->sizes().value(1) > 0);
        QVERIFY(dock->isVisible());

        int total = 0;
        for (const int size : mainSplitter->sizes())
        {
            total += size;
        }
        QVERIFY(total > 600);
        const int targetWidth = std::clamp(total / 5, 190, 260);
        QVERIFY(qAbs(targetWidth - total / 3) > 30);
        mainSplitter->setSizes({total - targetWidth, targetWidth});
        QTRY_VERIFY(qAbs(preview->width() - targetWidth) <= 12);

        // Ctrl+Q hide stores the current preview panel width.
        togglePreviewAction->trigger();
        QTRY_VERIFY(!preview->isVisible());
        const QVariant stored = fc::Settings::instance().value(QStringLiteral("layout/columnPreviewWidth"));
        QVERIFY(stored.isValid());
        const int savedWidth = stored.toInt();
        QVERIFY(qAbs(savedWidth - targetWidth) <= 12);

        // Reopening within the same session restores the saved width (not 1/3).
        togglePreviewAction->trigger();
        QTRY_VERIFY(preview->isVisible());
        QTRY_VERIFY(qAbs(preview->width() - savedWidth) <= 16);
        QVERIFY(qAbs(preview->width() - total / 3) > 30);

        // Leaving column mode with the preview open persists the width, and a
        // new column-mode session loads it back from Settings.
        columnModeAction->trigger();
        QTRY_VERIFY(window.findChild<QWidget*>(QStringLiteral("columnModeRoot")) == nullptr);
        columnModeAction->trigger();
        QTRY_VERIFY(window.findChild<QWidget*>(QStringLiteral("columnModeRoot")) != nullptr);
        auto* reopenedSplitter = window.findChild<QSplitter*>(QStringLiteral("columnMainSplitter"));
        auto* reopenedPreview = window.findChild<QWidget*>(QStringLiteral("columnPreviewPanel"));
        QVERIFY(reopenedSplitter != nullptr);
        QVERIFY(reopenedPreview != nullptr);
        togglePreviewAction->trigger();
        QTRY_VERIFY(reopenedPreview->isVisible());
        QTRY_VERIFY(qAbs(reopenedPreview->width() - savedWidth) <= 16);
    });
}

static void checkHashColumnActivationCopiesHash()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QByteArray content("hash me please");
    const QString fileName = QStringLiteral("hash-target.txt");
    {
        QFile file(QDir(tempDir.path()).filePath(fileName));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write(content) == content.size());
    }
    QVERIFY(QDir(tempDir.path()).mkpath(QStringLiteral("subdir")));

    fc::IconService icons;
    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    QHeaderView* header = table->horizontalHeader();
    // Keep the Hash column hidden: the model then never prefetches the digest
    // while painting, so the activation below exercises request-then-copy.
    if (!header->isSectionHidden(fc::FileTableModel::HashColumn))
    {
        panel.toggleColumnVisibility(fc::FileTableModel::HashColumn);
    }
    QVERIFY(header->isSectionHidden(fc::FileTableModel::HashColumn));
    // Persisted sort/grouping settings must not make the model hash every row.
    table->sortByColumn(fc::FileTableModel::NameColumn, Qt::AscendingOrder);

    panel.navigateTo(tempDir.path());
    const auto rowOf = [&panel](const QString& name) {
        for (int row = 0; row < panel.model()->rowCount(); ++row)
        {
            if (panel.model()->nameView(panel.model()->index(row, fc::FileTableModel::NameColumn)).toString()
                == name)
            {
                return row;
            }
        }
        return -1;
    };
    QTRY_VERIFY_WITH_TIMEOUT(rowOf(fileName) >= 0, 5000);

    // Expected digest for every supported algorithm (the choice is persisted
    // in settings, so any of them may be active).
    QStringList digests;
    for (const QCryptographicHash::Algorithm algorithm : {QCryptographicHash::Sha256,
                                                          QCryptographicHash::Sha1,
                                                          QCryptographicHash::Sha512,
                                                          QCryptographicHash::Md5})
    {
        digests.append(QString::fromLatin1(QCryptographicHash::hash(content, algorithm).toHex()));
    }
    const auto hasStatus = [&panel](const QString& text) {
        for (const QLabel* label : panel.findChildren<QLabel*>())
        {
            if (label->text() == text)
            {
                return true;
            }
        }
        return false;
    };

    QGuiApplication::clipboard()->clear();
    const QModelIndex hashIndex = panel.model()->index(rowOf(fileName), fc::FileTableModel::HashColumn);
    // Same signal the view emits on a double click or Enter.
    QVERIFY(QMetaObject::invokeMethod(table, "activated", Q_ARG(QModelIndex, hashIndex)));
    QCOMPARE(panel.currentPath(), QDir::cleanPath(tempDir.path())); // no navigation/open happened
    QTRY_VERIFY_WITH_TIMEOUT(digests.contains(QGuiApplication::clipboard()->text()), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(hasStatus(QStringLiteral("Hash copied")), 5000);

    // The digest is cached now: a second activation copies synchronously.
    QGuiApplication::clipboard()->clear();
    QVERIFY(QMetaObject::invokeMethod(table, "activated", Q_ARG(QModelIndex, hashIndex)));
    QVERIFY(digests.contains(QGuiApplication::clipboard()->text()));

    // Folders keep the old activation behavior (navigate) on the Hash cell.
    const int dirRow = rowOf(QStringLiteral("subdir"));
    QVERIFY(dirRow >= 0);
    QVERIFY(QMetaObject::invokeMethod(
        table, "activated", Q_ARG(QModelIndex, panel.model()->index(dirRow, fc::FileTableModel::HashColumn))));
    QTRY_COMPARE_WITH_TIMEOUT(panel.currentPath(), QDir::cleanPath(tempDir.path() + QStringLiteral("/subdir")),
                             5000);
}

void PanelWidgetTest::hashColumnActivationCopiesHash()
{
    withTemporaryPanelProfile(checkHashColumnActivationCopiesHash);
}

void PanelWidgetTest::findPanelLiveFilterAndSearch()
{
    fc::FindPanel panel;
    panel.resize(1180, 210);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QComboBox* nameCombo = nullptr;
    QComboBox* typeCombo = nullptr;
    for (QComboBox* combo : panel.findChildren<QComboBox*>())
    {
        if (combo->isEditable() && combo->accessibleName() == QStringLiteral("Name"))
        {
            nameCombo = combo;
        }
    }
    QVERIFY(nameCombo != nullptr);
    for (QComboBox* combo : panel.findChildren<QComboBox*>())
    {
        if (combo->findText(QStringLiteral("All files and folders")) >= 0)
        {
            typeCombo = combo;
        }
    }
    QVERIFY(typeCombo != nullptr);

    QList<fc::NameFilter> emitted;
    QObject::connect(&panel, &fc::FindPanel::liveFilterChanged, &panel,
                     [&emitted](const fc::NameFilter& filter) { emitted.append(filter); });
    const auto lastFilter = [&emitted] { return emitted.isEmpty() ? fc::NameFilter() : emitted.last(); };

    // Live filtering reacts to every keystroke, without debounce.
    QTest::keyClicks(nameCombo->lineEdit(), QStringLiteral("a"));
    QVERIFY(!emitted.isEmpty());
    QCOMPARE(emitted.last().pattern(), QStringLiteral("a"));
    QVERIFY(emitted.last().matches(QStringLiteral("asm")));
    QVERIFY(!emitted.last().matches(QStringLiteral("youaregood.exe")));

    nameCombo->setEditText(QStringLiteral("f"));
    QVERIFY(lastFilter().matches(QStringLiteral("free")));
    QVERIFY(lastFilter().matches(QStringLiteral("file.exe")));
    QVERIFY(lastFilter().matches(QStringLiteral("file.dll")));
    QVERIFY(!lastFilter().matches(QStringLiteral("lol")));

    nameCombo->setEditText(QStringLiteral("*exe"));
    QVERIFY(lastFilter().matches(QStringLiteral("file.exe")));
    QVERIFY(lastFilter().matches(QStringLiteral("youaregood.exe")));
    QVERIFY(!lastFilter().matches(QStringLiteral("file.dll")));

    nameCombo->setEditText(QStringLiteral("^file\\.(exe|dll)$"));
    QVERIFY(lastFilter().matches(QStringLiteral("file.exe")));
    QVERIFY(lastFilter().matches(QStringLiteral("file.dll")));
    QVERIFY(!lastFilter().matches(QStringLiteral("youaregood.exe")));

    nameCombo->setEditText(QStringLiteral("(unterminated"));
    QVERIFY(!lastFilter().isValid());
    QVERIFY(!lastFilter().matches(QStringLiteral("asm")));

    // Recursive search from the Find button: files and folders are returned.
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    for (const QString& dir : {QStringLiteral("asm"), QStringLiteral("free"), QStringLiteral("lol"),
                               QStringLiteral("cool")})
    {
        QVERIFY(QDir(root).mkdir(dir));
    }
    for (const QString& file : {QStringLiteral("file.exe"), QStringLiteral("file.dll"),
                                QStringLiteral("youaregood.exe")})
    {
        QFile out(QDir(root).filePath(file));
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write(file == QStringLiteral("youaregood.exe") ? "prefix payload suffix" : "payload");
    }
    panel.ensureLocation(root);
    nameCombo->setEditText(QString());
    if (qEnvironmentVariableIsSet("FC_FIND_PANEL_PREVIEW"))
    {
        panel.grab().save(qEnvironmentVariable("FC_FIND_PANEL_PREVIEW"));
    }

    QPushButton* findButton = nullptr;
    for (QPushButton* button : panel.findChildren<QPushButton*>())
    {
        if (button->text() == QStringLiteral("Find") || button->text() == QStringLiteral("Stop"))
        {
            findButton = button;
        }
    }
    QVERIFY(findButton != nullptr);
    QTableView* results = panel.findChild<QTableView*>();
    QVERIFY(results != nullptr);

    // The panel is scrollable and the form/results boundary is user-resizable.
    auto* scroll = panel.findChild<QScrollArea*>(QStringLiteral("fcFindScrollArea"));
    QVERIFY(scroll != nullptr);
    QVERIFY(scroll->verticalScrollBar() != nullptr);
    auto* splitter = panel.findChild<QSplitter*>(QStringLiteral("fcFindSplitter"));
    QVERIFY(splitter != nullptr);
    QCOMPARE(splitter->count(), 2);
    QVERIFY(splitter->sizes().size() == 2);

    findButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(results->model()->rowCount() > 0 && findButton->text() == QStringLiteral("Find"),
                             8000);
    QCOMPARE(results->model()->rowCount(), 7);
    if (qEnvironmentVariableIsSet("FC_FIND_PANEL_PREVIEW_RESULTS"))
    {
        panel.resize(1180, 420);
        QTest::qWait(80);
        panel.grab().save(qEnvironmentVariable("FC_FIND_PANEL_PREVIEW_RESULTS"));
    }

    // Wildcard search: only .exe files, and the old results are cleared.
    nameCombo->setEditText(QStringLiteral("*exe"));
    findButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(results->model()->rowCount() == 2 && findButton->text() == QStringLiteral("Find"), 8000);

    // Prefix search returns the matching folder and files ("free", "file.*").
    nameCombo->setEditText(QStringLiteral("f"));
    findButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(results->model()->rowCount() == 3 && findButton->text() == QStringLiteral("Find"), 8000);

    // "a" matches the asm folder only (not youaregood.exe).
    nameCombo->setEditText(QStringLiteral("a"));
    findButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(results->model()->rowCount() == 1 && findButton->text() == QStringLiteral("Find"), 8000);

    // Folders only.
    nameCombo->setEditText(QStringLiteral("c"));
    typeCombo->setCurrentIndex(typeCombo->findText(QStringLiteral("Folders only")));
    findButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(results->model()->rowCount() == 1 && findButton->text() == QStringLiteral("Find"), 8000);

    // Contains: Partial match is enabled and changes literal content matching.
    auto* containsCombo = panel.findChild<QComboBox*>(QStringLiteral("fcContainsCombo"));
    auto* containsPartial = panel.findChild<QCheckBox*>(QStringLiteral("fcContainsPartial"));
    QVERIFY(containsCombo != nullptr);
    QVERIFY(containsPartial != nullptr);
    QVERIFY(containsPartial->isEnabled());
    QVERIFY(containsPartial->isChecked());
    typeCombo->setCurrentIndex(typeCombo->findText(QStringLiteral("Files only")));
    nameCombo->setEditText(QString());
    containsCombo->setEditText(QStringLiteral("payload"));
    findButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(results->model()->rowCount() == 3 && findButton->text() == QStringLiteral("Find"), 8000);
    containsPartial->setChecked(false);
    QVERIFY(!containsPartial->isChecked());
    findButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(results->model()->rowCount() == 2 && findButton->text() == QStringLiteral("Find"), 8000);
    containsPartial->setChecked(true);
}

void PanelWidgetTest::findPanelCtrlFEndToEnd()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    for (const QString& dir : {QStringLiteral("asm"), QStringLiteral("free"), QStringLiteral("lol"),
                               QStringLiteral("cool")})
    {
        QVERIFY(QDir(root).mkdir(dir));
    }
    for (const QString& file : {QStringLiteral("file.exe"), QStringLiteral("file.dll"),
                                QStringLiteral("youaregood.exe")})
    {
        QFile out(QDir(root).filePath(file));
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write("payload");
    }

    fc::MainWindow window;
    window.resize(1280, 760);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.openPath(root);

    // The active panel loads the temporary folder.
    fc::PanelWidget* panel = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&] {
            for (fc::PanelWidget* candidate : window.findChildren<fc::PanelWidget*>())
            {
                if (QDir::cleanPath(candidate->currentPath())
                        .compare(QDir::cleanPath(root), Qt::CaseInsensitive)
                    == 0)
                {
                    panel = candidate;
                    return true;
                }
            }
            return false;
        })(),
        10000);
    QVERIFY(panel != nullptr);
    const auto visibleNames = [panel] {
        QStringList names;
        for (int row = 0; row < panel->model()->rowCount(); ++row)
        {
            if (panel->model()->isUpRow(row))
            {
                continue;
            }
            names.append(panel->model()->index(row, 0).data().toString());
        }
        names.sort();
        return names;
    };
    QTRY_COMPARE_WITH_TIMEOUT(visibleNames().size(), 7, 8000);

    // Ctrl+F opens the Find panel dock and focuses its Name field.
    QTest::keyClick(&window, Qt::Key_F, Qt::ControlModifier);
    QDockWidget* dock = window.findChild<QDockWidget*>(QStringLiteral("findDock"));
    QVERIFY(dock != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(dock->isVisible(), 3000);
    auto* findPanel = window.findChild<fc::FindPanel*>();
    QVERIFY(findPanel != nullptr);

    QComboBox* nameCombo = nullptr;
    for (QComboBox* combo : findPanel->findChildren<QComboBox*>())
    {
        if (combo->isEditable() && combo->accessibleName() == QStringLiteral("Name"))
        {
            nameCombo = combo;
        }
    }
    QVERIFY(nameCombo != nullptr);

    // Typing filters the panel immediately: prefix, wildcard and regex.
    nameCombo->setEditText(QStringLiteral("a"));
    QTRY_COMPARE_WITH_TIMEOUT(visibleNames(), QStringList({QStringLiteral("asm")}), 3000);

    nameCombo->setEditText(QStringLiteral("*exe"));
    QTRY_COMPARE_WITH_TIMEOUT(visibleNames(),
                              QStringList({QStringLiteral("file.exe"), QStringLiteral("youaregood.exe")}), 3000);

    nameCombo->setEditText(QStringLiteral("^file\\.(exe|dll)$"));
    QTRY_COMPARE_WITH_TIMEOUT(visibleNames(),
                              QStringList({QStringLiteral("file.dll"), QStringLiteral("file.exe")}), 3000);

    // Clearing the field restores every entry (files and folders).
    nameCombo->setEditText(QString());
    QTRY_COMPARE_WITH_TIMEOUT(visibleNames().size(), 7, 3000);

    // Escape hides the panel again and drops the filter.
    nameCombo->setEditText(QStringLiteral("asm"));
    QTRY_COMPARE_WITH_TIMEOUT(visibleNames(), QStringList({QStringLiteral("asm")}), 3000);
    QTest::keyClick(nameCombo->lineEdit(), Qt::Key_Escape);
    QTRY_VERIFY_WITH_TIMEOUT(!dock->isVisible(), 3000);
    QTRY_COMPARE_WITH_TIMEOUT(visibleNames().size(), 7, 3000);
}

void PanelWidgetTest::typedFilterDoesNotOpenFolders()
{
    withTemporaryPanelProfile([] {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString root = temp.path();
        for (const QString& dir : {QStringLiteral("asm"), QStringLiteral("free"), QStringLiteral("lol"),
                                   QStringLiteral("cool")})
        {
            QVERIFY(QDir(root).mkdir(dir));
        }
        for (const QString& file : {QStringLiteral("file.exe"), QStringLiteral("file.dll"),
                                    QStringLiteral("youaregood.exe")})
        {
            QFile out(QDir(root).filePath(file));
            QVERIFY(out.open(QIODevice::WriteOnly));
            out.write("payload");
        }

        fc::IconService icons;
        fc::PanelWidget panel(&icons);
        panel.resize(800, 500);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        panel.navigateTo(root);
        QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 8, 8000); // 7 entries + ".."

        const auto visibleNames = [&panel] {
            QStringList names;
            for (int row = 0; row < panel.model()->rowCount(); ++row)
            {
                if (panel.model()->isUpRow(row))
                {
                    continue;
                }
                names.append(panel.model()->index(row, 0).data().toString());
            }
            names.sort();
            return names;
        };
        QCOMPARE(visibleNames().size(), 7);

        auto* view = panel.findChild<QTableView*>();
        QVERIFY(view != nullptr);
        view->setFocus();
        QVERIFY(view->hasFocus());

        // Typing filters the current listing; it never opens the folder.
        // Type-to-filter is leading-edge with a ~130 ms coalescing window, so the
        // tail of a burst lands after the debounce timer fires.
        QTest::keyClicks(view, QStringLiteral("a"));
        QTRY_COMPARE_WITH_TIMEOUT(panel.nameFilter().pattern(), QStringLiteral("a"), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(visibleNames(), QStringList({QStringLiteral("asm")}), 3000);
        QCOMPARE(panel.currentPath(), root);

        QTest::keyClicks(view, QStringLiteral("sm"));
        QTRY_COMPARE_WITH_TIMEOUT(panel.nameFilter().pattern(), QStringLiteral("asm"), 3000);
        QCOMPARE(panel.currentPath(), root);

        QTest::keyClick(view, Qt::Key_Backspace);
        QTRY_COMPARE_WITH_TIMEOUT(panel.nameFilter().pattern(), QStringLiteral("as"), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(visibleNames(), QStringList({QStringLiteral("asm")}), 3000);

        // Escape drops the pattern and restores the whole listing.
        QTest::keyClick(view, Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(panel.nameFilter().isEmpty(), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(visibleNames().size(), 7, 3000);

        // Full regex typed directly in the panel.
        QTest::keyClicks(view, QStringLiteral("^file"));
        QTRY_COMPARE_WITH_TIMEOUT(panel.nameFilter().pattern(), QStringLiteral("^file"), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(visibleNames(),
                                  QStringList({QStringLiteral("file.dll"), QStringLiteral("file.exe")}), 3000);
        QCOMPARE(panel.currentPath(), root);
    });
}

void PanelWidgetTest::typedFilterPreservesSelectionAndCursor()
{
    withTemporaryPanelProfile([] {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString root = temp.path();
        for (int i = 0; i < 12; ++i)
        {
            const QString name = QStringLiteral("%1_%2.txt")
                                     .arg(i < 6 ? QStringLiteral("alpha") : QStringLiteral("beta"))
                                     .arg(i, 2, 10, QLatin1Char('0'));
            QFile out(QDir(root).filePath(name));
            QVERIFY(out.open(QIODevice::WriteOnly));
            out.write("payload");
        }

        fc::IconService icons;
        fc::PanelWidget panel(&icons);
        panel.resize(800, 400);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        panel.navigateTo(root);
        QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 13, 8000); // 12 files + ".."

        auto* view = panel.findChild<QTableView*>();
        QVERIFY(view != nullptr);
        view->setFocus();
        QVERIFY(view->hasFocus());

        const auto rowOf = [&panel](const QString& name) {
            for (int row = 0; row < panel.model()->rowCount(); ++row)
            {
                if (panel.model()->nameView(panel.model()->index(row, fc::FileTableModel::NameColumn))
                    == QStringView(name))
                {
                    return row;
                }
            }
            return -1;
        };
        const QString keptName = QStringLiteral("beta_09.txt");
        const QString keptPath = QDir::cleanPath(QDir(root).filePath(keptName));
        const int keptRow = rowOf(keptName);
        QVERIFY(keptRow > 0);
        const QModelIndex keptIndex = panel.model()->index(keptRow, fc::FileTableModel::NameColumn);
        view->selectionModel()->setCurrentIndex(keptIndex, QItemSelectionModel::NoUpdate);
        view->selectionModel()->select(keptIndex, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        QCOMPARE(panel.selectedPaths(), QStringList{keptPath});
        QCOMPARE(panel.currentItemPath(), keptPath);

        // Typing a filter that still matches the marked file keeps the mark and
        // the cursor on it (incremental row removal must not reset the view).
        QTest::keyClicks(view, QStringLiteral("beta"));
        QTRY_COMPARE_WITH_TIMEOUT(panel.nameFilter().pattern(), QStringLiteral("beta"), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 7, 3000); // 6 beta + ".."
        QCOMPARE(panel.selectedPaths(), QStringList{keptPath});
        QCOMPARE(panel.currentItemPath(), keptPath);
        QCOMPARE(panel.model()->listingTotals().fileCount, 6);
        QCOMPARE(panel.model()->listingTotals().dirCount, 0);

        // Narrowing to a pattern that hides the cursor row moves the cursor to the
        // nearest visible entry instead of leaving it on a missing row.
        QTest::keyClick(view, Qt::Key_Escape); // immediate clear
        QTRY_VERIFY_WITH_TIMEOUT(panel.nameFilter().isEmpty(), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 13, 3000);
        QTest::keyClicks(view, QStringLiteral("alpha"));
        QTRY_COMPARE_WITH_TIMEOUT(panel.nameFilter().pattern(), QStringLiteral("alpha"), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 7, 3000); // 6 alpha + ".."
        QVERIFY(panel.selectedPaths().isEmpty());
        const QString cursorPath = panel.currentItemPath();
        QVERIFY(cursorPath.startsWith(QDir::cleanPath(root) + QStringLiteral("/alpha_")));
    });
}

void PanelWidgetTest::typedFilterInvalidPatternMarksBadgeOnly()
{
    withTemporaryPanelProfile([] {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString root = temp.path();
        QVERIFY(QDir(root).mkdir(QStringLiteral("asm")));
        QVERIFY(QDir(root).mkdir(QStringLiteral("free")));
        for (const QString& file : {QStringLiteral("file.exe"), QStringLiteral("youaregood.exe")})
        {
            QFile out(QDir(root).filePath(file));
            QVERIFY(out.open(QIODevice::WriteOnly));
            out.write("payload");
        }

        fc::IconService icons;
        fc::PanelWidget panel(&icons);
        panel.resize(800, 400);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        panel.navigateTo(root);
        QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 5, 8000); // 4 entries + ".."

        auto* view = panel.findChild<QTableView*>();
        QVERIFY(view != nullptr);
        view->setFocus();
        QVERIFY(view->hasFocus());
        auto* badge = panel.findChild<QLabel*>(QStringLiteral("fcTypeFilterBadge"));
        QVERIFY(badge != nullptr);
        QVERIFY(!badge->isVisible());

        // An invalid regex is reported on the badge but never applied to the
        // model: the listing stays visible instead of going blank.
        QTest::keyClicks(view, QStringLiteral("("));
        QTRY_COMPARE_WITH_TIMEOUT(panel.nameFilter().pattern(), QStringLiteral("("), 3000);
        QVERIFY(!panel.nameFilter().isValid());
        QVERIFY(panel.model()->nameFilter().isEmpty());
        QCOMPARE(panel.model()->rowCount(), 5);
        QTRY_VERIFY_WITH_TIMEOUT(badge->isVisible(), 3000);
        QVERIFY(badge->text().contains(QStringLiteral("invalid"), Qt::CaseInsensitive));
        QVERIFY(!badge->toolTip().isEmpty());

        // Completing the expression makes it valid and applies the filter.
        QTest::keyClicks(view, QStringLiteral("a)"));
        QTRY_COMPARE_WITH_TIMEOUT(panel.nameFilter().pattern(), QStringLiteral("(a)"), 3000);
        QVERIFY(panel.nameFilter().isValid());
        QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 3, 3000); // ".." + asm + youaregood.exe
        QTRY_VERIFY_WITH_TIMEOUT(!badge->text().contains(QStringLiteral("invalid"), Qt::CaseInsensitive), 3000);

        // Escape clears the filter and hides the badge immediately.
        QTest::keyClick(view, Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(panel.nameFilter().isEmpty(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!badge->isVisible(), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 5, 3000);
    });
}

void PanelWidgetTest::typedFilterSyncsWithFindPanel()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    for (const QString& dir : {QStringLiteral("asm"), QStringLiteral("free")})
    {
        QVERIFY(QDir(root).mkdir(dir));
    }
    for (const QString& file : {QStringLiteral("file.exe"), QStringLiteral("file.dll")})
    {
        QFile out(QDir(root).filePath(file));
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write("payload");
    }

    fc::MainWindow window;
    window.resize(1280, 760);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.openPath(root);

    fc::PanelWidget* panel = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(
        ([&] {
            for (fc::PanelWidget* candidate : window.findChildren<fc::PanelWidget*>())
            {
                if (QDir::cleanPath(candidate->currentPath())
                        .compare(QDir::cleanPath(root), Qt::CaseInsensitive)
                    == 0)
                {
                    panel = candidate;
                    return true;
                }
            }
            return false;
        })(),
        10000);
    QVERIFY(panel != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(panel->model()->rowCount(), 5, 8000);

    QTest::keyClick(&window, Qt::Key_F, Qt::ControlModifier);
    QDockWidget* dock = window.findChild<QDockWidget*>(QStringLiteral("findDock"));
    QVERIFY(dock != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(dock->isVisible(), 3000);
    auto* findPanel = window.findChild<fc::FindPanel*>();
    QVERIFY(findPanel != nullptr);
    QComboBox* nameCombo = nullptr;
    for (QComboBox* combo : findPanel->findChildren<QComboBox*>())
    {
        if (combo->isEditable() && combo->accessibleName() == QStringLiteral("Name"))
        {
            nameCombo = combo;
        }
    }
    QVERIFY(nameCombo != nullptr);

    // Type-to-filter in the panel is reflected in the Find panel's Name field.
    auto* view = panel->findChild<QTableView*>();
    QVERIFY(view != nullptr);
    view->setFocus();
    QTest::keyClicks(view, QStringLiteral("f"));
    QTRY_COMPARE_WITH_TIMEOUT(panel->nameFilter().pattern(), QStringLiteral("f"), 3000);
    QTRY_COMPARE_WITH_TIMEOUT(nameCombo->currentText(), QStringLiteral("f"), 3000);
    QTRY_COMPARE_WITH_TIMEOUT(panel->model()->rowCount(), 4, 3000); // ".." + free, file.exe, file.dll

    // The coalesced tail of a burst syncs too.
    QTest::keyClicks(view, QStringLiteral("i"));
    QTRY_COMPARE_WITH_TIMEOUT(panel->nameFilter().pattern(), QStringLiteral("fi"), 3000);
    QTRY_COMPARE_WITH_TIMEOUT(nameCombo->currentText(), QStringLiteral("fi"), 3000);

    // Escape clears the typed filter and the mirrored Find field.
    QTest::keyClick(view, Qt::Key_Escape);
    QTRY_VERIFY_WITH_TIMEOUT(panel->nameFilter().isEmpty(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(nameCombo->currentText().isEmpty(), 3000);
    QTRY_COMPARE_WITH_TIMEOUT(panel->model()->rowCount(), 5, 3000);
}

void PanelWidgetTest::typedFilterInTreeListMode()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    for (const QString& dir : {QStringLiteral("asm"), QStringLiteral("free"), QStringLiteral("lol")})
    {
        QVERIFY(QDir(root).mkdir(dir));
    }
    for (const QString& file : {QStringLiteral("file.exe"), QStringLiteral("youaregood.exe")})
    {
        QFile out(QDir(root).filePath(file));
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write("payload");
    }

    fc::IconService icons;
    fc::PanelWidget panel(&icons);
    panel.resize(800, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    panel.navigateTo(root);
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 6, 8000); // 5 entries + ".."

    panel.restoreViewMode(fc::PanelWidget::TreeListMode);
    QCOMPARE(panel.currentViewMode(), static_cast<int>(fc::PanelWidget::TreeListMode));
    QTreeView* treeView = nullptr;
    for (QTreeView* candidate : panel.findChildren<QTreeView*>())
    {
        if (qobject_cast<fc::DirectoryTreeListModel*>(candidate->model()) != nullptr)
        {
            treeView = candidate;
            break;
        }
    }
    QVERIFY(treeView != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(treeView->model()->rowCount(), 5, 5000);

    // Filtering in TreeListMode narrows both the model and the tree root.
    panel.setNameFilter(fc::NameFilter(QStringLiteral("a")));
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 2, 3000); // ".." + asm
    QTRY_COMPARE_WITH_TIMEOUT(treeView->model()->rowCount(), 1, 3000); // asm
    QCOMPARE(treeView->model()->index(0, 0).data(Qt::DisplayRole).toString(), QStringLiteral("asm"));

    // No matches keeps the ".." row only and empties the tree without crashing.
    panel.setNameFilter(fc::NameFilter(QStringLiteral("zzz")));
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 1, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(treeView->model()->rowCount(), 0, 3000);

    // Clearing restores the full listing.
    panel.setNameFilter(fc::NameFilter());
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 6, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(treeView->model()->rowCount(), 5, 3000);
}

void PanelWidgetTest::pendingSelectRevealsHiddenTargets()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    for (const QString& file : {QStringLiteral("a.txt"), QStringLiteral("b.txt")})
    {
        QFile out(QDir(root).filePath(file));
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write("payload");
    }
    QVERIFY(QDir(root).mkdir(QStringLiteral("sub")));

    fc::IconService icons;
    fc::PanelWidget panel(&icons);
    panel.restoreViewMode(fc::PanelWidget::DetailsMode);
    panel.resize(800, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    panel.navigateTo(root);
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 4, 8000); // ".." + sub + a.txt + b.txt

    // 1. Target hidden by the live name filter: queueing it clears the
    //    filter and selects the row instead of dropping the pending target.
    panel.setNameFilter(fc::NameFilter(QStringLiteral("^a")));
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 2, 3000); // ".." + a.txt
    const QString bPath = QDir::cleanPath(QDir(root).filePath(QStringLiteral("b.txt")));
    panel.queueSelectPath(bPath);
    QTRY_COMPARE_WITH_TIMEOUT(panel.selectedPaths(), QStringList{bPath}, 3000);
    QVERIFY(panel.nameFilter().isEmpty());

    // 2. Target hidden by a base filter: folders stay visible under an
    //    extension filter, while the non-matching file is transiently
    //    revealed for the pending selection (and the reveal is not persisted).
    QFile data(QDir(root).filePath(QStringLiteral("data.bin")));
    QVERIFY(data.open(QIODevice::WriteOnly));
    data.write("payload");
    data.close();
    panel.refresh();
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 5, 5000); // ".." + sub + 3 files
    panel.model()->setExtensionFilter({QStringLiteral("txt")});
    // Folders stay visible under an extension filter; non-matching files go.
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 4, 3000); // ".." + sub + a.txt + b.txt
    const QString dataPath = QDir::cleanPath(QDir(root).filePath(QStringLiteral("data.bin")));
    QVERIFY(panel.model()->rowForPath(dataPath) < 0);
    panel.queueSelectPath(dataPath);
    QTRY_COMPARE_WITH_TIMEOUT(panel.selectedPaths(), QStringList{dataPath}, 3000);
    QVERIFY(!panel.model()->transientRevealPath().isEmpty());
    panel.model()->setExtensionFilter({QStringLiteral("bin")});
    QVERIFY(panel.model()->transientRevealPath().isEmpty());
}

void PanelWidgetTest::pendingSelectSurvivesReload()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    QFile a(QDir(root).filePath(QStringLiteral("a.txt")));
    QVERIFY(a.open(QIODevice::WriteOnly));
    a.write("payload");
    a.close();

    fc::IconService icons;
    fc::PanelWidget panel(&icons);
    panel.restoreViewMode(fc::PanelWidget::DetailsMode);
    panel.resize(800, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    panel.navigateTo(root);
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 2, 8000); // ".." + a.txt

    // The target arrives with a watcher/manual reload after the pending
    // select was queued: a failed attempt must not drop it.
    const QString bPath = QDir::cleanPath(QDir(root).filePath(QStringLiteral("b.txt")));
    {
        QFile b(bPath);
        QVERIFY(b.open(QIODevice::WriteOnly));
        b.write("payload");
    }
    panel.queueSelectPath(bPath);
    QVERIFY(panel.selectedPaths().isEmpty());
    panel.refresh();
    QTRY_COMPARE_WITH_TIMEOUT(panel.selectedPaths(), QStringList{bPath}, 5000);
}

void PanelWidgetTest::navigationDoesNotFlashOldFilter()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    for (const QString& file : {QStringLiteral("a.txt"), QStringLiteral("b.txt")})
    {
        QFile out(QDir(root).filePath(file));
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write("payload");
    }
    const QString sub = QDir(root).filePath(QStringLiteral("sub"));
    QVERIFY(QDir(root).mkdir(QStringLiteral("sub")));
    QFile c(QDir(sub).filePath(QStringLiteral("c.txt")));
    QVERIFY(c.open(QIODevice::WriteOnly));
    c.write("payload");
    c.close();

    fc::IconService icons;
    fc::PanelWidget panel(&icons);
    panel.restoreViewMode(fc::PanelWidget::DetailsMode);
    panel.resize(800, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));
    panel.navigateTo(root);
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 4, 8000); // ".." + sub + a.txt + b.txt
    panel.setNameFilter(fc::NameFilter(QStringLiteral("^a")));
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 2, 3000); // ".." + a.txt

    // Navigation clears the filter in-flight: the still displayed old
    // snapshot must stay filtered until the new listing replaces it.
    const QString cPath = QDir::cleanPath(QDir(sub).filePath(QStringLiteral("c.txt")));
    panel.navigateTo(sub);
    QCOMPARE(panel.model()->rowCount(), 2);
    QTRY_VERIFY_WITH_TIMEOUT(panel.model()->rowForPath(cPath) >= 0, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(panel.model()->rowCount(), 2, 5000); // ".." + c.txt
    QVERIFY(panel.nameFilter().isEmpty());
}

QTEST_MAIN(PanelWidgetTest)
#include "tst_panelwidget.moc"
