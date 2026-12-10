#pragma once

#include <QWidget>

class QPushButton;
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

signals:
    // The user asked to undo the most recent undoable operation. Whoever
    // connects this is responsible for building and enqueueing the inverse.
    void undoRequested();

private:
    void updateUndoButton();

    OperationQueue* m_queue = nullptr;
    OperationsModel* m_model = nullptr;
    QTableView* m_view = nullptr;
    QPushButton* m_undoButton = nullptr;
};

} // namespace fc
