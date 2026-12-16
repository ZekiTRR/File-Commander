#include "fcui/ConflictDialog.h"

#include "fcui/FileCompareDialog.h"
#include "fcui/Formatting.h"
#include "fcwin/Hash.h"

#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QPromise>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace fc {
namespace {

constexpr int sourceColumn = 0;
constexpr int targetColumn = 1;
constexpr int sizesColumn = 2;
constexpr int modifiedColumn = 3;
constexpr int identicalColumn = 4;
constexpr int decisionColumn = 5;

QString formatSize(std::uint64_t bytes)
{
    constexpr const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit + 1 < 5)
    {
        value /= 1024.0;
        ++unit;
    }
    return QStringLiteral("%1 %2").arg(QString::number(value, 'f', 1), QLatin1String(units[unit]));
}

QString formatFreeSpace(std::int64_t freeBytes)
{
    if (freeBytes < 0)
    {
        return {};
    }
    return formatSize(static_cast<std::uint64_t>(freeBytes));
}

void addPolicyItems(QComboBox* combo, bool includeAsk)
{
    if (includeAsk)
    {
        combo->addItem(ConflictDialog::tr("Ask"), static_cast<int>(ConflictPolicy::Ask));
    }
    combo->addItem(ConflictDialog::tr("Overwrite"), static_cast<int>(ConflictPolicy::Overwrite));
    combo->addItem(ConflictDialog::tr("Skip"), static_cast<int>(ConflictPolicy::Skip));
    combo->addItem(ConflictDialog::tr("Auto-rename"), static_cast<int>(ConflictPolicy::AutoRename));
    combo->addItem(ConflictDialog::tr("Newer wins"), static_cast<int>(ConflictPolicy::Newer));
    combo->addItem(ConflictDialog::tr("Older wins"), static_cast<int>(ConflictPolicy::Older));
}

} // namespace

ConflictDialog::ConflictDialog(QList<ConflictItem> items, std::uint64_t neededBytes, std::int64_t freeBytes,
                               QWidget* parent)
    : QDialog(parent)
    , m_items(std::move(items))
{
    setWindowTitle(tr("File Conflicts"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(900, 480);

    m_table = new QTableWidget(static_cast<int>(m_items.size()), 6, this);
    m_table->setHorizontalHeaderLabels({tr("Source"), tr("Target"), tr("Sizes (source → target)"),
                                        tr("Modified (source → target)"), tr("Identical"), tr("Decision")});
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    m_table->verticalHeader()->hide();
    m_table->horizontalHeader()->setSectionResizeMode(sourceColumn, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(targetColumn, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(decisionColumn, QHeaderView::ResizeToContents);
    m_table->setAccessibleName(tr("File conflicts"));
    m_table->setAccessibleDescription(
        tr("Source and target files that already exist, with a decision for each"));

    for (int row = 0; row < static_cast<int>(m_items.size()); ++row)
    {
        const ConflictItem& item = m_items.at(row);
        m_table->setItem(row, sourceColumn, new QTableWidgetItem(QDir::toNativeSeparators(item.source)));
        m_table->setItem(row, targetColumn, new QTableWidgetItem(QDir::toNativeSeparators(item.targetPath)));
        m_table->setItem(row, sizesColumn,
                         new QTableWidgetItem(tr("%1 → %2").arg(formatSize(item.sourceSize), formatSize(item.targetSize))));
        const QString modified = tr("%1 → %2")
                                     .arg(item.sourceModified.isValid()
                                              ? QLocale().toString(item.sourceModified.toLocalTime(), QLocale::ShortFormat)
                                              : QStringLiteral("-"),
                                          item.targetModified.isValid()
                                              ? QLocale().toString(item.targetModified.toLocalTime(), QLocale::ShortFormat)
                                              : QStringLiteral("-"));
        m_table->setItem(row, modifiedColumn, new QTableWidgetItem(modified));
        m_table->setItem(row, identicalColumn, new QTableWidgetItem(tr("unknown")));

        auto* combo = new QComboBox(m_table);
        combo->setAccessibleName(tr("Decision for %1").arg(QFileInfo(item.targetPath).fileName()));
        addPolicyItems(combo, false);
        combo->setCurrentIndex(combo->findData(static_cast<int>(ConflictPolicy::AutoRename)));
        m_table->setCellWidget(row, decisionColumn, combo);
    }
    m_table->selectRow(0);

    const auto makeApplyButton = [this](const QString& text, ConflictPolicy policy) {
        auto* button = new QPushButton(text, this);
        connect(button, &QPushButton::clicked, this, [this, policy] { applyDecisionToAll(policy); });
        return button;
    };
    auto* overwriteAllButton = makeApplyButton(tr("Overwrite all"), ConflictPolicy::Overwrite);
    auto* skipAllButton = makeApplyButton(tr("Skip all"), ConflictPolicy::Skip);
    auto* renameAllButton = makeApplyButton(tr("Auto-rename all"), ConflictPolicy::AutoRename);
    auto* compareButton = new QPushButton(tr("Compare..."), this);
    connect(compareButton, &QPushButton::clicked, this, &ConflictDialog::compareSelected);
    auto* hashButton = new QPushButton(tr("Check identical (hash)"), this);
    connect(hashButton, &QPushButton::clicked, this, &ConflictDialog::hashSelected);

    auto* applyRow = new QHBoxLayout();
    applyRow->addWidget(overwriteAllButton);
    applyRow->addWidget(skipAllButton);
    applyRow->addWidget(renameAllButton);
    applyRow->addStretch(1);
    applyRow->addWidget(hashButton);
    applyRow->addWidget(compareButton);

    m_spaceLabel = new QLabel(this);
    if (freeBytes >= 0)
    {
        QString text = tr("Free space on target drive: %1").arg(formatFreeSpace(freeBytes));
        if (neededBytes > 0)
        {
            text += tr(" — operation needs about %1.").arg(formatSize(neededBytes));
            if (static_cast<std::int64_t>(neededBytes) > freeBytes)
            {
                text += tr(" Not enough free space; files may fail partway through.");
            }
        }
        m_spaceLabel->setText(text);
        if (neededBytes > 0 && static_cast<std::int64_t>(neededBytes) > freeBytes)
        {
            m_spaceLabel->setStyleSheet(QStringLiteral("color: %1;").arg(errorTextColor().name()));
        }
    }

    m_innerPolicyCombo = new QComboBox(this);
    m_innerPolicyCombo->setAccessibleName(tr("Conflicts inside copied folders"));
    addPolicyItems(m_innerPolicyCombo, false);
    m_innerPolicyCombo->setCurrentIndex(m_innerPolicyCombo->findData(static_cast<int>(ConflictPolicy::AutoRename)));

    auto* innerRow = new QHBoxLayout();
    innerRow->addWidget(new QLabel(tr("Conflicts inside copied folders:"), this));
    innerRow->addWidget(m_innerPolicyCombo);
    innerRow->addStretch(1);

    m_hashWatcher = new QFutureWatcher<bool>(this);
    connect(m_hashWatcher, &QFutureWatcher<bool>::finished, this, [this] {
        const bool identical = m_hashWatcher->result();
        if (m_hashRow >= 0 && m_hashRow < m_table->rowCount())
        {
            m_table->item(m_hashRow, identicalColumn)
                ->setText(identical ? tr("yes (SHA-256)") : tr("no"));
        }
        m_hashRow = -1;
    });

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_table, 1);
    layout->addLayout(applyRow);
    layout->addWidget(m_spaceLabel);
    layout->addLayout(innerRow);
    layout->addWidget(buttons);
}

QHash<QString, ConflictPolicy> ConflictDialog::decisions() const
{
    QHash<QString, ConflictPolicy> result;
    for (int row = 0; row < static_cast<int>(m_items.size()); ++row)
    {
        const auto* combo = qobject_cast<const QComboBox*>(m_table->cellWidget(row, decisionColumn));
        if (combo != nullptr)
        {
            result.insert(m_items.at(row).source, static_cast<ConflictPolicy>(combo->currentData().toInt()));
        }
    }
    return result;
}

ConflictPolicy ConflictDialog::innerPolicy() const
{
    return static_cast<ConflictPolicy>(m_innerPolicyCombo->currentData().toInt());
}

void ConflictDialog::applyDecisionToAll(ConflictPolicy policy)
{
    for (int row = 0; row < m_table->rowCount(); ++row)
    {
        if (auto* combo = qobject_cast<QComboBox*>(m_table->cellWidget(row, decisionColumn)))
        {
            combo->setCurrentIndex(combo->findData(static_cast<int>(policy)));
        }
    }
}

void ConflictDialog::compareSelected()
{
    const int row = m_table->currentRow();
    if (row < 0 || row >= static_cast<int>(m_items.size()))
    {
        return;
    }
    const ConflictItem& item = m_items.at(row);
    auto* dialog = new FileCompareDialog(item.source, item.targetPath, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
}

void ConflictDialog::hashSelected()
{
    const int row = m_table->currentRow();
    if (row < 0 || row >= static_cast<int>(m_items.size()) || m_hashWatcher->isRunning())
    {
        return;
    }
    const ConflictItem item = m_items.at(row);
    if (!QFileInfo(item.source).isFile() || !QFileInfo(item.targetPath).isFile())
    {
        m_table->item(row, identicalColumn)->setText(tr("n/a (not files)"));
        return;
    }
    m_hashRow = row;
    m_table->item(row, identicalColumn)->setText(tr("hashing..."));
    const QFuture<bool> future = QtConcurrent::run([item] {
        const auto sourceHash = win::hashFile(item.source, QStringLiteral("SHA256"));
        const auto targetHash = win::hashFile(item.targetPath, QStringLiteral("SHA256"));
        return sourceHash.has_value() && targetHash.has_value() && sourceHash.value() == targetHash.value();
    });
    m_hashWatcher->setFuture(future);
}

} // namespace fc
