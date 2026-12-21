#include "fcui/IconPickerDialog.h"

#include "fcwin/IconLibrary.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

namespace fc {
namespace {

constexpr int kMaxGalleryIcons = 1024;

QString iconsDirectory()
{
    const QDir base(QCoreApplication::applicationDirPath());
    const QString packs = base.filePath(QStringLiteral("icons/packs"));
    if (QDir(packs).exists())
    {
        return packs;
    }
    return base.filePath(QStringLiteral("icons"));
}

} // namespace

IconPickerDialog::IconPickerDialog(QWidget* parent) : QDialog(parent)
{
    setWindowTitle(tr("Select Icon"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    buildUi();
    resize(560, 460);
}

void IconPickerDialog::buildUi()
{
    auto* layout = new QVBoxLayout(this);

    m_pathEdit = new QLineEdit(this);
    m_pathEdit->setPlaceholderText(tr("Icon file or icon pack (.icl/.dll/.exe/.ico/.png/.jpg)"));
    auto* browseButton = new QPushButton(tr("Browse..."), this);
    auto* pathRow = new QHBoxLayout();
    pathRow->addWidget(m_pathEdit, 1);
    pathRow->addWidget(browseButton);
    layout->addLayout(pathRow);

    m_indexSpin = new QSpinBox(this);
    m_indexSpin->setRange(0, 1000000);
    m_indexSpin->setToolTip(tr("Zero-based icon index inside an icon library"));
    m_previewLabel = new QLabel(this);
    m_previewLabel->setFixedSize(48, 48);
    m_countLabel = new QLabel(this);
    auto* indexRow = new QHBoxLayout();
    indexRow->addWidget(new QLabel(tr("Icon index:"), this));
    indexRow->addWidget(m_indexSpin);
    indexRow->addWidget(m_previewLabel);
    indexRow->addWidget(m_countLabel, 1);
    layout->addLayout(indexRow);

    layout->addWidget(new QLabel(tr("Icons in pack (click to select):"), this));
    m_gallery = new QListWidget(this);
    m_gallery->setViewMode(QListView::IconMode);
    m_gallery->setResizeMode(QListView::Adjust);
    m_gallery->setIconSize(QSize(40, 40));
    m_gallery->setMovement(QListView::Static);
    m_gallery->setSelectionMode(QAbstractItemView::SingleSelection);
    layout->addWidget(m_gallery, 1);

    auto* buttons = new QHBoxLayout();
    auto* useDefaultButton = new QPushButton(tr("Use Default Icon"), this);
    auto* cancelButton = new QPushButton(tr("Cancel"), this);
    auto* okButton = new QPushButton(tr("OK"), this);
    okButton->setDefault(true);
    buttons->addWidget(useDefaultButton);
    buttons->addStretch(1);
    buttons->addWidget(cancelButton);
    buttons->addWidget(okButton);
    layout->addLayout(buttons);

    connect(browseButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Select Icon or Pack"), startDirectory(),
            tr("Icon Libraries (*.icl *.dll *.exe);;Images (*.png *.ico *.jpg *.jpeg *.bmp *.svg);;All Files (*.*)"));
        if (!path.isEmpty())
        {
            m_pathEdit->setText(QDir::toNativeSeparators(path));
        }
    });
    connect(m_pathEdit, &QLineEdit::textChanged, this, [this](const QString&) {
        if (!m_updating)
        {
            refreshGallery();
            refreshPreview();
        }
    });
    connect(m_indexSpin, &QSpinBox::valueChanged, this, [this](int index) {
        if (!m_updating)
        {
            const int row = m_gallery->currentRow();
            if (row != index && index >= 0 && index < m_gallery->count())
            {
                m_gallery->setCurrentRow(index);
            }
            refreshPreview();
        }
    });
    connect(m_gallery, &QListWidget::currentRowChanged, this, [this](int row) {
        if (!m_updating && row >= 0 && row != m_indexSpin->value())
        {
            m_indexSpin->setValue(row);
        }
    });
    connect(m_gallery, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) { accept(); });
    connect(useDefaultButton, &QPushButton::clicked, this, [this] {
        m_pathEdit->clear();
        m_indexSpin->setValue(0);
        accept();
    });
    connect(cancelButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(okButton, &QPushButton::clicked, this, &QDialog::accept);
}

void IconPickerDialog::setSelection(const QString& path, int index)
{
    m_updating = true;
    m_pathEdit->setText(path);
    m_indexSpin->setValue(qMax(0, index));
    m_updating = false;
    refreshGallery();
    refreshPreview();
}

QString IconPickerDialog::iconPath() const
{
    return m_pathEdit->text().trimmed();
}

int IconPickerDialog::iconIndex() const
{
    return m_pathEdit->text().trimmed().isEmpty() ? 0 : m_indexSpin->value();
}

QString IconPickerDialog::startDirectory() const
{
    const QString current = m_pathEdit->text().trimmed();
    if (!current.isEmpty())
    {
        return QFileInfo(current).absolutePath();
    }
    const QString dir = iconsDirectory();
    return QDir(dir).exists() ? dir : QCoreApplication::applicationDirPath();
}

void IconPickerDialog::refreshPreview()
{
    const QString path = m_pathEdit->text().trimmed();
    const int count = win::iconLibraryCount(path);
    m_updating = true;
    if (count > 0)
    {
        m_indexSpin->setMaximum(count - 1);
        if (m_indexSpin->value() > count - 1)
        {
            m_indexSpin->setValue(count - 1);
        }
    }
    m_updating = false;
    m_countLabel->setText(count > 0 ? tr("%n icon(s)", nullptr, count) : tr("No icons"));
    const QIcon icon = win::loadLibraryIcon(path, m_indexSpin->value(), 48);
    m_previewLabel->setPixmap(icon.isNull() ? QPixmap{} : icon.pixmap(48, 48));
}

void IconPickerDialog::refreshGallery()
{
    const QString path = m_pathEdit->text().trimmed();
    m_gallery->clear();
    if (path.isEmpty() || !win::isIconLibraryFile(path))
    {
        return;
    }
    const int count = win::iconLibraryCount(path);
    if (count <= 0)
    {
        return;
    }
    const QList<QIcon> icons = win::loadLibraryPreviewIcons(path, count, 40);
    m_updating = true;
    for (int i = 0; i < icons.size() && i < kMaxGalleryIcons; ++i)
    {
        auto* item = new QListWidgetItem(QString::number(i), m_gallery);
        item->setIcon(icons.at(i));
        item->setTextAlignment(Qt::AlignCenter);
        item->setToolTip(tr("Icon %1").arg(i));
    }
    const int current = m_indexSpin->value();
    if (current >= 0 && current < m_gallery->count())
    {
        m_gallery->setCurrentRow(current);
    }
    m_updating = false;
}

} // namespace fc
