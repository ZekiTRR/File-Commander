#pragma once

#include <QDialog>
#include <QElapsedTimer>
#include <QString>

#include <cstdint>
#include <memory>

class QLabel;
class QProgressBar;
class QPushButton;
class QTableView;
class QTimer;

namespace fc {

class LargestFilesModel;
class TreemapWidget;

// Disk-space analyzer for a single directory tree.
//
// The recursive scan runs on the global thread pool and reports progress only
// through atomic counters; the UI polls them every 200 ms instead of receiving
// one signal per entry. Cancellation is cooperative and results that arrive
// after the dialog was closed are dropped by a generation guard. The final view
// is a drill-down squarified treemap plus a table of the largest files.
class DiskAnalyzerDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit DiskAnalyzerDialog(const QString& rootPath, QWidget* parent = nullptr);
    ~DiskAnalyzerDialog() override;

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
    QTableView* m_filesView = nullptr;         // NOLINT: Qt-parented widget
    TreemapWidget* m_treemap = nullptr;        // NOLINT: Qt-parented widget
    LargestFilesModel* m_filesModel = nullptr; // NOLINT: Qt-parented object
    QTimer* m_pollTimer = nullptr;             // NOLINT: Qt-parented object
};

} // namespace fc
