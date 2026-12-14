#include "fcui/VfsCredentialsDialog.h"

#include "fccore/PathUtils.h"
#include "fcwin/MasterPasswordStore.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMessageBox>
#include <QUrl>
#include <QVBoxLayout>

namespace fc {
namespace {

// The vault entry for one authority is keyed by the authority string
// itself ("ftp://host") and holds a compact JSON object
// {"username": ..., "password": ...}. A stored value that is not such
// an object is read as a plain password (username taken from the
// authority URL), which also tolerates entries written in plain form.
[[nodiscard]] QString serializeVaultCredentials(const win::VfsCredentials& credentials)
{
    QJsonObject object;
    object.insert(QStringLiteral("username"), credentials.username);
    object.insert(QStringLiteral("password"), credentials.password);
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

[[nodiscard]] win::VfsCredentials deserializeVaultCredentials(const QString& stored, const QString& authority)
{
    win::VfsCredentials credentials;
    const QJsonDocument document = QJsonDocument::fromJson(stored.toUtf8());
    const QJsonObject object = document.isObject() ? document.object() : QJsonObject();
    if (object.contains(QStringLiteral("password")) || object.contains(QStringLiteral("username")))
    {
        credentials.username = object.value(QStringLiteral("username")).toString();
        credentials.password = object.value(QStringLiteral("password")).toString();
    }
    else
    {
        credentials.password = stored;
    }
    if (credentials.username.isEmpty())
    {
        credentials.username = QUrl(authority).userName();
    }
    return credentials;
}

} // namespace

win::MasterPasswordStore& sharedMasterPasswordStore()
{
    static win::MasterPasswordStore store;
    return store;
}

VfsCredentialsDialog::VfsCredentialsDialog(const QString& authority, QWidget* parent)
    : QDialog(parent)
    , m_authority(authority)
{
    setWindowTitle(tr("Log in to %1").arg(fc::redactUrlPassword(authority)));
    setModal(true);

    m_usernameEdit = new QLineEdit(QUrl(authority).userName(), this);

    m_passwordEdit = new QLineEdit(this);
    m_passwordEdit->setEchoMode(QLineEdit::Password);
    m_usernameEdit->setAccessibleName(tr("Username"));
    m_passwordEdit->setAccessibleName(tr("Password"));
    m_passwordEdit->setAccessibleDescription(tr("Password for %1").arg(fc::redactUrlPassword(authority)));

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

    prefillFromVault();
}

win::MasterPasswordStore& VfsCredentialsDialog::vaultStore() const
{
    return m_masterPasswordStore != nullptr ? *m_masterPasswordStore : sharedMasterPasswordStore();
}

void VfsCredentialsDialog::setMasterPasswordStore(win::MasterPasswordStore* store)
{
    m_masterPasswordStore = store;
    prefillFromVault();
}

void VfsCredentialsDialog::prefillFromVault()
{
    win::MasterPasswordStore& store = vaultStore();
    if (!store.isUnlocked())
    {
        return;
    }
    const auto stored = store.getEntry(m_authority);
    if (!stored)
    {
        return;
    }
    const win::VfsCredentials credentials = deserializeVaultCredentials(*stored, m_authority);
    if (!credentials.username.isEmpty())
    {
        m_usernameEdit->setText(credentials.username);
    }
    m_passwordEdit->setText(credentials.password);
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
    return promptVfsCredentials(authority, parent, nullptr);
}

std::optional<win::VfsCredentials> promptVfsCredentials(const QString& authority, QWidget* parent,
                                                        win::MasterPasswordStore* store)
{
    if (std::optional<win::VfsCredentials> stored = win::readCredential(authority))
    {
        return stored;
    }
    if (std::optional<win::VfsCredentials> cached = win::cachedVfsCredentials(authority))
    {
        return cached;
    }

    win::MasterPasswordStore& vault = store != nullptr ? *store : sharedMasterPasswordStore();
    if (vault.isUnlocked())
    {
        if (const auto entry = vault.getEntry(authority))
        {
            win::VfsCredentials credentials = deserializeVaultCredentials(*entry, authority);
            win::cacheVfsCredentials(authority, credentials);
            return credentials;
        }
    }

    VfsCredentialsDialog dialog(authority, parent);
    dialog.setMasterPasswordStore(store);
    if (dialog.exec() != QDialog::Accepted)
    {
        return std::nullopt;
    }

    win::VfsCredentials credentials = dialog.credentials();
    win::cacheVfsCredentials(authority, credentials);
    if (dialog.remember())
    {
        win::storeCredential(authority, credentials);
        // In addition to the mechanisms above: keep the portable vault in
        // sync whenever it is unlocked, so the login survives on machines /
        // profiles where the Windows Credential Manager entry is absent.
        // A vault failure does not fail the login itself.
        if (vault.isUnlocked())
        {
            if (const auto saved = vault.setEntry(authority, serializeVaultCredentials(credentials)); !saved)
            {
                QMessageBox::warning(parent, dialog.tr("Log in to %1").arg(authority),
                                     dialog.tr("Credentials were accepted but could not be saved to the master vault:\n%1")
                                         .arg(saved.error()));
            }
        }
    }
    return credentials;
}

} // namespace fc
