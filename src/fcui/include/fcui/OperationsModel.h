#pragma once

#include "fcops/Operation.h"

#include <QAbstractTableModel>
#include <QHash>
#include <QList>
#include <QSet>
#include <QTimer>

#include <chrono>
#include <cstdint>

namespace fc {

class Operation;
class OperationQueue;

// Table model over the operations of an OperationQueue. Progress signals are
// coalesced: the UI is refreshed at most every 200 ms, never per chunk.
class OperationsModel final : public QAbstractTableModel
{
    Q_OBJECT

public:
    enum Column : int
    {
        TitleColumn = 0,
        ProgressColumn,
        StatusColumn,
        SpeedColumn,
        PriorityColumn,
        FileColumn,
        EtaColumn,
        ColumnCount
    };

    static constexpr int ProgressRole = Qt::UserRole + 1;

    explicit OperationsModel(OperationQueue* queue, QObject* parent = nullptr);

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

    [[nodiscard]] Operation* operationAt(int row) const;
    void clearFinished();

private:
    struct Sample
    {
        std::uint64_t bytes = 0;
        std::chrono::steady_clock::time_point time;
        double speed = 0.0;
        OperationStatus lastStatus = OperationStatus::Queued;
    };

    void onOperationAdded(Operation* operation);
    void onOperationUpdated(Operation* operation);
    void flushUpdates();
    [[nodiscard]] int rowOf(const Operation* operation) const;

    OperationQueue* m_queue = nullptr;
    QList<Operation*> m_operations;
    QHash<Operation*, Sample> m_samples;
    QSet<Operation*> m_dirty;
    // FileColumn display name memoized per operation, keyed by the exact
    // currentFile() string so a changed current file (next file in the
    // operation) refreshes the cached name instead of showing a stale one.
    struct CachedFileName
    {
        QString sourcePath;
        QString fileName;
    };
    mutable QHash<Operation*, CachedFileName> m_cachedFileNames;
    QTimer m_flushTimer;
};

} // namespace fc
