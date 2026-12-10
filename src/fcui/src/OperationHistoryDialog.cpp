#include "fcui/OperationHistoryDialog.h"

#include "fcops/OperationQueue.h"

#include <QFile>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QTableView>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace fc {
namespace {

QString statusText(const QString& status)
{
    if (status == QLatin1String("Succeeded"))
    {
        return OperationHistoryModel::tr("Done");
    }
    if (status == QLatin1String("Failed"))
    {
        return OperationHistoryModel::tr("Failed");
    }
    if (status == QLatin1String("Cancelled"))
    {
        return OperationHistoryModel::tr("Cancelled");
    }
    return status;
}

OperationHistoryEntry parseEntry(const QJsonObject& object)
{
    OperationHistoryEntry entry;
    entry.timestampText = object.value(QStringLiteral("timestamp")).toString();
    entry.timestamp = QDateTime::fromString(entry.timestampText, Qt::ISODateWithMs);
    entry.type = object.value(QStringLiteral("type")).toString();
    entry.title = object.value(QStringLiteral("title")).toString();
    entry.status = object.value(QStringLiteral("status")).toString();
    entry.sources = object.value(QStringLiteral("sources")).toInt();
    entry.errors = object.value(QStringLiteral("errors")).toInt();
    return entry;
}

QList<OperationHistoryEntry> readHistory()
{
    QList<OperationHistoryEntry> entries;
    QFile file(OperationQueue::historyFilePath());
    if (!file.open(QIODevice::ReadOnly))
    {
        return entries;
    }
    while (!file.atEnd())
    {
        const QByteArray line = file.readLine().trimmed();
        if (line.isEmpty())
        {
            continue;
        }
        const QJsonDocument document = QJsonDocument::fromJson(line);
        if (!document.isObject())
        {
            continue; // malformed line: skip instead of failing the whole view
        }
        entries.append(parseEntry(document.object()));
    }
    std::reverse(entries.begin(), entries.end()); // newest first
    return entries;
}

} // namespace

OperationHistoryModel::OperationHistoryModel(QObject* parent)
    : QAbstractTableModel(parent)
{
}

int OperationHistoryModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_entries.size());
}

int OperationHistoryModel::columnCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : ColumnCount;
}

QVariant OperationHistoryModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= static_cast<int>(m_entries.size()))
    {
        return {};
    }
    const OperationHistoryEntry& entry = m_entries.at(index.row());

    if (role == Qt::ToolTipRole && index.column() == OperationColumn)
    {
        if (entry.type.isEmpty())
        {
            return entry.title;
        }
        return entry.title.isEmpty() ? entry.type : entry.type + QStringLiteral(": ") + entry.title;
    }
    if (role == Qt::TextAlignmentRole && (index.column() == ItemsColumn || index.column() == ErrorsColumn))
    {
        return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
    }
    if (role != Qt::DisplayRole)
    {
        return {};
    }

    switch (index.column())
    {
    case TimeColumn:
        if (entry.timestamp.isValid())
        {
            return QLocale().toString(entry.timestamp.toLocalTime(), QLocale::ShortFormat);
        }
        return entry.timestampText;
    case OperationColumn:
        return entry.title.isEmpty() ? entry.type : entry.title;
    case StatusColumn:
        return statusText(entry.status);
    case ItemsColumn:
        return entry.sources;
    case ErrorsColumn:
        return entry.errors;
    default:
        return {};
    }
}

QVariant OperationHistoryModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
    {
        return QAbstractTableModel::headerData(section, orientation, role);
    }
    switch (section)
    {
    case TimeColumn:
        return tr("Time");
    case OperationColumn:
        return tr("Operation");
    case StatusColumn:
        return tr("Status");
    case ItemsColumn:
        return tr("Items");
    case ErrorsColumn:
        return tr("Errors");
    default:
        return {};
    }
}

void OperationHistoryModel::setEntries(QList<OperationHistoryEntry> entries)
{
    beginResetModel();
    m_entries = std::move(entries);
    endResetModel();
}

OperationHistoryDialog::OperationHistoryDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Operation History"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(860, 480);

    m_model = new OperationHistoryModel(this);

    auto* table = new QTableView(this);
    table->setModel(m_model);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->setWordWrap(false);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setSectionResizeMode(OperationHistoryModel::TimeColumn, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(OperationHistoryModel::OperationColumn, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(OperationHistoryModel::StatusColumn, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(OperationHistoryModel::ItemsColumn, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(OperationHistoryModel::ErrorsColumn, QHeaderView::ResizeToContents);

    auto* refreshButton = new QPushButton(tr("Refresh"), this);
    auto* clearButton = new QPushButton(tr("Clear History"), this);
    auto* closeButton = new QPushButton(tr("Close"), this);
    connect(refreshButton, &QPushButton::clicked, this, &OperationHistoryDialog::reload);
    connect(clearButton, &QPushButton::clicked, this, &OperationHistoryDialog::clearHistory);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);

    auto* buttonLayout = new QHBoxLayout;
    buttonLayout->addWidget(refreshButton);
    buttonLayout->addWidget(clearButton);
    buttonLayout->addStretch(1);
    buttonLayout->addWidget(closeButton);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(table, 1);
    layout->addLayout(buttonLayout);

    reload();
}

void OperationHistoryDialog::reload()
{
    m_model->setEntries(readHistory());
}

void OperationHistoryDialog::clearHistory()
{
    const auto answer = QMessageBox::question(this,
                                              tr("Clear History"),
                                              tr("Delete the recorded operation history? This cannot be undone."),
                                              QMessageBox::Yes | QMessageBox::No,
                                              QMessageBox::No);
    if (answer != QMessageBox::Yes)
    {
        return;
    }
    QFile::remove(OperationQueue::historyFilePath());
    reload();
}

} // namespace fc
