#pragma once

#include <QDialog>
#include <QElapsedTimer>
#include <QString>

#include <cstdint>
#include <memory>

class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QSplitter;
class QTableView;
class QTabWidget;
class QTimer;

namespace fc {

class DirectoriesModel;
class ExtensionLegendModel;
class LargestFilesModel;
class TreemapWidget;

// Disk-space analyzer for a single directory tree (WinDirStat-style).
//
// The recursive scan runs on a worker thread pool (parallel directory
// workers feeding a shared work queue) and reports progress only
// through atomic counters; the UI polls them every 200 ms instead of
// receiving one signal per entry. Cancellation is cooperative and
// results that arrive after the dialog was closed are dropped by a
// generation guard. The final view is a drill-down squarified treemap
// colored by file-extension rank (WinDirStat palette), an extension
// legend, a directories table and a largest-files table, with cleanup
// actions (open, terminal, recycle) via signals to the main window.
class DiskAnalyzerDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit DiskAnalyzerDialog(const QString& rootPath, QWidget* parent = nullptr);
    ~DiskAnalyzerDialog() override;

signals:
    // Cleanup handoff to the main window (queued recycle operation).
    void recycleRequested(const QStringList& paths);
    void terminalRequested(const QString& directory);
    void gitBashRequested(const QString& directory);

protected:
    void done(int result) override;

private:
    struct ScanContext;

    static std::shared_ptr<ScanContext> runScan(std::shared_ptr<ScanContext> context);

    void startScan();
    void requestCancel();
    void discardScan();
    void pollProgress();
    void onScanFinished(const std::shared_ptr<ScanContext>& context);
    void showDirectory(std::uint32_t directoryIndex);
    void navigateUp();
    void openContainingFolder(int row);
    // Context menus for treemap tiles / table rows (cleanup actions).
    void showItemContextMenu(const QPoint& globalPosition, const QString& path, bool isDirectory);
    void restartScan();

    QString m_rootPath;
    std::shared_ptr<ScanContext> m_context;
    std::uint64_t m_generation = 0;
    std::uint32_t m_currentDirectory = 0;
    bool m_scanRunning = false;
    QElapsedTimer m_elapsed;

    QLabel* m_summaryLabel = nullptr;          // NOLINT: Qt-parented widget
    QLabel* m_currentLabel = nullptr;          // NOLINT: Qt-parented widget
    QLabel* m_pathLabel = nullptr;             // NOLINT: Qt-parented widget
    QProgressBar* m_progress = nullptr;        // NOLINT: Qt-parented widget
    QPushButton* m_upButton = nullptr;         // NOLINT: Qt-parented widget
    QPushButton* m_cancelButton = nullptr;     // NOLINT: Qt-parented widget
    QPushButton* m_closeButton = nullptr;      // NOLINT: Qt-parented widget
    QPushButton* m_rescanButton = nullptr;     // NOLINT: Qt-parented widget
    QPushButton* m_browseButton = nullptr;     // NOLINT: Qt-parented widget
    QLineEdit* m_rootEdit = nullptr;           // NOLINT: Qt-parented widget
    QLineEdit* m_excludeEdit = nullptr;        // NOLINT: Qt-parented widget
    QTableView* m_filesView = nullptr;         // NOLINT: Qt-parented widget
    QTableView* m_dirsView = nullptr;          // NOLINT: Qt-parented widget
    QTableView* m_legendView = nullptr;        // NOLINT: Qt-parented widget
    QTabWidget* m_bottomTabs = nullptr;        // NOLINT: Qt-parented widget
    QSplitter* m_splitter = nullptr;           // NOLINT: Qt-parented widget
    TreemapWidget* m_treemap = nullptr;        // NOLINT: Qt-parented widget
    LargestFilesModel* m_filesModel = nullptr; // NOLINT: Qt-parented object
    DirectoriesModel* m_dirsModel = nullptr;   // NOLINT: Qt-parented object
    ExtensionLegendModel* m_legendModel = nullptr; // NOLINT: Qt-parented object
    QTimer* m_pollTimer = nullptr;             // NOLINT: Qt-parented object
};

} // namespace fc
