#include "fcui/NetworkConnectDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLineEdit>
#include <QMessageBox>
#include <QSpinBox>
#include <QVBoxLayout>

namespace fc {

NetworkConnectDialog::NetworkConnectDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Connect to Server"));
    setModal(true);

    m_protocolCombo = new QComboBox(this);
    m_protocolCombo->addItem(tr("FTP"), QStringLiteral("ftp"));
    m_protocolCombo->addItem(tr("FTP (TLS)"), QStringLiteral("ftps"));
    m_protocolCombo->addItem(tr("WebDAV"), QStringLiteral("webdav"));
    m_protocolCombo->addItem(tr("WebDAV (TLS)"), QStringLiteral("webdavs"));
    m_protocolCombo->addItem(tr("SFTP (SSH)"), QStringLiteral("sftp"));
    connect(m_protocolCombo, &QComboBox::currentIndexChanged, this, [this] { applyProtocolDefaults(); });

    m_hostEdit = new QLineEdit(this);
    m_hostEdit->setPlaceholderText(tr("server.example.com"));

    m_portSpin = new QSpinBox(this);
    m_portSpin->setRange(1, 65535);
    m_portSpin->setValue(defaultPort());
    connect(m_portSpin, &QSpinBox::valueChanged, this, [this] { m_portEdited = true; });

    m_usernameEdit = new QLineEdit(this);
    m_passwordEdit = new QLineEdit(this);
    m_passwordEdit->setEchoMode(QLineEdit::Password);

    m_pathEdit = new QLineEdit(QStringLiteral("/"), this);

    m_rememberCheck = new QCheckBox(
        tr("Save connection and remember password in Windows Credential Manager"), this);
    m_rememberCheck->setChecked(true);

    m_protocolCombo->setAccessibleName(tr("Protocol"));
    m_hostEdit->setAccessibleName(tr("Server"));
    m_hostEdit->setAccessibleDescription(tr("Server host name or IP address"));
    m_portSpin->setAccessibleName(tr("Port"));
    m_usernameEdit->setAccessibleName(tr("Username"));
    m_passwordEdit->setAccessibleName(tr("Password"));
    m_passwordEdit->setAccessibleDescription(tr("Password for the server connection"));
    m_pathEdit->setAccessibleName(tr("Remote path"));

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        if (m_hostEdit->text().trimmed().isEmpty())
        {
            QMessageBox::warning(this, tr("Connect to Server"), tr("Enter a server host name or address."));
            return;
        }
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* form = new QFormLayout();
    form->addRow(tr("Protocol:"), m_protocolCombo);
    form->addRow(tr("Server:"), m_hostEdit);
    form->addRow(tr("Port:"), m_portSpin);
    form->addRow(tr("Username:"), m_usernameEdit);
    form->addRow(tr("Password:"), m_passwordEdit);
    form->addRow(tr("Remote path:"), m_pathEdit);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(m_rememberCheck);
    layout->addWidget(buttons);
    resize(420, 280);
}

QString NetworkConnectDialog::scheme() const
{
    return m_protocolCombo->currentData().toString();
}

int NetworkConnectDialog::defaultPort() const
{
    const QString value = scheme();
    if (value == QStringLiteral("webdavs"))
    {
        return 443;
    }
    if (value == QStringLiteral("sftp"))
    {
        return 22;
    }
    if (value == QStringLiteral("ftps"))
    {
        return 990;
    }
    if (value == QStringLiteral("webdav"))
    {
        return 80;
    }
    return 21;
}

void NetworkConnectDialog::applyProtocolDefaults()
{
    if (!m_portEdited)
    {
        m_portSpin->setValue(defaultPort());
    }
}

QString NetworkConnectDialog::authority() const
{
    QString host = m_hostEdit->text().trimmed();
    // Accept a pasted "host/path" or full URL loosely: strip any scheme and
    // path parts the user pasted into the server field.
    const qsizetype schemeEnd = host.indexOf(QStringLiteral("://"));
    if (schemeEnd >= 0)
    {
        host = host.mid(schemeEnd + 3);
    }
    const qsizetype pathStart = host.indexOf(u'/');
    if (pathStart >= 0)
    {
        host = host.left(pathStart);
    }
    const bool needsPort = m_portSpin->value() != defaultPort();
    return QStringLiteral("%1://%2%3")
        .arg(scheme(), host, needsPort ? QStringLiteral(":%1").arg(m_portSpin->value()) : QString{});
}

QString NetworkConnectDialog::url() const
{
    QString path = m_pathEdit->text().trimmed();
    path.replace(u'\\', u'/');
    if (path.isEmpty())
    {
        path = QStringLiteral("/");
    }
    if (!path.startsWith(u'/'))
    {
        path = u'/' + path;
    }
    return authority() + path;
}

win::VfsCredentials NetworkConnectDialog::credentials() const
{
    return {m_usernameEdit->text(), m_passwordEdit->text()};
}

bool NetworkConnectDialog::remember() const
{
    return m_rememberCheck->isChecked();
}

} // namespace fc
