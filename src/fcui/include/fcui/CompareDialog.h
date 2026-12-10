#pragma once

#include "fccore/CancelToken.h"

#include <QAbstractTableModel>
#include <QDialog>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <memory>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QTableView;
class QTimer;

namespace fc {

// Classification of one relative path that exists in at least one tree.
enum class CompareStatus : std::uint8_t
{
    Identical,
    Different,
    OnlyLeft,
    OnlyRight,
};

// One row of the comparison result. Only the relative path and metadata are
// kept (never the full paths), so memory stays bounded on very large trees.
struct CompareEntry
{
    QString relativePath;
    std::uint64_t leftSize = 0;
    std::uint64_t rightSize = 0;
    std::int64_t leftModified = 0;
    std::int64_t rightModified = 0;
    CompareStatus status = CompareStatus::Identical;
    bool leftExists = false;
    bool rightExists = false;
    bool leftIsDirectory = false;
    bool rightIsDirectory = false;
};

// Read-only result table. Filtering and sorting are an index permutation over
// m_view; there is intentionally no proxy model.
class CompareTableModel final : public QAbstractTableModel
{
    Q_OBJECT

public:
    enum Column : int
    {
        PathColumn = 0,
        StatusColumn,
        LeftSizeColumn,
        RightSizeColumn,
        LeftModifiedColumn,
        RightModifiedColumn,
        ColumnCount
    };

    enum class Filter
    {
        All,
        Different,
        OnlyLeft,
        OnlyRight,
        Identical,
    };

    explicit CompareTableModel(QObject* parent = nullptr);

    void setEntries(std::vector<CompareEntry> entries);
    void setFilter(Filter filter);
    [[nodiscard]] Filter filter() const noexcept;
    [[nodiscard]] const CompareEntry& entryAt(int row) const;
    [[nodiscard]] int count() const;
    [[nodiscard]] int sourceRowCount() const;

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override;

private:
    [[nodiscard]] bool matches(CompareStatus status) const noexcept;
    [[nodiscard]] int compareEntries(int lhs, int rhs, int column) const noexcept;
    void rebuildView();
    void sortView();

    std::vector<CompareEntry> m_entries;
    std::vector<int> m_view;
    Filter m_filter = Filter::All;
    int m_sortColumn = PathColumn;
    Qt::SortOrder m_sortOrder = Qt::AscendingOrder;
};

// Directory compare and one-way sync dialog. Scanning, hashing and copying run
// on the global thread pool; the UI thread only aggregates posted progress.
class CompareDialog final : public QDialog
{
    Q_OBJECT

public:
    CompareDialog(const QString& leftPath, const QString& rightPath, QWidget* parent = nullptr);
    ~CompareDialog() override;

signals:
    // Emitted after files were copied so directory panels can refresh.
    void changed();

private:
    struct ProgressState;

    void reject() override;
    void browseInto(QLineEdit* edit);
    void swapPaths();
    void startScan();
    void stopScan();
    void startCopyTo(bool toRight);
    void synchronizeTo(bool toRight);
    void copyEntries(std::vector<CompareEntry> entries, bool toRight, bool skipIdentical);
    void cancelCopy();
    void updateControls();
    void updateProgressDisplay();
    void updateSummary();
    void handleScanFinished(std::vector<CompareEntry> entries,
                            int hashed,
                            int errors,
                            bool cancelled,
                            quint64 generation);
    void handleCopyFinished(int copied,
                            int failed,
                            bool cancelled,
                            const QStringList& failures,
                            quint64 generation);

    QLineEdit* m_leftEdit = nullptr;            // NOLINT: Qt-parented widget
    QLineEdit* m_rightEdit = nullptr;           // NOLINT: Qt-parented widget
    QPushButton* m_browseLeftButton = nullptr;  // NOLINT: Qt-parented widget
    QPushButton* m_browseRightButton = nullptr; // NOLINT: Qt-parented widget
    QPushButton* m_swapButton = nullptr;        // NOLINT: Qt-parented widget
    QCheckBox* m_subdirectoriesCheck = nullptr; // NOLINT: Qt-parented widget
    QCheckBox* m_hashCheck = nullptr;           // NOLINT: Qt-parented widget
    QLineEdit* m_exclusionEdit = nullptr;       // NOLINT: Qt-parented widget
    QComboBox* m_filterCombo = nullptr;         // NOLINT: Qt-parented widget
    QTableView* m_table = nullptr;              // NOLINT: Qt-parented widget
    QPushButton* m_startButton = nullptr;       // NOLINT: Qt-parented widget
    QPushButton* m_stopButton = nullptr;        // NOLINT: Qt-parented widget
    QPushButton* m_copyRightButton = nullptr;   // NOLINT: Qt-parented widget
    QPushButton* m_copyLeftButton = nullptr;    // NOLINT: Qt-parented widget
    QPushButton* m_syncRightButton = nullptr;   // NOLINT: Qt-parented widget
    QPushButton* m_syncLeftButton = nullptr;    // NOLINT: Qt-parented widget
    QProgressBar* m_progress = nullptr;         // NOLINT: Qt-parented widget
    QPushButton* m_cancelButton = nullptr;      // NOLINT: Qt-parented widget
    QLabel* m_statusLabel = nullptr;            // NOLINT: Qt-parented widget
    QTimer* m_progressTimer = nullptr;          // NOLINT: Qt-parented object
    CompareTableModel* m_model = nullptr;       // NOLINT: Qt-parented object

    std::shared_ptr<CancelSource> m_scanCancel;
    std::shared_ptr<CancelSource> m_copyCancel;
    std::shared_ptr<ProgressState> m_progressState;
    quint64 m_scanGeneration = 0;
    quint64 m_copyGeneration = 0;
    bool m_scanning = false;
    bool m_copying = false;
};

} // namespace fc
