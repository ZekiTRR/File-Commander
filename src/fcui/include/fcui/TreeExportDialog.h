#pragma once

#include <QDialog>
#include <QString>

#include <cstdint>
#include <memory>

class QCheckBox;
class QPlainTextEdit;
class QLabel;
class QPushButton;
class QSpinBox;

namespace fc {

class CancelSource;

// Exports a folder tree as indented plain text. The tree is built on a
// worker thread from a recursive DirectorySnapshot of the root path; the
// dialog shows a preview and offers copy-to-clipboard / save-to-file.
class TreeExportDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit TreeExportDialog(const QString& rootPath, QWidget* parent = nullptr);
    ~TreeExportDialog() override;

    TreeExportDialog(const TreeExportDialog&) = delete;
    TreeExportDialog& operator=(const TreeExportDialog&) = delete;
    TreeExportDialog(TreeExportDialog&&) = delete;
    TreeExportDialog& operator=(TreeExportDialog&&) = delete;

private:
    void done(int result) override;

    void startGeneration();
    void cancelGeneration();
    void updateControls();
    void copyToClipboard();
    void saveToFile();

    QString m_rootPath;
    QSpinBox* m_depthSpin = nullptr;
    QCheckBox* m_includeFilesCheck = nullptr;
    QCheckBox* m_includeSizesCheck = nullptr;
    QCheckBox* m_includeDatesCheck = nullptr;
    QPlainTextEdit* m_preview = nullptr;
    QLabel* m_progressLabel = nullptr;
    QPushButton* m_generateButton = nullptr;
    QPushButton* m_cancelButton = nullptr;
    QPushButton* m_copyButton = nullptr;
    QPushButton* m_saveButton = nullptr;

    std::shared_ptr<CancelSource> m_cancelSource;
    QString m_resultText;
    std::uint64_t m_generation = 0;
    bool m_running = false;
    bool m_hasResult = false;
};

} // namespace fc
