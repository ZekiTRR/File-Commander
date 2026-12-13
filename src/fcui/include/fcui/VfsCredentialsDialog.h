#pragma once

#include "fcwin/VfsProvider.h"

#include <QDialog>
#include <QString>

#include <optional>

class QCheckBox;
class QLineEdit;

namespace fc {

namespace win {
class MasterPasswordStore;
} // namespace win

// The one process-wide master-password vault (default path
// <exe>/config/vault.dat; see win::MasterPasswordStore). MainWindow,
// the Settings vault section and the VFS credential prompt all share
// this instance so an unlock performed in one place is visible in the
// others without re-entering the master password. The instance itself
// is owned by a function-local static (its lifetime is the process);
// callers hold the returned reference/pointer non-owningly.
[[nodiscard]] win::MasterPasswordStore& sharedMasterPasswordStore();

// Login prompt for a VFS authority ("ftp://host"). When "remember" is
// checked, the entered credentials are stored in the Windows Credential
// Manager under the authority (see win::storeCredential). When the
// master vault is unlocked, the fields are prefilled from the vault
// entry for the authority (see setMasterPasswordStore).
class VfsCredentialsDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit VfsCredentialsDialog(const QString& authority, QWidget* parent = nullptr);

    // Overrides the vault consulted for prefill (default:
    // sharedMasterPasswordStore(); nullptr restores that default).
    // Non-owning: the caller keeps the store alive. Prefills the
    // fields from the vault entry for the authority when the store is
    // unlocked.
    void setMasterPasswordStore(win::MasterPasswordStore* store);

    [[nodiscard]] win::VfsCredentials credentials() const;
    [[nodiscard]] bool remember() const;

private:
    [[nodiscard]] win::MasterPasswordStore& vaultStore() const;
    void prefillFromVault();

    QString m_authority;
    QLineEdit* m_usernameEdit = nullptr;
    QLineEdit* m_passwordEdit = nullptr;
    QCheckBox* m_rememberCheck = nullptr;
    win::MasterPasswordStore* m_masterPasswordStore = nullptr;
};

// Returns the stored credential for `authority` when one exists; otherwise
// asks the user. std::nullopt means the user cancelled. Credential
// sources, in order: Windows Credential Manager, the in-process cache,
// the master vault (when unlocked, entry id = authority), then the
// interactive dialog. After an accepted dialog the credentials are
// cached, stored in the Credential Manager when "remember" was
// checked, and additionally saved to the vault when it is unlocked.
[[nodiscard]] std::optional<win::VfsCredentials> promptVfsCredentials(const QString& authority, QWidget* parent);

// Same, with an explicit vault store (nullptr = sharedMasterPasswordStore()).
[[nodiscard]] std::optional<win::VfsCredentials> promptVfsCredentials(const QString& authority, QWidget* parent,
                                                                      win::MasterPasswordStore* store);

} // namespace fc
