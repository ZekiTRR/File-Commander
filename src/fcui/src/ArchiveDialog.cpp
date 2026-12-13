#include "fcui/ArchiveDialog.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

namespace fc {

ArchiveDialog::ArchiveDialog(const QString& suggestedPath, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Create Archive"));
    setModal(true);

    m_formatCombo = new QComboBox(this);
    m_formatCombo->addItem(tr("ZIP archive (.zip)"), static_cast<int>(CreateArchiveOptions::Format::Zip));
    m_formatCombo->addItem(tr("TAR archive (.tar)"), static_cast<int>(CreateArchiveOptions::Format::Tar));
    m_formatCombo->addItem(tr("TAR.GZ archive (.tar.gz)"), static_cast<int>(CreateArchiveOptions::Format::TarGz));
    m_formatCombo->addItem(tr("7Z archive (.7z, stored)"), static_cast<int>(CreateArchiveOptions::Format::SevenZip));
    connect(m_formatCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        const auto format = static_cast<CreateArchiveOptions::Format>(m_formatCombo->currentData().toInt());
        // Only ZIP supports password protection (the 7z writer would ignore it).
        const bool passwordFormat = format == CreateArchiveOptions::Format::Zip;
        if (m_passwordEdit != nullptr)
        {
            m_passwordEdit->setEnabled(passwordFormat);
        }
        if (m_passwordConfirmEdit != nullptr)
        {
            m_passwordConfirmEdit->setEnabled(passwordFormat && !m_passwordEdit->text().isEmpty());
        }
        // Keep the file extension in sync with the chosen format, so a
        // 7z payload is never saved under a ".zip" name (which the
        // suffix-based opener would then misread).
        if (m_pathEdit != nullptr)
        {
            QString suffix;
            switch (format)
            {
            case CreateArchiveOptions::Format::Zip:
                suffix = QStringLiteral(".zip");
                break;
            case CreateArchiveOptions::Format::Tar:
                suffix = QStringLiteral(".tar");
                break;
            case CreateArchiveOptions::Format::TarGz:
                suffix = QStringLiteral(".tar.gz");
                break;
            case CreateArchiveOptions::Format::SevenZip:
                suffix = QStringLiteral(".7z");
                break;
            }
            QString current = m_pathEdit->text().trimmed();
            const QString lower = current.toLower();
            for (const QString& known : {QStringLiteral(".tar.gz"), QStringLiteral(".tgz"),
                                         QStringLiteral(".zip"), QStringLiteral(".tar"),
                                         QStringLiteral(".7z")})
            {
                if (lower.endsWith(known))
                {
                    current = current.left(current.size() - known.size());
                    break;
                }
            }
            if (!current.isEmpty())
            {
                m_pathEdit->setText(current + suffix);
            }
        }
    });

    m_levelCombo = new QComboBox(this);
    m_levelCombo->addItem(tr("Default compression"), -1);
    m_levelCombo->addItem(tr("Store (no compression)"), 0);
    m_levelCombo->addItem(tr("Fast (1)"), 1);
    m_levelCombo->addItem(tr("Fast (3)"), 3);
    m_levelCombo->addItem(tr("Normal (6)"), 6);
    m_levelCombo->addItem(tr("Maximum (9)"), 9);

    m_pathEdit = new QLineEdit(suggestedPath, this);
    auto* browseButton = new QPushButton(tr("Browse..."), this);
    connect(browseButton, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(this, tr("Archive file"), m_pathEdit->text(),
                                                          tr("Archives (*.zip *.tar *.tar.gz *.7z)"));
        if (!path.isEmpty())
        {
            m_pathEdit->setText(path);
        }
    });
    auto* pathRow = new QHBoxLayout();
    pathRow->addWidget(m_pathEdit, 1);
    pathRow->addWidget(browseButton);

    m_passwordEdit = new QLineEdit(this);
    m_passwordEdit->setEchoMode(QLineEdit::Password);
    m_passwordConfirmEdit = new QLineEdit(this);
    m_passwordConfirmEdit->setEchoMode(QLineEdit::Password);
    m_passwordConfirmEdit->setEnabled(false);
    connect(m_passwordEdit, &QLineEdit::textChanged, this, [this](const QString& text) {
        m_passwordConfirmEdit->setEnabled(
            !text.isEmpty() && m_formatCombo->currentData().toInt()
                                   == static_cast<int>(CreateArchiveOptions::Format::Zip));
    });

    m_formatCombo->setAccessibleName(tr("Archive format"));
    m_levelCombo->setAccessibleName(tr("Compression level"));
    m_pathEdit->setAccessibleName(tr("Archive file"));
    m_passwordEdit->setAccessibleName(tr("Password"));
    m_passwordEdit->setAccessibleDescription(tr("Optional password; supported for ZIP archives only"));
    m_passwordConfirmEdit->setAccessibleName(tr("Confirm password"));

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        if (m_pathEdit->text().trimmed().isEmpty())
        {
            QMessageBox::warning(this, tr("Create Archive"), tr("Select an output file."));
            return;
        }
        if (!m_passwordEdit->text().isEmpty() && m_passwordEdit->text() != m_passwordConfirmEdit->text())
        {
            QMessageBox::warning(this, tr("Create Archive"), tr("Passwords do not match."));
            return;
        }
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* form = new QFormLayout();
    form->addRow(tr("Format:"), m_formatCombo);
    form->addRow(tr("Compression:"), m_levelCombo);
    form->addRow(tr("Archive file:"), pathRow);
    form->addRow(tr("Password (optional):"), m_passwordEdit);
    form->addRow(tr("Confirm password:"), m_passwordConfirmEdit);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(new QLabel(tr("ZIP archives can be password-protected (AES-256)."), this));
    layout->addWidget(buttons);
    resize(520, 260);
}

QString ArchiveDialog::archivePath() const
{
    return m_pathEdit->text().trimmed();
}

CreateArchiveOptions ArchiveDialog::options() const
{
    CreateArchiveOptions options;
    options.format = static_cast<CreateArchiveOptions::Format>(m_formatCombo->currentData().toInt());
    options.compressionLevel = m_levelCombo->currentData().toInt();
    options.password = m_passwordEdit->text();
    options.recursive = true;
    return options;
}

std::optional<QString> promptArchivePassword(const QString& archivePath, QWidget* parent)
{
    bool ok = false;
    const QString password = QInputDialog::getText(parent, QCoreApplication::translate("ArchiveDialog", "Password"),
                                                   QCoreApplication::translate("ArchiveDialog", "Password for %1:")
                                                       .arg(QFileInfo(archivePath).fileName()),
                                                   QLineEdit::Password, {}, &ok);
    if (!ok)
    {
        return std::nullopt;
    }
    return password;
}

} // namespace fc
