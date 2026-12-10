#pragma once

#include <QAbstractTableModel>
#include <QDialog>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <vector>

class QComboBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QTableView;

namespace fc {

// Table model over the files being hashed: name, size, status and digest.
class HashTableModel final : public QAbstractTableModel
{
    Q_OBJECT

public:
    enum Column : int
    {
        NameColumn = 0,
        SizeColumn,
        StatusColumn,
        HashColumn,
        ColumnCount
    };

    enum class Status
    {
        Queued,
        Hashing,
        Done,
        Failed
    };

    struct Row
    {
        QString path;
        QString name;
        std::uint64_t size = 0;
        Status status = Status::Queued;
        QString hash;
        QString error;
    };

    explicit HashTableModel(QObject* parent = nullptr);

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

    void setPaths(const QStringList& paths);
    void resetStatuses();
    void cancelPending();

    [[nodiscard]] qsizetype count() const;
    [[nodiscard]] const Row& row(qsizetype index) const;
    void setStatus(qsizetype index, Status status, const QString& hash = {}, const QString& error = {});
    [[nodiscard]] qsizetype finishedCount() const;
    [[nodiscard]] qsizetype doneCount() const;
    [[nodiscard]] qsizetype failedCount() const;

private:
    std::vector<Row> m_rows;
};

// Non-modal-friendly dialog that hashes a list of files on the global thread
// pool (at most a few files at a time) and shows per-file progress. Closing the
// dialog cancels scheduling; results of already running jobs are discarded.
class HashDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit HashDialog(const QStringList& paths, QWidget* parent = nullptr);
    ~HashDialog() override;

protected:
    void done(int result) override;

private:
    void startRound();
    void scheduleJobs();
    void launchJob(qsizetype row, quint64 generation, const QString& algorithm);
    void cancelHashing();
    void updateControls();
    void updateStatus();
    void copyHashes();
    void saveChecksums();
    [[nodiscard]] QString checksumText() const;

    QComboBox* m_algorithmCombo = nullptr; // NOLINT: Qt-parented widget
    QTableView* m_table = nullptr;         // NOLINT: Qt-parented widget
    HashTableModel* m_model = nullptr;     // NOLINT: Qt-parented object
    QProgressBar* m_progress = nullptr;    // NOLINT: Qt-parented widget
    QLabel* m_statusLabel = nullptr;       // NOLINT: Qt-parented widget
    QPushButton* m_copyButton = nullptr;   // NOLINT: Qt-parented widget
    QPushButton* m_saveButton = nullptr;   // NOLINT: Qt-parented widget
    QPushButton* m_cancelButton = nullptr; // NOLINT: Qt-parented widget
    QPushButton* m_closeButton = nullptr;  // NOLINT: Qt-parented widget
    QString m_algorithm;
    quint64 m_generation = 0;
    qsizetype m_nextRow = 0;
    int m_activeJobs = 0;
    bool m_cancelled = false;
};

} // namespace fc
