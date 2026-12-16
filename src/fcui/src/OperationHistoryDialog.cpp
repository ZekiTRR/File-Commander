#include "fcui/OperationHistoryDialog.h"

#include "fcops/OperationQueue.h"

#include <QDesktopServices>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QTimeZone>
#include <QUrl>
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

QStringList jsonStringList(const QJsonValue& value)
{
    QStringList result;
    if (value.isArray())
    {
        for (const QJsonValue& item : value.toArray())
        {
            result.append(item.toString());
        }
    }
    else if (value.isString())
    {
        result.append(value.toString());
    }
    return result;
}

OperationHistoryEntry parseEntry(const QJsonObject& object)
{
    OperationHistoryEntry entry;
    entry.timestampText = object.value(QStringLiteral("timestamp")).toString();
    entry.timestamp = QDateTime::fromString(entry.timestampText, Qt::ISODateWithMs);
    entry.type = object.value(QStringLiteral("type")).toString();
    entry.title = object.value(QStringLiteral("title")).toString();
    entry.status = object.value(QStringLiteral("status")).toString();

    // Newer records store source paths; older ones only a count.
    const QJsonValue sourcesValue = object.value(QStringLiteral("sources"));
    if (sourcesValue.isArray())
    {
        entry.sourcePaths = jsonStringList(sourcesValue);
        entry.sources = static_cast<int>(entry.sourcePaths.size());
    }
    else
    {
        entry.sources = sourcesValue.toInt();
    }

    const QJsonValue errorsValue = object.value(QStringLiteral("errors"));
    if (errorsValue.isArray())
    {
        entry.errorTexts = jsonStringList(errorsValue);
        entry.errors = static_cast<int>(entry.errorTexts.size());
    }
    else
    {
        entry.errors = errorsValue.toInt();
        entry.errorTexts = jsonStringList(object.value(QStringLiteral("errorTexts")));
        if (entry.errorTexts.isEmpty())
        {
            entry.errorTexts = jsonStringList(object.value(QStringLiteral("errorMessages")));
        }
    }
    entry.targetDirectory = object.value(QStringLiteral("targetDirectory")).toString();
    entry.requestJson = object.value(QStringLiteral("request")).toObject();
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

bool operationTypeFromJson(const QJsonValue& value, OperationType& type)
{
    if (value.isDouble())
    {
        type = static_cast<OperationType>(value.toInt());
        return true;
    }
    const QString name = value.toString();
    const std::pair<const char*, OperationType> entries[] = {
        {"copy", OperationType::Copy},       {"move", OperationType::Move},
        {"delete", OperationType::Delete},   {"recycle", OperationType::Recycle},
        {"createdirectory", OperationType::CreateDirectory}, {"wipe", OperationType::Wipe},
        {"split", OperationType::Split},     {"combine", OperationType::Combine},
        {"extract", OperationType::Extract}, {"setattributes", OperationType::SetAttributes},
    };
    for (const auto& [key, candidate] : entries)
    {
        if (name.compare(QLatin1String(key), Qt::CaseInsensitive) == 0)
        {
            type = candidate;
            return true;
        }
    }
    return false;
}

bool conflictPolicyFromJson(const QJsonValue& value, ConflictPolicy& policy)
{
    if (value.isDouble())
    {
        policy = static_cast<ConflictPolicy>(value.toInt());
        return true;
    }
    const QString name = value.toString();
    const std::pair<const char*, ConflictPolicy> entries[] = {
        {"overwrite", ConflictPolicy::Overwrite}, {"skip", ConflictPolicy::Skip},
        {"rename", ConflictPolicy::AutoRename},
        {"autorename", ConflictPolicy::AutoRename}, {"ask", ConflictPolicy::Ask},
        {"newer", ConflictPolicy::Newer},       {"older", ConflictPolicy::Older},
    };
    for (const auto& [key, candidate] : entries)
    {
        if (name.compare(QLatin1String(key), Qt::CaseInsensitive) == 0)
        {
            policy = candidate;
            return true;
        }
    }
    return false;
}

// Rebuilds a request from the JSON recorded in the history log. Returns false
// for legacy records that do not carry a request object.
bool requestFromHistoryJson(const QJsonObject& object, OperationRequest& request)
{
    if (object.isEmpty() || !operationTypeFromJson(object.value(QStringLiteral("type")), request.type))
    {
        return false;
    }
    request.sources = jsonStringList(object.value(QStringLiteral("sources")));
    if (request.sources.isEmpty())
    {
        return false;
    }
    request.targetDirectory = object.value(QStringLiteral("targetDirectory")).toString();
    if (object.contains(QStringLiteral("conflictPolicy")))
    {
        conflictPolicyFromJson(object.value(QStringLiteral("conflictPolicy")), request.conflictPolicy);
    }
    request.priority = object.value(QStringLiteral("priority")).toInt();
    request.option = static_cast<std::uint64_t>(object.value(QStringLiteral("option")).toVariant().toULongLong());
    request.attributeSetMask =
        static_cast<std::uint32_t>(object.value(QStringLiteral("attributeSetMask")).toVariant().toUInt());
    request.attributeClearMask =
        static_cast<std::uint32_t>(object.value(QStringLiteral("attributeClearMask")).toVariant().toUInt());
    const QJsonObject perSource = object.value(QStringLiteral("perSourcePolicies")).toObject();
    for (auto it = perSource.constBegin(); it != perSource.constEnd(); ++it)
    {
        ConflictPolicy policy = ConflictPolicy::AutoRename;
        if (conflictPolicyFromJson(it.value(), policy))
        {
            request.perSourcePolicies.insert(it.key(), policy);
        }
    }
    request.maxRetries =
        object.contains(QStringLiteral("maxRetries")) ? object.value(QStringLiteral("maxRetries")).toInt() : -1;
    const QJsonObject timesObject = object.value(QStringLiteral("times")).toObject();
    const auto timeFromMillis = [&timesObject](const QString& key) -> std::optional<QDateTime> {
        const qint64 millis = timesObject.value(key).toVariant().toLongLong();
        if (millis == -1 || !timesObject.contains(key))
        {
            return std::nullopt;
        }
        const QDateTime dateTime = QDateTime::fromMSecsSinceEpoch(millis, QTimeZone::utc());
        return dateTime.isValid() ? std::optional<QDateTime>(dateTime) : std::nullopt;
    };
    request.times.created = timeFromMillis(QStringLiteral("createdMs"));
    request.times.modified = timeFromMillis(QStringLiteral("modifiedMs"));
    request.times.accessed = timeFromMillis(QStringLiteral("accessedMs"));
    request.isUndo = false;
    return true;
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

const OperationHistoryEntry* OperationHistoryModel::entryAt(int row) const
{
    if (row < 0 || row >= static_cast<int>(m_entries.size()))
    {
        return nullptr;
    }
    return &m_entries.at(row);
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

    m_table = new QTableView(this);
    m_table->setModel(m_model);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    m_table->setWordWrap(false);
    m_table->verticalHeader()->setVisible(false);
    m_table->horizontalHeader()->setSectionResizeMode(OperationHistoryModel::TimeColumn, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(OperationHistoryModel::OperationColumn, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(OperationHistoryModel::StatusColumn, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(OperationHistoryModel::ItemsColumn, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(OperationHistoryModel::ErrorsColumn, QHeaderView::ResizeToContents);

    m_emptyLabel = new QLabel(tr("No operation history yet."), this);
    m_emptyLabel->setAlignment(Qt::AlignCenter);
    m_emptyLabel->setWordWrap(true);
    m_emptyLabel->setVisible(false);

    auto* refreshButton = new QPushButton(tr("Refresh"), this);
    m_retryButton = new QPushButton(tr("Retry Selected"), this);
    connect(m_retryButton, &QPushButton::clicked, this, [this] {
        const OperationHistoryEntry* entry = m_model->entryAt(m_table->currentIndex().row());
        if (entry == nullptr)
        {
            return;
        }
        OperationRequest request;
        if (requestFromHistoryJson(entry->requestJson, request))
        {
            emit retryRequested(request);
        }
        else
        {
            QMessageBox::information(this, tr("Retry"),
                                     tr("This history entry does not contain a full request to retry."));
        }
    });
    m_openFolderButton = new QPushButton(tr("Open Folder"), this);
    connect(m_openFolderButton, &QPushButton::clicked, this, [this] {
        const OperationHistoryEntry* entry = m_model->entryAt(m_table->currentIndex().row());
        if (entry == nullptr)
        {
            return;
        }
        QString directory = entry->targetDirectory;
        if (directory.isEmpty() && !entry->sourcePaths.isEmpty())
        {
            directory = QFileInfo(entry->sourcePaths.first()).absolutePath();
        }
        if (!directory.isEmpty())
        {
            QDesktopServices::openUrl(QUrl::fromLocalFile(directory));
        }
    });
    m_clearButton = new QPushButton(tr("Clear History"), this);
    auto* closeButton = new QPushButton(tr("Close"), this);
    connect(refreshButton, &QPushButton::clicked, this, &OperationHistoryDialog::reload);
    connect(m_clearButton, &QPushButton::clicked, this, &OperationHistoryDialog::clearHistory);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_table->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            &OperationHistoryDialog::updateActions);
    connect(m_model, &QAbstractItemModel::modelReset, this, &OperationHistoryDialog::updateActions);
    connect(m_model, &QAbstractItemModel::rowsInserted, this, &OperationHistoryDialog::updateActions);
    connect(m_model, &QAbstractItemModel::rowsRemoved, this, &OperationHistoryDialog::updateActions);
    connect(m_model, &QAbstractItemModel::layoutChanged, this, &OperationHistoryDialog::updateActions);

    auto* buttonLayout = new QHBoxLayout;
    buttonLayout->addWidget(refreshButton);
    buttonLayout->addWidget(m_retryButton);
    buttonLayout->addWidget(m_openFolderButton);
    buttonLayout->addWidget(m_clearButton);
    buttonLayout->addStretch(1);
    buttonLayout->addWidget(closeButton);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_emptyLabel, 1);
    layout->addWidget(m_table, 1);
    layout->addLayout(buttonLayout);

    reload();
}

void OperationHistoryDialog::reload()
{
    m_model->setEntries(readHistory());
    updateActions();
}

void OperationHistoryDialog::updateActions()
{
    if (m_model == nullptr)
    {
        return;
    }
    const bool empty = m_model->rowCount() == 0;
    if (m_emptyLabel != nullptr)
    {
        m_emptyLabel->setVisible(empty);
    }
    if (m_table != nullptr)
    {
        m_table->setVisible(!empty);
    }
    const bool hasSelection = m_table != nullptr && m_table->selectionModel() != nullptr
        && m_table->selectionModel()->hasSelection();
    if (m_retryButton != nullptr)
    {
        m_retryButton->setEnabled(hasSelection);
    }
    if (m_openFolderButton != nullptr)
    {
        m_openFolderButton->setEnabled(hasSelection);
    }
    if (m_clearButton != nullptr)
    {
        m_clearButton->setEnabled(!empty);
    }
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
