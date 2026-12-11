#pragma once

#include <QDialog>
#include <QString>

#include <atomic>
#include <memory>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QStandardItemModel;
class QTableView;
class QTabWidget;

namespace fc {

class StringsTableModel;

// Developer-tools inspector for a single file.
//
// Tabs: Overview (name, size, modified, signature type, MIME guess, Shannon
// entropy, first 64 bytes), PE (DOS/NT/optional headers, sections, imports),
// Strings (ASCII and UTF-16LE runs with a filter) and Signature (magic-byte
// detection table).
//
// The file is read (at most 64 MB) and fully analysed on the global thread
// pool; the UI thread only renders the finished result. Closing the dialog
// asks the worker to stop and a generation guard drops results that arrive
// after the dialog is gone.
class DeveloperToolsDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit DeveloperToolsDialog(const QString& path, QWidget* parent = nullptr);
    ~DeveloperToolsDialog() override;

protected:
    void done(int result) override;

private:
    struct LoadResult;

    static std::shared_ptr<LoadResult> loadFile(const QString& path,
                                               const std::shared_ptr<std::atomic_bool>& cancelled);

    void startLoading();
    void applyResult(const std::shared_ptr<LoadResult>& result);
    void showLoadError(const QString& message);
    void cancelLoading();

    QString m_path;
    quint64 m_generation = 0;
    std::shared_ptr<std::atomic_bool> m_cancelled;

    QLabel* m_statusLabel = nullptr;                // NOLINT: Qt-parented widget
    QTabWidget* m_tabs = nullptr;                   // NOLINT: Qt-parented widget
    QPlainTextEdit* m_overviewView = nullptr;       // NOLINT: Qt-parented widget
    QLabel* m_peStatusLabel = nullptr;              // NOLINT: Qt-parented widget
    QPlainTextEdit* m_peHeaderView = nullptr;       // NOLINT: Qt-parented widget
    QPlainTextEdit* m_peDetailsView = nullptr;      // NOLINT: Qt-parented widget
    QPlainTextEdit* m_securityView = nullptr;       // NOLINT: Qt-parented widget
    QPlainTextEdit* m_signatureInfoView = nullptr;  // NOLINT: Qt-parented widget
    QTableView* m_peSectionsView = nullptr;         // NOLINT: Qt-parented widget
    QStandardItemModel* m_peSectionsModel = nullptr; // NOLINT: Qt-parented object
    QPlainTextEdit* m_peImportsView = nullptr;      // NOLINT: Qt-parented widget
    QLineEdit* m_stringsFilter = nullptr;           // NOLINT: Qt-parented widget
    QTableView* m_stringsView = nullptr;            // NOLINT: Qt-parented widget
    StringsTableModel* m_stringsModel = nullptr;    // NOLINT: Qt-parented object
    QTableView* m_signatureView = nullptr;          // NOLINT: Qt-parented widget
    QStandardItemModel* m_signatureModel = nullptr; // NOLINT: Qt-parented object
};

} // namespace fc
