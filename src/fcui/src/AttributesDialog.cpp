#include "fcui/AttributesDialog.h"

#include <QCheckBox>
#include <QDateTimeEdit>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QVBoxLayout>

#include <array>
#include <utility>
#include <vector>

namespace fc {
namespace {

// Mirror of FILE_ATTRIBUTE_* values; the UI layer does not include windows.h.
constexpr std::uint32_t attributeReadOnly = 0x00000001;
constexpr std::uint32_t attributeHidden = 0x00000002;
constexpr std::uint32_t attributeSystem = 0x00000004;
constexpr std::uint32_t attributeArchive = 0x00000020;

Qt::CheckState stateFor(std::uint32_t mask, const std::vector<std::uint32_t>& values)
{
    bool anySet = false;
    bool anyClear = false;
    for (const std::uint32_t value : values)
    {
        if ((value & mask) != 0)
        {
            anySet = true;
        }
        else
        {
            anyClear = true;
        }
    }
    if (anySet && anyClear)
    {
        return Qt::PartiallyChecked;
    }
    return anySet ? Qt::Checked : Qt::Unchecked;
}

QDateTimeEdit* makeTimeEdit(QWidget* parent)
{
    auto* edit = new QDateTimeEdit(parent);
    edit->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    edit->setCalendarPopup(true);
    edit->setEnabled(false);
    return edit;
}

} // namespace

AttributesDialog::AttributesDialog(const QStringList& paths, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Change Attributes (%1 item(s))").arg(paths.size()));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    std::vector<std::uint32_t> attributeValues;
    std::vector<win::FileTimesSpec> timesValues;
    for (const QString& path : paths)
    {
        if (const auto result = win::getPathAttributes(path); result.has_value())
        {
            attributeValues.push_back(result->attributes);
            timesValues.push_back(result->times);
        }
    }

    const auto makeAttributeCheck = [this, &attributeValues](const QString& text, std::uint32_t mask) {
        auto* check = new QCheckBox(text, this);
        check->setTristate(true);
        check->setCheckState(attributeValues.empty() ? Qt::PartiallyChecked : stateFor(mask, attributeValues));
        return check;
    };
    m_readOnlyCheck = makeAttributeCheck(tr("Read-only"), attributeReadOnly);
    m_hiddenCheck = makeAttributeCheck(tr("Hidden"), attributeHidden);
    m_systemCheck = makeAttributeCheck(tr("System"), attributeSystem);
    m_archiveCheck = makeAttributeCheck(tr("Archive"), attributeArchive);

    auto* attributesBox = new QGroupBox(tr("Attributes"), this);
    auto* attributesLayout = new QVBoxLayout(attributesBox);
    attributesLayout->addWidget(m_readOnlyCheck);
    attributesLayout->addWidget(m_hiddenCheck);
    attributesLayout->addWidget(m_systemCheck);
    attributesLayout->addWidget(m_archiveCheck);
    attributesLayout->addWidget(new QLabel(tr("A half-ticked box leaves the attribute unchanged."), attributesBox));

    m_createdEdit = makeTimeEdit(this);
    m_modifiedEdit = makeTimeEdit(this);
    m_accessedEdit = makeTimeEdit(this);
    if (!timesValues.empty())
    {
        if (timesValues.front().created.has_value())
        {
            m_createdEdit->setDateTime(*timesValues.front().created);
        }
        if (timesValues.front().modified.has_value())
        {
            m_modifiedEdit->setDateTime(*timesValues.front().modified);
        }
        if (timesValues.front().accessed.has_value())
        {
            m_accessedEdit->setDateTime(*timesValues.front().accessed);
        }
    }

    const auto makeTimeRow = [this](const QString& text, QCheckBox*& check, QDateTimeEdit* edit) {
        check = new QCheckBox(text, this);
        connect(check, &QCheckBox::toggled, edit, &QWidget::setEnabled);
        return check;
    };
    m_createdCheck = makeTimeRow(tr("Created"), m_createdCheck, m_createdEdit);
    m_modifiedCheck = makeTimeRow(tr("Modified"), m_modifiedCheck, m_modifiedEdit);
    m_accessedCheck = makeTimeRow(tr("Accessed"), m_accessedCheck, m_accessedEdit);

    auto* timesBox = new QGroupBox(tr("Timestamps"), this);
    auto* timesForm = new QFormLayout(timesBox);
    timesForm->addRow(m_createdCheck, m_createdEdit);
    timesForm->addRow(m_modifiedCheck, m_modifiedEdit);
    timesForm->addRow(m_accessedCheck, m_accessedEdit);

    m_noteLabel = new QLabel(this);
    if (paths.size() > 1)
    {
        m_noteLabel->setText(tr("Applies to all selected items."));
    }
    else if (paths.size() == 1)
    {
        m_noteLabel->setText(paths.first());
    }

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(attributesBox);
    layout->addWidget(timesBox);
    layout->addWidget(m_noteLabel);
    layout->addWidget(buttons);
    resize(420, 360);
}

std::uint32_t AttributesDialog::toggledMask(bool wantSet) const
{
    const std::array<std::pair<const QCheckBox*, std::uint32_t>, 4> entries{{
        {m_readOnlyCheck, attributeReadOnly},
        {m_hiddenCheck, attributeHidden},
        {m_systemCheck, attributeSystem},
        {m_archiveCheck, attributeArchive},
    }};
    std::uint32_t mask = 0;
    for (const auto& [check, bit] : entries)
    {
        const Qt::CheckState state = check->checkState();
        if ((wantSet && state == Qt::Checked) || (!wantSet && state == Qt::Unchecked))
        {
            mask |= bit;
        }
    }
    return mask;
}

std::uint32_t AttributesDialog::setMask() const
{
    return toggledMask(true);
}

std::uint32_t AttributesDialog::clearMask() const
{
    return toggledMask(false);
}

win::FileTimesSpec AttributesDialog::times() const
{
    win::FileTimesSpec result;
    if (m_createdCheck->isChecked())
    {
        result.created = m_createdEdit->dateTime();
    }
    if (m_modifiedCheck->isChecked())
    {
        result.modified = m_modifiedEdit->dateTime();
    }
    if (m_accessedCheck->isChecked())
    {
        result.accessed = m_accessedEdit->dateTime();
    }
    return result;
}

bool AttributesDialog::hasChanges() const
{
    const win::FileTimesSpec spec = times();
    return setMask() != 0 || clearMask() != 0 || spec.created.has_value() || spec.modified.has_value() ||
           spec.accessed.has_value();
}

} // namespace fc
