#pragma once

#include <QWidget>

class QTableView;

namespace fc {

class OperationQueue;
class OperationsModel;

// Bottom dock content: the operation queue with painted progress bars.
class OperationsPanel final : public QWidget
{
    Q_OBJECT

public:
    explicit OperationsPanel(OperationQueue* queue, QWidget* parent = nullptr);

private:
    OperationsModel* m_model = nullptr;
    QTableView* m_view = nullptr;
};

} // namespace fc
