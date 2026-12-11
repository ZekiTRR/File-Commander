#pragma once

#include "fcops/Operation.h"

#include <QDateTime>
#include <QDialog>
#include <QHash>
#include <QList>
#include <QString>

#include <cstdint>

class QComboBox;
class QLabel;
template <typename T>
class QFutureWatcher;
class QTableWidget;

namespace fc {

// One colliding top-level item found by the copy/move preflight scan.
struct ConflictItem
{
    QString source;
    QString targetPath;
    std::uint64_t sourceSize = 0;
    std::uint64_t targetSize = 0;
    QDateTime sourceModified;
    QDateTime targetModified;
};

// Modal Ask/Compare dialog shown before a copy/move when the default
// conflict policy is Ask. Per-row decisions are returned keyed by source
// path; the combo at the bottom decides how conflicts inside copied trees
// are handled. The operation is only enqueued after this dialog is accepted.
class ConflictDialog final : public QDialog
{
    Q_OBJECT

public:
    ConflictDialog(QList<ConflictItem> items, std::uint64_t neededBytes, std::int64_t freeBytes,
                   QWidget* parent = nullptr);

    [[nodiscard]] QHash<QString, ConflictPolicy> decisions() const;
    [[nodiscard]] ConflictPolicy innerPolicy() const;

private:
    void applyDecisionToAll(ConflictPolicy policy);
    void compareSelected();
    void hashSelected();

    QList<ConflictItem> m_items;
    QTableWidget* m_table = nullptr;      // NOLINT: Qt-parented widget
    QComboBox* m_innerPolicyCombo = nullptr; // NOLINT: Qt-parented widget
    QLabel* m_spaceLabel = nullptr;       // NOLINT: Qt-parented widget
    QFutureWatcher<bool>* m_hashWatcher = nullptr; // NOLINT: Qt-parented widget
    int m_hashRow = -1;
};

} // namespace fc
