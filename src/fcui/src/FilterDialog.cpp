#include "fcui/FilterDialog.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QVBoxLayout>

namespace fc {
namespace {

// FILE_ATTRIBUTE_* bits mirrored locally (the UI layer avoids windows.h).
constexpr std::uint32_t attrReadOnly = 0x00000001;
constexpr std::uint32_t attrHidden = 0x00000002;
constexpr std::uint32_t attrSystem = 0x00000004;
constexpr std::uint32_t attrDirectory = 0x00000010;
constexpr std::uint32_t attrArchive = 0x00000020;
constexpr std::uint32_t attrTemporary = 0x00000100;
constexpr std::uint32_t attrCompressed = 0x00000800;
constexpr std::uint32_t attrEncrypted = 0x00004000;

} // namespace

FilterDialog::FilterDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Filter Files"));
    setModal(true);

    m_extensionEdit = new QLineEdit(this);
    m_extensionEdit->setPlaceholderText(QStringLiteral("txt, jpg, *.pdf"));
    m_extensionEdit->setToolTip(
        tr("Comma-separated extensions. Empty means all extensions. Directories are included only when their name carries a listed extension."));

    auto* attributesGroup = new QGroupBox(tr("Must have attributes"), this);
    auto* attributesLayout = new QHBoxLayout(attributesGroup);
    m_archiveCheck = new QCheckBox(tr("Archive"), this);
    m_readonlyCheck = new QCheckBox(tr("Read-only"), this);
    m_hiddenCheck = new QCheckBox(tr("Hidden"), this);
    m_systemCheck = new QCheckBox(tr("System"), this);
    m_temporaryCheck = new QCheckBox(tr("Temporary"), this);
    m_compressedCheck = new QCheckBox(tr("Compressed"), this);
    m_encryptedCheck = new QCheckBox(tr("Encrypted"), this);
    attributesLayout->addWidget(m_archiveCheck);
    attributesLayout->addWidget(m_readonlyCheck);
    attributesLayout->addWidget(m_hiddenCheck);
    attributesLayout->addWidget(m_systemCheck);
    attributesLayout->addWidget(m_temporaryCheck);
    attributesLayout->addWidget(m_compressedCheck);
    attributesLayout->addWidget(m_encryptedCheck);
    attributesLayout->addStretch(1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* form = new QFormLayout();
    form->addRow(tr("Extensions:"), m_extensionEdit);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(attributesGroup);
    layout->addWidget(new QLabel(tr("Files not matching the extension list or the checked attributes are hidden. "
                                    "The quick name filter (Ctrl+F) applies additionally."),
                                 this));
    layout->addWidget(buttons);
    resize(560, 220);
}

void FilterDialog::setExtensionText(const QString& text)
{
    m_extensionEdit->setText(text);
}

QString FilterDialog::extensionText() const
{
    return m_extensionEdit->text();
}

void FilterDialog::setAttributeRequired(std::uint32_t required)
{
    m_readonlyCheck->setChecked((required & attrReadOnly) != 0);
    m_hiddenCheck->setChecked((required & attrHidden) != 0);
    m_systemCheck->setChecked((required & attrSystem) != 0);
    m_archiveCheck->setChecked((required & attrArchive) != 0);
    m_temporaryCheck->setChecked((required & attrTemporary) != 0);
    m_compressedCheck->setChecked((required & attrCompressed) != 0);
    m_encryptedCheck->setChecked((required & attrEncrypted) != 0);
    (void)attrDirectory;
}

std::uint32_t FilterDialog::attributeRequired() const
{
    std::uint32_t required = 0;
    if (m_readonlyCheck->isChecked())
    {
        required |= attrReadOnly;
    }
    if (m_hiddenCheck->isChecked())
    {
        required |= attrHidden;
    }
    if (m_systemCheck->isChecked())
    {
        required |= attrSystem;
    }
    if (m_archiveCheck->isChecked())
    {
        required |= attrArchive;
    }
    if (m_temporaryCheck->isChecked())
    {
        required |= attrTemporary;
    }
    if (m_compressedCheck->isChecked())
    {
        required |= attrCompressed;
    }
    if (m_encryptedCheck->isChecked())
    {
        required |= attrEncrypted;
    }
    return required;
}

} // namespace fc
