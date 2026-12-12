#include "fcui/OperationsPanel.h"

#include "fcui/OperationsModel.h"

#include "fcops/Operation.h"
#include "fcops/OperationQueue.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QPainter>
#include <QPushButton>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QVBoxLayout>

namespace fc {
namespace {

class OperationProgressDelegate final : public QStyledItemDelegate
{
public:
    explicit OperationProgressDelegate(QObject* parent = nullptr)
        : QStyledItemDelegate(parent)
    {
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        if (index.column() != OperationsModel::ProgressColumn)
        {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }

        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);
        opt.text.clear();
        const QWidget* widget = opt.widget;
        QStyle* style = widget != nullptr ? widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, widget);

        const int percent = index.data(OperationsModel::ProgressRole).toInt();
        QRect bar = opt.rect.adjusted(4, 4, -4, -4);
        painter->save();
        painter->setPen(opt.palette.color(QPalette::Mid));
        painter->setBrush(Qt::NoBrush);
        painter->drawRect(bar);
        QRect fill = bar.adjusted(1, 1, -1, -1);
        fill.setWidth(fill.width() * percent / 100);
        painter->fillRect(fill, opt.palette.brush(QPalette::Highlight));
        painter->setPen(opt.palette.color(QPalette::Text));
        painter->drawText(opt.rect, Qt::AlignCenter, QString::number(percent) + u'%');
        painter->restore();
    }
};

} // namespace

OperationsPanel::OperationsPanel(OperationQueue* queue, QWidget* parent)
    : QWidget(parent)
    , m_queue(queue)
{
    m_model = new OperationsModel(queue, this);

    m_undoButton = new QPushButton(tr("Undo Last"), this);
    m_undoButton->setEnabled(false);
    connect(m_undoButton, &QPushButton::clicked, this, &OperationsPanel::undoRequested);
    connect(queue, &OperationQueue::operationAdded, this, &OperationsPanel::updateUndoButton);
    connect(queue, &OperationQueue::operationFinished, this, &OperationsPanel::updateUndoButton);
    connect(queue, &OperationQueue::operationsCleared, this, &OperationsPanel::updateUndoButton);

    m_redoButton = new QPushButton(tr("Redo Last"), this);
    m_redoButton->setEnabled(false);
    connect(m_redoButton, &QPushButton::clicked, this, &OperationsPanel::redoRequested);
    connect(queue, &OperationQueue::redoStackChanged, this, &OperationsPanel::updateUndoButton);

    auto* clearButton = new QPushButton(tr("Clear finished"), this);
    connect(clearButton, &QPushButton::clicked, m_model, &OperationsModel::clearFinished);

    const auto selectedOperation = [this] -> Operation* {
        const QModelIndex index = m_view->currentIndex();
        return index.isValid() ? m_model->operationAt(index.row()) : nullptr;
    };
    auto* pauseButton = new QPushButton(tr("Pause"), this);
    connect(pauseButton, &QPushButton::clicked, this, [selectedOperation] {
        if (Operation* operation = selectedOperation())
        {
            operation->setPaused(true);
        }
    });
    auto* resumeButton = new QPushButton(tr("Resume"), this);
    connect(resumeButton, &QPushButton::clicked, this, [selectedOperation] {
        if (Operation* operation = selectedOperation())
        {
            operation->setPaused(false);
        }
    });
    auto* cancelButton = new QPushButton(tr("Cancel"), this);
    connect(cancelButton, &QPushButton::clicked, this, [selectedOperation] {
        if (Operation* operation = selectedOperation())
        {
            operation->requestCancel();
        }
    });
    auto* retryButton = new QPushButton(tr("Retry"), this);
    connect(retryButton, &QPushButton::clicked, this, [selectedOperation, this] {
        if (Operation* operation = selectedOperation())
        {
            m_queue->retryOperation(operation);
        }
    });
    const auto bumpPriority = [selectedOperation, this](int delta) {
        if (Operation* operation = selectedOperation())
        {
            m_queue->setOperationPriority(operation, operation->request().priority + delta);
        }
    };
    auto* priorityUpButton = new QPushButton(tr("Priority +"), this);
    connect(priorityUpButton, &QPushButton::clicked, this, [bumpPriority] { bumpPriority(1); });
    auto* priorityDownButton = new QPushButton(tr("Priority −"), this);
    connect(priorityDownButton, &QPushButton::clicked, this, [bumpPriority] { bumpPriority(-1); });
    auto* pauseAllButton = new QPushButton(tr("Pause All"), this);
    connect(pauseAllButton, &QPushButton::clicked, this, [this] {
        for (Operation* operation : m_queue->operations())
        {
            const OperationStatus status = operation->status();
            if (status == OperationStatus::Queued || status == OperationStatus::Running)
            {
                operation->setPaused(true);
            }
        }
    });
    auto* resumeAllButton = new QPushButton(tr("Resume All"), this);
    connect(resumeAllButton, &QPushButton::clicked, this, [this] {
        for (Operation* operation : m_queue->operations())
        {
            if (operation->status() == OperationStatus::Paused)
            {
                operation->setPaused(false);
            }
        }
    });

    auto* toolbar = new QHBoxLayout();
    toolbar->setContentsMargins(0, 0, 0, 0);
    toolbar->addWidget(m_undoButton);
    toolbar->addWidget(m_redoButton);
    toolbar->addWidget(pauseButton);
    toolbar->addWidget(resumeButton);
    toolbar->addWidget(pauseAllButton);
    toolbar->addWidget(resumeAllButton);
    toolbar->addWidget(cancelButton);
    toolbar->addWidget(retryButton);
    toolbar->addWidget(priorityUpButton);
    toolbar->addWidget(priorityDownButton);
    toolbar->addWidget(clearButton);
    toolbar->addStretch(1);

    m_view = new QTableView(this);
    m_view->setModel(m_model);
    m_view->setItemDelegate(new OperationProgressDelegate(m_view));
    m_view->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_view->setShowGrid(false);
    m_view->setWordWrap(false);
    m_view->verticalHeader()->hide();
    m_view->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    m_view->verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 8);
    m_view->horizontalHeader()->setSectionResizeMode(OperationsModel::TitleColumn, QHeaderView::Stretch);
    m_view->setColumnWidth(OperationsModel::ProgressColumn, 160);
    m_view->setColumnWidth(OperationsModel::StatusColumn, 110);
    m_view->setColumnWidth(OperationsModel::SpeedColumn, 110);
    m_view->setColumnWidth(OperationsModel::PriorityColumn, 70);
    m_view->setColumnWidth(OperationsModel::FileColumn, 260);
    m_view->setColumnWidth(OperationsModel::EtaColumn, 90);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->addLayout(toolbar);
    layout->addWidget(m_view, 1);
}

void OperationsPanel::updateUndoButton()
{
    m_undoButton->setEnabled(m_queue->lastUndoable() != nullptr);
    m_redoButton->setEnabled(m_queue->canRedo());
}

} // namespace fc
