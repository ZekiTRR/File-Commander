#include "fcui/ConflictDialog.h"

#include "fcui/FileCompareDialog.h"
#include "fcui/Formatting.h"
#include "fcui/UiStyle.h"
#include "fcwin/Hash.h"

#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFrame>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QPromise>
#include <QPushButton>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace fc {
namespace {

constexpr int fileColumn = 0;
constexpr int sizesColumn = 1;
constexpr int modifiedColumn = 2;
constexpr int identicalColumn = 3;
constexpr int decisionColumn = 4;

// Role offsets on the table items interpreted by ConflictDelegate.
constexpr int subTextRole = Qt::UserRole + 1;
constexpr int toneRole = Qt::UserRole + 2; // 0 normal, 1 ok, 2 danger, 3 muted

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

QString formatModified(const QDateTime& value)
{
    return value.isValid() ? QLocale().toString(value.toLocalTime(), QLocale::ShortFormat) : QStringLiteral("-");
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

QComboBox* decisionComboAt(const QTableWidget* table, int row)
{
    QWidget* widget = table->cellWidget(row, decisionColumn);
    if (widget == nullptr)
    {
        return nullptr;
    }
    if (auto* combo = qobject_cast<QComboBox*>(widget))
    {
        return combo;
    }
    return widget->findChild<QComboBox*>();
}

// Two-line rows: bold-ish main value with a muted context line, a hairline
// separator and a tinted selection, matching the dialog design language.
class ConflictDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        painter->save();
        const uistyle::Tokens t = uistyle::tokens();
        const QRect r = option.rect;
        const bool selected = (option.state & QStyle::State_Selected) != 0;
        const bool hovered = (option.state & QStyle::State_MouseOver) != 0;
        if (selected)
        {
            painter->fillRect(r, t.selection);
            if (index.column() == fileColumn)
            {
                painter->fillRect(QRect(r.left(), r.top(), 2, r.height()), t.accent);
            }
        }
        else if (hovered)
        {
            painter->fillRect(r, t.raised);
        }
        painter->fillRect(QRect(r.left() + 10, r.bottom(), r.width() - 20, 1), t.lineSoft);

        const QString main = index.data(Qt::DisplayRole).toString();
        const QString sub = index.data(subTextRole).toString();
        const int tone = index.data(toneRole).toInt();
        const QFont mainFont = option.font;
        QFont subFont = option.font;
        subFont.setPointSizeF(std::max(7.0, subFont.pointSizeF() - 1.0));
        const QFontMetrics fm(mainFont);
        const QFontMetrics sfm(subFont);
        const int x = r.left() + 10;
        const int width = std::max(0, r.width() - 20);
        QColor mainColor = t.text;
        if (tone == 1)
        {
            mainColor = t.ok;
        }
        else if (tone == 2)
        {
            mainColor = t.danger;
        }
        else if (tone == 3)
        {
            mainColor = t.text3;
        }
        if (selected && tone == 0)
        {
            mainColor = t.selectionText;
        }
        QColor subColor = selected ? uistyle::mix(t.selectionText, t.selection, 72) : t.text3;
        if (sub.isEmpty())
        {
            painter->setFont(mainFont);
            painter->setPen(mainColor);
            painter->drawText(QRect(x, r.top(), width, r.height()), Qt::AlignVCenter | Qt::AlignLeft,
                              fm.elidedText(main, Qt::ElideRight, width));
        }
        else
        {
            const int total = fm.height() + sfm.height() + 2;
            const int top = r.top() + std::max(0, (r.height() - total) / 2);
            painter->setFont(mainFont);
            painter->setPen(mainColor);
            painter->drawText(QRect(x, top, width, fm.height()), Qt::AlignVCenter | Qt::AlignLeft,
                              fm.elidedText(main, Qt::ElideRight, width));
            painter->setFont(subFont);
            painter->setPen(subColor);
            painter->drawText(QRect(x, top + fm.height() + 2, width, sfm.height()),
                              Qt::AlignVCenter | Qt::AlignLeft, sfm.elidedText(sub, Qt::ElideRight, width));
        }
        painter->restore();
    }

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        Q_UNUSED(option);
        Q_UNUSED(index);
        return {140, 40};
    }
};

} // namespace

ConflictDialog::ConflictDialog(QList<ConflictItem> items, std::uint64_t neededBytes, std::int64_t freeBytes,
                               QWidget* parent)
    : QDialog(parent)
    , m_items(std::move(items))
{
    setWindowTitle(tr("File Conflicts"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(960, 540);
    uistyle::applyStyle(this);
    const uistyle::Tokens tokens = uistyle::tokens();
    setStyleSheet(styleSheet()
                  + QStringLiteral("#conflictFooter { background-color: %1; border-top: 1px solid %2; }")
                        .arg(tokens.chrome.name(), tokens.lineSoft.name()));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    auto* content = new QWidget(this);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(20, 18, 20, 12);
    layout->setSpacing(12);
    root->addWidget(content, 1);

    // Header: title + one-line context (no icons).
    auto* titleLabel = uistyle::makeLabel(tr("Files already exist in the destination"), "title", content);
    titleLabel->setWordWrap(true);
    layout->addWidget(titleLabel);
    QString targetFolder = m_items.isEmpty() ? QString() : QFileInfo(m_items.first().targetPath).absolutePath();
    if (targetFolder.isEmpty() && !m_items.isEmpty())
    {
        targetFolder = QFileInfo(m_items.first().targetPath).path();
    }
    auto* subtitleLabel =
        uistyle::makeLabel(tr("%n file(s) collide with existing items in %1", nullptr, static_cast<int>(m_items.size()))
                               .arg(QDir::toNativeSeparators(targetFolder)),
                           "sub", content);
    subtitleLabel->setWordWrap(true);
    layout->addWidget(subtitleLabel);

    m_table = new QTableWidget(static_cast<int>(m_items.size()), 5, content);
    m_table->setHorizontalHeaderLabels(
        {tr("File (source → target)"), tr("Sizes (source → target)"), tr("Modified (source → target)"),
         tr("Identical"), tr("Decision")});
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setShowGrid(false);
    m_table->setAlternatingRowColors(false);
    m_table->setMouseTracking(true);
    m_table->setItemDelegate(new ConflictDelegate(m_table));
    m_table->verticalHeader()->hide();
    m_table->verticalHeader()->setDefaultSectionSize(40);
    m_table->horizontalHeader()->setHighlightSections(false);
    m_table->horizontalHeader()->setFixedHeight(30);
    m_table->horizontalHeader()->setSectionResizeMode(fileColumn, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(sizesColumn, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(modifiedColumn, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(identicalColumn, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(decisionColumn, QHeaderView::Fixed);
    m_table->setColumnWidth(decisionColumn, 168);
    m_table->setAccessibleName(tr("File conflicts"));
    m_table->setAccessibleDescription(
        tr("Source and target files that already exist, with a decision for each"));

    for (int row = 0; row < static_cast<int>(m_items.size()); ++row)
    {
        const ConflictItem& item = m_items.at(row);
        const QString source = QDir::toNativeSeparators(item.source);
        const QString target = QDir::toNativeSeparators(item.targetPath);

        QString fileName = QFileInfo(item.source).fileName();
        if (fileName.isEmpty())
        {
            fileName = source;
        }
        auto* fileItem = new QTableWidgetItem(fileName);
        fileItem->setData(subTextRole, source + QStringLiteral(" → ") + target);
        m_table->setItem(row, fileColumn, fileItem);

        auto* sizesItem = new QTableWidgetItem(
            tr("%1 → %2").arg(formatSize(item.sourceSize), formatSize(item.targetSize)));
        sizesItem->setData(Qt::ForegroundRole, tokens.text2);
        m_table->setItem(row, sizesColumn, sizesItem);

        auto* modifiedItem = new QTableWidgetItem(formatModified(item.sourceModified));
        modifiedItem->setData(subTextRole, formatModified(item.targetModified));
        m_table->setItem(row, modifiedColumn, modifiedItem);

        auto* identicalItem = new QTableWidgetItem(tr("unknown"));
        identicalItem->setData(toneRole, 3);
        m_table->setItem(row, identicalColumn, identicalItem);

        auto* holder = new QWidget(m_table);
        auto* holderLayout = new QHBoxLayout(holder);
        holderLayout->setContentsMargins(6, 6, 6, 6);
        auto* combo = new QComboBox(holder);
        combo->setAccessibleName(tr("Decision for %1").arg(fileName));
        combo->setFixedHeight(28);
        addPolicyItems(combo, false);
        combo->setCurrentIndex(combo->findData(static_cast<int>(ConflictPolicy::AutoRename)));
        holderLayout->addWidget(combo);
        m_table->setCellWidget(row, decisionColumn, holder);
    }
    m_table->selectRow(0);
    layout->addWidget(m_table, 1);

    const auto makeBulkButton = [this, content](const QString& text, ConflictPolicy policy) {
        auto* button = uistyle::makeButton(text, "ghost", content);
        connect(button, &QPushButton::clicked, this, [this, policy] { applyDecisionToAll(policy); });
        return button;
    };
    auto* overwriteAllButton = makeBulkButton(tr("Overwrite all"), ConflictPolicy::Overwrite);
    auto* skipAllButton = makeBulkButton(tr("Skip all"), ConflictPolicy::Skip);
    auto* renameAllButton = makeBulkButton(tr("Auto-rename all"), ConflictPolicy::AutoRename);
    auto* compareButton = uistyle::makeButton(tr("Compare..."), "ghost", content);
    connect(compareButton, &QPushButton::clicked, this, &ConflictDialog::compareSelected);
    auto* hashButton = uistyle::makeButton(tr("Check identical (SHA-256)"), "ghost", content);
    connect(hashButton, &QPushButton::clicked, this, &ConflictDialog::hashSelected);

    // Bulk action row sits right under the header, as a toolbar of quiet actions.
    auto* applyRow = new QHBoxLayout();
    applyRow->setSpacing(4);
    applyRow->addWidget(overwriteAllButton);
    applyRow->addWidget(skipAllButton);
    applyRow->addWidget(renameAllButton);
    applyRow->addStretch(1);
    applyRow->addWidget(hashButton);
    applyRow->addWidget(compareButton);
    layout->insertLayout(2, applyRow);

    m_spaceLabel = new QLabel(content);
    uistyle::setRole(m_spaceLabel, "sub");
    uistyle::applyLabelFont(m_spaceLabel, "sub");
    m_spaceLabel->setTextFormat(Qt::RichText);
    if (freeBytes >= 0)
    {
        QString text = tr("Free space on target drive: %1").arg(formatFreeSpace(freeBytes));
        bool notEnough = false;
        if (neededBytes > 0)
        {
            text += tr(" — operation needs about %1.").arg(formatSize(neededBytes));
            if (static_cast<std::int64_t>(neededBytes) > freeBytes)
            {
                text += tr(" Not enough free space; files may fail partway through.");
                notEnough = true;
            }
        }
        const QString dotColor = notEnough ? tokens.danger.name() : tokens.ok.name();
        m_spaceLabel->setText(
            QStringLiteral("<span style=\"color:%1\">&#9679;</span>&nbsp; %2").arg(dotColor, text.toHtmlEscaped()));
    }
    layout->addWidget(m_spaceLabel);

    m_innerPolicyCombo = new QComboBox(content);
    m_innerPolicyCombo->setAccessibleName(tr("Conflicts inside copied folders"));
    addPolicyItems(m_innerPolicyCombo, false);
    m_innerPolicyCombo->setCurrentIndex(m_innerPolicyCombo->findData(static_cast<int>(ConflictPolicy::AutoRename)));
    auto* innerLabel = uistyle::makeLabel(tr("Conflicts inside copied folders:"), "field", content);
    auto* innerRow = new QHBoxLayout();
    innerRow->setSpacing(8);
    innerRow->addWidget(innerLabel);
    innerRow->addWidget(m_innerPolicyCombo);
    innerRow->addStretch(1);
    layout->addLayout(innerRow);

    m_hashWatcher = new QFutureWatcher<bool>(this);
    connect(m_hashWatcher, &QFutureWatcher<bool>::finished, this, [this] {
        const bool identical = m_hashWatcher->result();
        if (m_hashRow >= 0 && m_hashRow < m_table->rowCount())
        {
            if (QTableWidgetItem* cellItem = m_table->item(m_hashRow, identicalColumn))
            {
                cellItem->setText(identical ? tr("yes (SHA-256)") : tr("no"));
                cellItem->setData(toneRole, identical ? 1 : 2);
            }
        }
        m_hashRow = -1;
    });

    // Footer bar with the primary action on the right.
    auto* footer = new QFrame(this);
    footer->setObjectName(QStringLiteral("conflictFooter"));
    auto* footLayout = new QHBoxLayout(footer);
    footLayout->setContentsMargins(20, 10, 20, 10);
    footLayout->setSpacing(8);
    auto* footHint = uistyle::makeLabel(tr("Each file keeps its own decision unless you apply one to all."), "hint",
                                        footer);
    footLayout->addWidget(footHint);
    footLayout->addStretch(1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, footer);
    if (QPushButton* okButton = buttons->button(QDialogButtonBox::Ok))
    {
        okButton->setText(tr("Apply"));
        uistyle::setKind(okButton, "primary");
        okButton->setDefault(true);
    }
    if (QPushButton* cancelButton = buttons->button(QDialogButtonBox::Cancel))
    {
        uistyle::setKind(cancelButton, "ghost");
    }
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    footLayout->addWidget(buttons);
    root->addWidget(footer);
}

QHash<QString, ConflictPolicy> ConflictDialog::decisions() const
{
    QHash<QString, ConflictPolicy> result;
    for (int row = 0; row < static_cast<int>(m_items.size()); ++row)
    {
        const QComboBox* combo = decisionComboAt(m_table, row);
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
        if (QComboBox* combo = decisionComboAt(m_table, row))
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
        if (QTableWidgetItem* cellItem = m_table->item(row, identicalColumn))
        {
            cellItem->setText(tr("n/a (not files)"));
            cellItem->setData(toneRole, 3);
        }
        return;
    }
    m_hashRow = row;
    if (QTableWidgetItem* cellItem = m_table->item(row, identicalColumn))
    {
        cellItem->setText(tr("hashing..."));
        cellItem->setData(toneRole, 3);
    }
    const QFuture<bool> future = QtConcurrent::run([item] {
        const auto sourceHash = win::hashFile(item.source, QStringLiteral("SHA256"));
        const auto targetHash = win::hashFile(item.targetPath, QStringLiteral("SHA256"));
        return sourceHash.has_value() && targetHash.has_value() && sourceHash.value() == targetHash.value();
    });
    m_hashWatcher->setFuture(future);
}

} // namespace fc
