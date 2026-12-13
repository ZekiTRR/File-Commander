#include "fcui/VfsCredentialsDialog.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLineEdit>
#include <QUrl>
#include <QVBoxLayout>

namespace fc {

VfsCredentialsDialog::VfsCredentialsDialog(const QString& authority, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Log in to %1").arg(authority));
    setModal(true);

    m_usernameEdit = new QLineEdit(QUrl(authority).userName(), this);

    m_passwordEdit = new QLineEdit(this);
    m_passwordEdit->setEchoMode(QLineEdit::Password);
    m_usernameEdit->setAccessibleName(tr("Username"));
    m_passwordEdit->setAccessibleName(tr("Password"));
    m_passwordEdit->setAccessibleDescription(tr("Password for %1").arg(authority));

    m_rememberCheck = new QCheckBox(tr("Remember in Windows Credential Manager"), this);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* form = new QFormLayout();
    form->addRow(tr("Username:"), m_usernameEdit);
    form->addRow(tr("Password:"), m_passwordEdit);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(m_rememberCheck);
    layout->addWidget(buttons);
    resize(360, 150);
}

win::VfsCredentials VfsCredentialsDialog::credentials() const
{
    return {m_usernameEdit->text(), m_passwordEdit->text()};
}

bool VfsCredentialsDialog::remember() const
{
    return m_rememberCheck->isChecked();
}

std::optional<win::VfsCredentials> promptVfsCredentials(const QString& authority, QWidget* parent)
{
    if (std::optional<win::VfsCredentials> stored = win::readCredential(authority))
    {
        return stored;
    }
    if (std::optional<win::VfsCredentials> cached = win::cachedVfsCredentials(authority))
    {
        return cached;
    }

    VfsCredentialsDialog dialog(authority, parent);
    if (dialog.exec() != QDialog::Accepted)
    {
        return std::nullopt;
    }

    win::VfsCredentials credentials = dialog.credentials();
    win::cacheVfsCredentials(authority, credentials);
    if (dialog.remember())
    {
        win::storeCredential(authority, credentials);
    }
    return credentials;
}

} // namespace fc
