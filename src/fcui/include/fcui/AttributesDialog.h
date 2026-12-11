#pragma once

#include "fcwin/FileOps.h"

#include <QDialog>
#include <QStringList>

#include <cstdint>

class QCheckBox;
class QDateTimeEdit;
class QLabel;

namespace fc {

// Modal dialog for changing file attributes and timestamps of the selected
// items. Attribute checkboxes are tri-state: PartiallyChecked means "leave
// unchanged". Times are only applied when their "change" box is ticked.
// The dialog does not touch the filesystem itself; MainWindow turns the
// result into a queued SetAttributes operation.
class AttributesDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit AttributesDialog(const QStringList& paths, QWidget* parent = nullptr);

    [[nodiscard]] std::uint32_t setMask() const;
    [[nodiscard]] std::uint32_t clearMask() const;
    [[nodiscard]] win::FileTimesSpec times() const;
    [[nodiscard]] bool hasChanges() const;

private:
    [[nodiscard]] std::uint32_t toggledMask(bool wantSet) const;

    QCheckBox* m_readOnlyCheck = nullptr;   // NOLINT: Qt-parented widget
    QCheckBox* m_hiddenCheck = nullptr;     // NOLINT: Qt-parented widget
    QCheckBox* m_systemCheck = nullptr;     // NOLINT: Qt-parented widget
    QCheckBox* m_archiveCheck = nullptr;    // NOLINT: Qt-parented widget
    QCheckBox* m_createdCheck = nullptr;    // NOLINT: Qt-parented widget
    QCheckBox* m_modifiedCheck = nullptr;   // NOLINT: Qt-parented widget
    QCheckBox* m_accessedCheck = nullptr;   // NOLINT: Qt-parented widget
    QDateTimeEdit* m_createdEdit = nullptr;   // NOLINT: Qt-parented widget
    QDateTimeEdit* m_modifiedEdit = nullptr;  // NOLINT: Qt-parented widget
    QDateTimeEdit* m_accessedEdit = nullptr;  // NOLINT: Qt-parented widget
    QLabel* m_noteLabel = nullptr;          // NOLINT: Qt-parented widget
};

} // namespace fc
