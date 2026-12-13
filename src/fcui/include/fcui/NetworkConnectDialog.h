#pragma once

#include "fcwin/VfsProvider.h"

#include <QDialog>
#include <QString>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QSpinBox;

namespace fc {

// "Connect to server" form for network VFS locations (FTP, FTPS, WebDAV, SFTP).
// Produces a provider URL plus the credentials entered for it; the caller
// decides on storage (session cache / Credential Manager).
class NetworkConnectDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit NetworkConnectDialog(QWidget* parent = nullptr);

    [[nodiscard]] QString scheme() const;
    // scheme://host[:port] without userinfo - the credential key.
    [[nodiscard]] QString authority() const;
    // Full VFS path to open, including the remote directory.
    [[nodiscard]] QString url() const;
    [[nodiscard]] win::VfsCredentials credentials() const;
    [[nodiscard]] bool remember() const;

private:
    [[nodiscard]] int defaultPort() const;
    void applyProtocolDefaults();

    QComboBox* m_protocolCombo = nullptr;
    QLineEdit* m_hostEdit = nullptr;
    QSpinBox* m_portSpin = nullptr;
    QLineEdit* m_usernameEdit = nullptr;
    QLineEdit* m_passwordEdit = nullptr;
    QLineEdit* m_pathEdit = nullptr;
    QCheckBox* m_rememberCheck = nullptr;
    bool m_portEdited = false;
};

} // namespace fc
