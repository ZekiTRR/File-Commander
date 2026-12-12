#pragma once

#include <QDialog>
#include <QString>

#include <cstdint>
#include <memory>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableView;
class QTabWidget;
class QTimer;

namespace fc {

// Disk cleanup tools in one dialog.
// Three tabs share a single cancellable scan of the chosen root folder:
// old/temporary files, file-type aggregates, and volume information.
// The scan runs on the global thread pool and reports progress through
// atomic counters that the UI polls; closing the dialog cancels it and
// late results are dropped by a generation guard.
class DiskToolsDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit DiskToolsDialog(const QString& initialDirectory, QWidget* parent = nullptr);
    ~DiskToolsDialog() override;

signals:
    void openPathRequested(const QString& path);

protected:
    void done(int result) override;

private:
    struct ScanContext;
    class OldFilesModel;
    class FileTypeModel;

    static std::shared_ptr<ScanContext> runScan(std::shared_ptr<ScanContext> context);

    void browseDirectory();
    void startScan();
    void stopScan();
    void discardScan();
    void updateRunningState(bool running);
    void pollProgress();
    void onScanFinished(const std::shared_ptr<ScanContext>& context);
    void refreshOldResults();
    void refreshFileTypeResults();
    void openContainingFolder(int row);
    void deleteSelected();
    [[nodiscard]] QString currentRootPath() const;
    void refreshVolumes();
    void updateVolumeInfo();

    QLineEdit* m_rootEdit = nullptr;              // NOLINT: Qt-parented widget
    QPushButton* m_browseButton = nullptr;        // NOLINT: Qt-parented widget
    QPushButton* m_scanButton = nullptr;          // NOLINT: Qt-parented widget
    QPushButton* m_stopButton = nullptr;          // NOLINT: Qt-parented widget
    QLabel* m_progressLabel = nullptr;            // NOLINT: Qt-parented widget
    QTabWidget* m_tabs = nullptr;                 // NOLINT: Qt-parented widget

    QSpinBox* m_maxAgeSpin = nullptr;             // NOLINT: Qt-parented widget
    QSpinBox* m_minSizeSpin = nullptr;            // NOLINT: Qt-parented widget
    QCheckBox* m_temporaryCheck = nullptr;        // NOLINT: Qt-parented widget
    QLabel* m_oldSummaryLabel = nullptr;          // NOLINT: Qt-parented widget
    QTableView* m_oldView = nullptr;              // NOLINT: Qt-parented widget
    OldFilesModel* m_oldModel = nullptr;          // NOLINT: Qt-parented object
    QPushButton* m_openFolderButton = nullptr;    // NOLINT: Qt-parented widget
    QPushButton* m_deleteButton = nullptr;        // NOLINT: Qt-parented widget

    QLabel* m_typeSummaryLabel = nullptr;         // NOLINT: Qt-parented widget
    QTableView* m_typeView = nullptr;             // NOLINT: Qt-parented widget
    FileTypeModel* m_typeModel = nullptr;         // NOLINT: Qt-parented object

    QComboBox* m_volumeCombo = nullptr;           // NOLINT: Qt-parented widget
    QPushButton* m_refreshVolumesButton = nullptr; // NOLINT: Qt-parented widget
    QLabel* m_volumeRootValue = nullptr;          // NOLINT: Qt-parented widget
    QLabel* m_volumeNameValue = nullptr;          // NOLINT: Qt-parented widget
    QLabel* m_volumeFileSystemValue = nullptr;    // NOLINT: Qt-parented widget
    QLabel* m_volumeSerialValue = nullptr;        // NOLINT: Qt-parented widget
    QLabel* m_volumeTotalValue = nullptr;         // NOLINT: Qt-parented widget
    QLabel* m_volumeFreeValue = nullptr;          // NOLINT: Qt-parented widget
    QLabel* m_volumeAvailableValue = nullptr;     // NOLINT: Qt-parented widget
    QLabel* m_volumeReadyValue = nullptr;         // NOLINT: Qt-parented widget

    QTimer* m_pollTimer = nullptr;                // NOLINT: Qt-parented object
    std::shared_ptr<ScanContext> m_context;
    std::uint64_t m_generation = 0;
    bool m_scanRunning = false;
    bool m_hasResults = false;
};

} // namespace fc
