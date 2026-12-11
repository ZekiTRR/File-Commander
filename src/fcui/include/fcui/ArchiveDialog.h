#pragma once

#include "fpfs/ArchiveProvider.h"

#include <QDialog>
#include <QString>

#include <optional>

class QComboBox;
class QLineEdit;
class QPushButton;

namespace fc {

// "Create archive" form: format, compression level, optional password and
// output path. The caller runs the actual (asynchronous) creation.
class ArchiveDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit ArchiveDialog(const QString& suggestedPath, QWidget* parent = nullptr);

    [[nodiscard]] QString archivePath() const;
    [[nodiscard]] CreateArchiveOptions options() const;

private:
    QComboBox* m_formatCombo = nullptr;
    QComboBox* m_levelCombo = nullptr;
    QLineEdit* m_pathEdit = nullptr;
    QLineEdit* m_passwordEdit = nullptr;
    QLineEdit* m_passwordConfirmEdit = nullptr;
};

// Asks for an archive password (masked input). Returns nullopt on cancel.
[[nodiscard]] std::optional<QString> promptArchivePassword(const QString& archivePath, QWidget* parent);

} // namespace fc
