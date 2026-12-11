#pragma once

#include "fcops/Operation.h"

#include <QAbstractTableModel>
#include <QDateTime>
#include <QDialog>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace fc {

// One parsed line of the operations history log.
struct OperationHistoryEntry
{
    QDateTime timestamp;
    QString timestampText; // raw value, kept when the timestamp cannot be parsed
    QString type;
    QString title;
    QString status;
    int sources = 0;
    int errors = 0;
    QStringList sourcePaths;
    QString targetDirectory;
    QStringList errorTexts;
    QJsonObject requestJson; // full request when recorded by newer builds
};

// Read-only table over the JSONL operations history log, newest entry first.
class OperationHistoryModel final : public QAbstractTableModel
{
    Q_OBJECT

public:
    enum Column : int
    {
        TimeColumn = 0,
        OperationColumn,
        StatusColumn,
        ItemsColumn,
        ErrorsColumn,
        ColumnCount
    };

    explicit OperationHistoryModel(QObject* parent = nullptr);

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

    void setEntries(QList<OperationHistoryEntry> entries);
    [[nodiscard]] const OperationHistoryEntry* entryAt(int row) const;

private:
    QList<OperationHistoryEntry> m_entries;
};

// Shows the recorded operation history with refresh and clear actions.
class OperationHistoryDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit OperationHistoryDialog(QWidget* parent = nullptr);

signals:
    // Emitted when the user asks to re-run a history entry. The owner
    // (MainWindow) enqueues it on the live queue.
    void retryRequested(OperationRequest request);

private:
    void reload();
    void clearHistory();

    OperationHistoryModel* m_model = nullptr;
};

} // namespace fc
