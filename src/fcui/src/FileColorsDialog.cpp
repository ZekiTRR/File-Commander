#include "fcui/FileColorsDialog.h"

#include "fccore/Settings.h"

#include <QColorDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

namespace fc {

FileColorsDialog::FileColorsDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("File Type Colors"));
    setModal(true);

    m_table = new QTableWidget(this);
    m_table->setColumnCount(3);
    m_table->setHorizontalHeaderLabels({tr("Pattern"), tr("Color"), tr("Remove")});
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_table->verticalHeader()->hide();

    auto* addButton = new QPushButton(tr("Add rule"), this);
    connect(addButton, &QPushButton::clicked, this, [this] { addRow({QStringLiteral("*.ext"), QColor(Qt::white)}); });
    auto* defaultsButton = new QPushButton(tr("Restore defaults"), this);
    connect(defaultsButton, &QPushButton::clicked, this, [this] {
        m_table->setRowCount(0);
        for (const FileTableModel::FileColorRule& rule : defaultRules())
        {
            addRow(rule);
        }
    });

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &FileColorsDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &FileColorsDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_table, 1);
    auto* row = new QHBoxLayout();
    row->addWidget(addButton);
    row->addWidget(defaultsButton);
    row->addStretch(1);
    layout->addLayout(row);
    layout->addWidget(buttons);
    resize(560, 420);
}

void FileColorsDialog::addRow(const FileTableModel::FileColorRule& rule)
{
    const int row = m_table->rowCount();
    m_table->insertRow(row);

    auto* patternEdit = new QLineEdit(rule.pattern, m_table);
    m_table->setCellWidget(row, 0, patternEdit);

    auto* colorButton = new QPushButton(m_table);
    colorButton->setProperty("color", rule.color);
    const auto paintButton = [colorButton](const QColor& color) {
        colorButton->setText(color.name());
        colorButton->setStyleSheet(
            QStringLiteral("background-color: %1;").arg(color.name()));
    };
    paintButton(rule.color);
    connect(colorButton, &QPushButton::clicked, this, [this, colorButton, paintButton] {
        const QColor picked = QColorDialog::getColor(colorButton->property("color").value<QColor>(), this,
                                                     tr("Text color"));
        if (picked.isValid())
        {
            colorButton->setProperty("color", picked);
            paintButton(picked);
        }
    });
    m_table->setCellWidget(row, 1, colorButton);

    auto* removeButton = new QPushButton(tr("Remove"), m_table);
    connect(removeButton, &QPushButton::clicked, this, [this, row] { m_table->removeRow(row); });
    // Row indices shift after removals; resolve the row at click time instead.
    disconnect(removeButton, nullptr, nullptr, nullptr);
    connect(removeButton, &QPushButton::clicked, this, [this, removeButton] {
        for (int r = 0; r < m_table->rowCount(); ++r)
        {
            if (m_table->cellWidget(r, 2) == removeButton)
            {
                m_table->removeRow(r);
                break;
            }
        }
    });
    m_table->setCellWidget(row, 2, removeButton);
}

void FileColorsDialog::setRules(const QList<FileTableModel::FileColorRule>& rules)
{
    m_table->setRowCount(0);
    for (const FileTableModel::FileColorRule& rule : rules)
    {
        addRow(rule);
    }
}

QList<FileTableModel::FileColorRule> FileColorsDialog::rules() const
{
    QList<FileTableModel::FileColorRule> result;
    for (int row = 0; row < m_table->rowCount(); ++row)
    {
        const auto* edit = qobject_cast<QLineEdit*>(m_table->cellWidget(row, 0));
        const auto* button = qobject_cast<QPushButton*>(m_table->cellWidget(row, 1));
        if (edit == nullptr || button == nullptr)
        {
            continue;
        }
        const QString pattern = edit->text().trimmed();
        const QColor color = button->property("color").value<QColor>();
        if (!pattern.isEmpty() && color.isValid())
        {
            result.append({pattern, color});
        }
    }
    return result;
}

QList<FileTableModel::FileColorRule> FileColorsDialog::defaultRules()
{
    const auto byExtension = [](const QStringList& extensions, const char* colorHex) {
        QList<FileTableModel::FileColorRule> rules;
        for (const QString& ext : extensions)
        {
            rules.append({ext, QColor(QLatin1String(colorHex))});
        }
        return rules;
    };
    QList<FileTableModel::FileColorRule> rules;
    rules += byExtension({QStringLiteral("zip"), QStringLiteral("rar"), QStringLiteral("7z"),
                          QStringLiteral("tar"), QStringLiteral("gz"), QStringLiteral("bz2"),
                          QStringLiteral("xz"), QStringLiteral("iso")},
                         "#a678d8");
    rules += byExtension({QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("png"),
                          QStringLiteral("gif"), QStringLiteral("bmp"), QStringLiteral("webp"),
                          QStringLiteral("tif"), QStringLiteral("tiff"), QStringLiteral("svg"),
                          QStringLiteral("ico")},
                         "#6abe30");
    rules += byExtension({QStringLiteral("mp3"), QStringLiteral("wav"), QStringLiteral("flac"),
                          QStringLiteral("ogg"), QStringLiteral("m4a"), QStringLiteral("aac")},
                         "#e08a3c");
    rules += byExtension({QStringLiteral("mp4"), QStringLiteral("mkv"), QStringLiteral("avi"),
                          QStringLiteral("mov"), QStringLiteral("wmv"), QStringLiteral("webm")},
                         "#e04c78");
    rules += byExtension({QStringLiteral("pdf"), QStringLiteral("doc"), QStringLiteral("docx"),
                          QStringLiteral("xls"), QStringLiteral("xlsx"), QStringLiteral("ppt"),
                          QStringLiteral("pptx"), QStringLiteral("txt"), QStringLiteral("md")},
                         "#4f9fd8");
    rules += byExtension({QStringLiteral("exe"), QStringLiteral("dll"), QStringLiteral("msi"),
                          QStringLiteral("bat"), QStringLiteral("cmd"), QStringLiteral("com"),
                          QStringLiteral("scr")},
                         "#d8b13c");
    return rules;
}

QList<FileTableModel::FileColorRule> FileColorsDialog::loadFromSettings()
{
    const QString stored = Settings::instance().value(QStringLiteral("view/fileColorsV1")).toString();
    if (stored.isEmpty())
    {
        return defaultRules();
    }
    QList<FileTableModel::FileColorRule> rules;
    const QJsonDocument document = QJsonDocument::fromJson(stored.toUtf8());
    if (document.isArray())
    {
        for (const QJsonValue& value : document.array())
        {
            if (!value.isObject())
            {
                continue;
            }
            const QJsonObject object = value.toObject();
            const QString pattern = object.value(QStringLiteral("pattern")).toString();
            const QColor color(object.value(QStringLiteral("color")).toString());
            if (!pattern.isEmpty() && color.isValid())
            {
                rules.append({pattern, color});
            }
        }
    }
    return rules;
}

void FileColorsDialog::saveToSettings(const QList<FileTableModel::FileColorRule>& rules)
{
    QJsonArray array;
    for (const FileTableModel::FileColorRule& rule : rules)
    {
        array.append(QJsonObject{{QStringLiteral("pattern"), rule.pattern},
                                 {QStringLiteral("color"), rule.color.name()}});
    }
    Settings::instance().setValue(QStringLiteral("view/fileColorsV1"),
                                  QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

} // namespace fc
