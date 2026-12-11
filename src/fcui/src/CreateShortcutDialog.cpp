#include "fcui/CreateShortcutDialog.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QLineEdit>
#include <QVBoxLayout>

namespace fc {

CreateShortcutDialog::CreateShortcutDialog(const QString& targetPath, QWidget* parent)
    : QDialog(parent)
    , m_targetPath(targetPath)
{
    setWindowTitle(tr("Create Shortcut"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    const QFileInfo info(targetPath);
    QString baseName = info.completeBaseName();
    if (baseName.isEmpty())
    {
        baseName = info.fileName();
    }

    m_nameEdit = new QLineEdit(QStringLiteral("%1 - Shortcut.lnk").arg(baseName), this);
    m_workingEdit = new QLineEdit(QDir::toNativeSeparators(info.absolutePath()), this);
    m_argumentsEdit = new QLineEdit(this);
    m_descriptionEdit = new QLineEdit(tr("Shortcut to %1").arg(info.fileName()), this);

    auto* targetEdit = new QLineEdit(QDir::toNativeSeparators(targetPath), this);
    targetEdit->setEnabled(false);

    auto* form = new QFormLayout();
    form->addRow(tr("Shortcut name:"), m_nameEdit);
    form->addRow(tr("Target:"), targetEdit);
    form->addRow(tr("Working directory:"), m_workingEdit);
    form->addRow(tr("Arguments:"), m_argumentsEdit);
    form->addRow(tr("Description:"), m_descriptionEdit);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_nameEdit, &QLineEdit::returnPressed, this, &QDialog::accept);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(buttons);
    resize(480, 220);
}

QString CreateShortcutDialog::shortcutPath() const
{
    QString name = m_nameEdit->text().trimmed();
    if (name.isEmpty())
    {
        name = QStringLiteral("Shortcut.lnk");
    }
    if (!name.endsWith(QStringLiteral(".lnk"), Qt::CaseInsensitive))
    {
        name += QStringLiteral(".lnk");
    }
    return QDir(QFileInfo(m_targetPath).absolutePath()).filePath(name);
}

win::ShortcutOptions CreateShortcutDialog::options() const
{
    win::ShortcutOptions result;
    result.workingDirectory = QDir::fromNativeSeparators(m_workingEdit->text().trimmed());
    result.arguments = m_argumentsEdit->text().trimmed();
    result.description = m_descriptionEdit->text().trimmed();
    return result;
}

} // namespace fc
