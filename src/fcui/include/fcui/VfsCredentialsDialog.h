#pragma once

#include "fcwin/VfsProvider.h"

#include <QDialog>
#include <QString>

#include <optional>

class QCheckBox;
class QLineEdit;

namespace fc {

// Login prompt for a VFS authority ("ftp://host"). When "remember" is
// checked, the entered credentials are stored in the Windows Credential
// Manager under the authority (see win::storeCredential).
class VfsCredentialsDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit VfsCredentialsDialog(const QString& authority, QWidget* parent = nullptr);

    [[nodiscard]] win::VfsCredentials credentials() const;
    [[nodiscard]] bool remember() const;

private:
    QLineEdit* m_usernameEdit = nullptr;
    QLineEdit* m_passwordEdit = nullptr;
    QCheckBox* m_rememberCheck = nullptr;
};

// Returns the stored credential for `authority` when one exists; otherwise
// asks the user. std::nullopt means the user cancelled.
[[nodiscard]] std::optional<win::VfsCredentials> promptVfsCredentials(const QString& authority, QWidget* parent);

} // namespace fc
