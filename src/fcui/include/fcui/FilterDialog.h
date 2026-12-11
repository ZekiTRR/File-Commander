#pragma once

#include <QDialog>
#include <QString>

class QCheckBox;
class QLineEdit;

namespace fc {

// Filter dialog for the file panel: extension list plus required-attributes
// checkboxes, applied on top of the quick name filter.
class FilterDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit FilterDialog(QWidget* parent = nullptr);

    void setExtensionText(const QString& text);
    [[nodiscard]] QString extensionText() const;
    void setAttributeRequired(std::uint32_t required);
    [[nodiscard]] std::uint32_t attributeRequired() const;

private:
    QLineEdit* m_extensionEdit = nullptr;
    QCheckBox* m_archiveCheck = nullptr;
    QCheckBox* m_readonlyCheck = nullptr;
    QCheckBox* m_hiddenCheck = nullptr;
    QCheckBox* m_systemCheck = nullptr;
    QCheckBox* m_temporaryCheck = nullptr;
    QCheckBox* m_compressedCheck = nullptr;
    QCheckBox* m_encryptedCheck = nullptr;
};

} // namespace fc
