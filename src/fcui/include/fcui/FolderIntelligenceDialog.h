#pragma once

#include <QDialog>
#include <QElapsedTimer>
#include <QString>

#include <cstdint>
#include <memory>

class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QTableView;
class QTabWidget;
class QTimer;

namespace fc {

// Folder intelligence for one directory: totals, largest/oldest/newest file,
// top extensions, age buckets, SHA-256-verified duplicate groups, a media
// summary (image dimensions sampled through the shell property store), and
// Git branch/status lines when the folder belongs to a repository.
//
// The whole analysis runs on the global thread pool (snapshot read via
// fcwin readDirectory/readDirectoryRecursive, duplicate hashing, media
// sampling and the git calls included). The UI polls atomic counters every
// 200 ms; closing the dialog cancels cooperatively and late results are
// dropped by a generation guard, following DiskAnalyzerDialog/DiskToolsDialog.
class FolderIntelligenceDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit FolderIntelligenceDialog(const QString& directory, QWidget* parent = nullptr);
    ~FolderIntelligenceDialog() override;

signals:
    void openPathRequested(const QString& path);

protected:
    void done(int result) override;

private:
    struct ScanContext;
    class ExtensionModel;
    class AgeModel;
    class DuplicateModel;

    static std::shared_ptr<ScanContext> runScan(std::shared_ptr<ScanContext> context);

    void startAnalysis();
    void requestCancel();
    void discardScan();
    void updateRunningState(bool running);
    void pollProgress();
    void onScanFinished(const std::shared_ptr<ScanContext>& context);
    void openDuplicateFolder(int row);

    QString m_directory;
    std::shared_ptr<ScanContext> m_context;
    std::uint64_t m_generation = 0;
    bool m_scanRunning = false;
    QElapsedTimer m_elapsed;

    QCheckBox* m_includeSubdirectoriesCheck = nullptr;  // NOLINT: Qt-parented widget
    QPushButton* m_analyzeButton = nullptr;             // NOLINT: Qt-parented widget
    QPushButton* m_cancelButton = nullptr;              // NOLINT: Qt-parented widget
    QPushButton* m_closeButton = nullptr;               // NOLINT: Qt-parented widget
    QLabel* m_directoryLabel = nullptr;                 // NOLINT: Qt-parented widget
    QLabel* m_progressLabel = nullptr;                  // NOLINT: Qt-parented widget
    QProgressBar* m_progressBar = nullptr;              // NOLINT: Qt-parented widget
    QTabWidget* m_tabs = nullptr;                       // NOLINT: Qt-parented widget

    QLabel* m_filesValue = nullptr;         // NOLINT: Qt-parented widget
    QLabel* m_foldersValue = nullptr;       // NOLINT: Qt-parented widget
    QLabel* m_totalSizeValue = nullptr;     // NOLINT: Qt-parented widget
    QLabel* m_largestFileValue = nullptr;   // NOLINT: Qt-parented widget
    QLabel* m_oldestFileValue = nullptr;    // NOLINT: Qt-parented widget
    QLabel* m_newestFileValue = nullptr;    // NOLINT: Qt-parented widget
    QLabel* m_emptyFoldersValue = nullptr;  // NOLINT: Qt-parented widget
    QLabel* m_readErrorsValue = nullptr;    // NOLINT: Qt-parented widget

    QLabel* m_extensionSummaryLabel = nullptr;   // NOLINT: Qt-parented widget
    QTableView* m_extensionView = nullptr;       // NOLINT: Qt-parented widget
    ExtensionModel* m_extensionModel = nullptr;  // NOLINT: Qt-parented object

    QTableView* m_ageView = nullptr;  // NOLINT: Qt-parented widget
    AgeModel* m_ageModel = nullptr;   // NOLINT: Qt-parented object

    QLabel* m_duplicateSummaryLabel = nullptr;   // NOLINT: Qt-parented widget
    QTableView* m_duplicateView = nullptr;       // NOLINT: Qt-parented widget
    DuplicateModel* m_duplicateModel = nullptr;  // NOLINT: Qt-parented object

    QPlainTextEdit* m_mediaGitEdit = nullptr;  // NOLINT: Qt-parented widget

    QTimer* m_pollTimer = nullptr;  // NOLINT: Qt-parented object
};

} // namespace fc
