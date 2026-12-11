#include "fcui/BookmarksDialog.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QHBoxLayout>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

namespace fc {

BookmarksDialog::BookmarksDialog(QStringList bookmarks, QString currentPath, QWidget* parent)
    : QDialog(parent)
    , m_currentPath(std::move(currentPath))
{
    setWindowTitle(tr("Bookmarks"));
    setModal(true);

    m_list = new QListWidget(this);
    for (const QString& path : bookmarks)
    {
        if (!path.isEmpty())
        {
            auto* item = new QListWidgetItem(QDir::toNativeSeparators(path), m_list);
            item->setData(Qt::UserRole, path);
        }
    }

    auto* addButton = new QPushButton(tr("Add Current Folder"), this);
    m_removeButton = new QPushButton(tr("Remove"), this);
    m_removeButton->setEnabled(false);
    connect(addButton, &QPushButton::clicked, this, &BookmarksDialog::addCurrentPath);
    connect(m_removeButton, &QPushButton::clicked, this, [this] {
        const int row = m_list->currentRow();
        if (row >= 0)
        {
            delete m_list->takeItem(row);
        }
    });
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        m_removeButton->setEnabled(row >= 0);
    });
    connect(m_list, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        m_removeButton->click();
    });

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &BookmarksDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &BookmarksDialog::reject);

    auto* buttonRow = new QHBoxLayout();
    buttonRow->addWidget(addButton);
    buttonRow->addWidget(m_removeButton);
    buttonRow->addStretch(1);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_list, 1);
    layout->addLayout(buttonRow);
    layout->addWidget(buttons);
    resize(520, 360);
}

void BookmarksDialog::addCurrentPath()
{
    if (m_currentPath.isEmpty())
    {
        return;
    }
    for (int i = 0; i < m_list->count(); ++i)
    {
        if (m_list->item(i)->data(Qt::UserRole).toString().compare(m_currentPath, Qt::CaseInsensitive) == 0)
        {
            m_list->setCurrentRow(i);
            return;
        }
    }
    auto* item = new QListWidgetItem(QDir::toNativeSeparators(m_currentPath), m_list);
    item->setData(Qt::UserRole, m_currentPath);
    m_list->setCurrentItem(item);
}

QStringList BookmarksDialog::bookmarks() const
{
    QStringList result;
    for (int i = 0; i < m_list->count(); ++i)
    {
        result.append(m_list->item(i)->data(Qt::UserRole).toString());
    }
    return result;
}

} // namespace fc
