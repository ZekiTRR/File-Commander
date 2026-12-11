#include "fcui/ProfileDialog.h"

#include "fccore/Settings.h"

#include <QAbstractItemView>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>

namespace fc {
namespace {

constexpr int profileNameRole = Qt::UserRole;

bool isDefaultProfile(const QString& name)
{
    return name.compare(QStringLiteral("Default"), Qt::CaseInsensitive) == 0;
}

} // namespace

ProfileDialog::ProfileDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Configuration Profiles"));
    resize(420, 320);

    m_profileList = new QListWidget(this);
    m_profileList->setSelectionMode(QAbstractItemView::SingleSelection);

    m_portableLabel = new QLabel(tr("Portable mode: configuration profiles are disabled."), this);
    m_portableLabel->setWordWrap(true);
    m_portableLabel->setVisible(Settings::isPortableMode());

    m_newButton = new QPushButton(tr("New..."), this);
    m_renameButton = new QPushButton(tr("Rename..."), this);
    m_deleteButton = new QPushButton(tr("Delete..."), this);
    m_activateButton = new QPushButton(tr("Activate"), this);
    auto* closeButton = new QPushButton(tr("Close"), this);

    auto* buttonLayout = new QHBoxLayout;
    buttonLayout->addWidget(m_newButton);
    buttonLayout->addWidget(m_renameButton);
    buttonLayout->addWidget(m_deleteButton);
    buttonLayout->addWidget(m_activateButton);
    buttonLayout->addStretch();
    buttonLayout->addWidget(closeButton);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_portableLabel);
    layout->addWidget(m_profileList);
    layout->addLayout(buttonLayout);

    connect(m_profileList, &QListWidget::currentRowChanged, this, [this](int) { updateButtons(); });
    connect(m_profileList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        activateProfile();
    });
    connect(m_newButton, &QPushButton::clicked, this, &ProfileDialog::createProfile);
    connect(m_renameButton, &QPushButton::clicked, this, &ProfileDialog::renameProfile);
    connect(m_deleteButton, &QPushButton::clicked, this, &ProfileDialog::deleteProfile);
    connect(m_activateButton, &QPushButton::clicked, this, &ProfileDialog::activateProfile);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);

    refresh();
}

void ProfileDialog::refresh()
{
    const QString previous = selectedProfile();
    const QString active = Settings::instance().activeProfile();
    m_profileList->clear();
    const QStringList profiles = Settings::instance().availableProfiles();
    for (const QString& name : profiles)
    {
        const bool isActive = name.compare(active, Qt::CaseInsensitive) == 0;
        auto* item = new QListWidgetItem(isActive ? tr("%1 (active)").arg(name) : name, m_profileList);
        item->setData(profileNameRole, name);
        if (isActive)
        {
            QFont font = item->font();
            font.setBold(true);
            item->setFont(font);
        }
    }
    if (!previous.isEmpty())
    {
        selectProfile(previous);
    }
    if (m_profileList->currentRow() < 0 && m_profileList->count() > 0)
    {
        m_profileList->setCurrentRow(0);
    }
    updateButtons();
}

void ProfileDialog::createProfile()
{
    bool accepted = false;
    const QString entered = QInputDialog::getText(
                                this,
                                tr("New Profile"),
                                tr("Profile name:"),
                                QLineEdit::Normal,
                                QString(),
                                &accepted)
                                .trimmed();
    if (!accepted || entered.isEmpty())
    {
        return;
    }

    const QString name = Settings::sanitizeProfileName(entered);
    if (isDefaultProfile(name))
    {
        QMessageBox::warning(this, tr("New Profile"), tr("The name \"Default\" is reserved."));
        return;
    }
    const QString path = Settings::profileSettingsPath(name);
    if (QFileInfo::exists(path))
    {
        QMessageBox::warning(
            this, tr("New Profile"), tr("A profile named \"%1\" already exists.").arg(name));
        return;
    }

    QDir().mkpath(QFileInfo(path).absolutePath());
    {
        // QSettings creates the INI file lazily, so force a flush and fall back
        // to an explicitly created empty file if nothing was written.
        QSettings settings(path, QSettings::IniFormat);
        settings.sync();
    }
    if (!QFileInfo::exists(path))
    {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly))
        {
            QMessageBox::critical(
                this, tr("New Profile"), tr("Could not create the profile file:\n%1").arg(path));
            return;
        }
        file.close();
    }

    refresh();
    selectProfile(name);
}

void ProfileDialog::renameProfile()
{
    const QString oldName = selectedProfile();
    if (oldName.isEmpty())
    {
        return;
    }
    if (isDefaultProfile(oldName))
    {
        QMessageBox::warning(
            this, tr("Rename Profile"), tr("The \"Default\" profile cannot be renamed."));
        return;
    }

    bool accepted = false;
    const QString entered = QInputDialog::getText(
                                this,
                                tr("Rename Profile"),
                                tr("New profile name:"),
                                QLineEdit::Normal,
                                oldName,
                                &accepted)
                                .trimmed();
    if (!accepted || entered.isEmpty())
    {
        return;
    }

    const QString newName = Settings::sanitizeProfileName(entered);
    if (newName.compare(oldName, Qt::CaseInsensitive) == 0)
    {
        return;
    }
    if (isDefaultProfile(newName))
    {
        QMessageBox::warning(
            this, tr("Rename Profile"), tr("The name \"Default\" is reserved."));
        return;
    }

    const QString oldPath = Settings::profileSettingsPath(oldName);
    const QString newPath = Settings::profileSettingsPath(newName);
    if (!QFileInfo::exists(oldPath))
    {
        QMessageBox::warning(
            this, tr("Rename Profile"), tr("The profile file does not exist:\n%1").arg(oldPath));
        refresh();
        return;
    }
    if (QFileInfo::exists(newPath))
    {
        QMessageBox::warning(
            this, tr("Rename Profile"), tr("A profile named \"%1\" already exists.").arg(newName));
        return;
    }

    QDir().mkpath(QFileInfo(newPath).absolutePath());
    if (!QFile::rename(oldPath, newPath))
    {
        QMessageBox::critical(
            this, tr("Rename Profile"), tr("Could not rename the profile file."));
        return;
    }

    const bool wasActive =
        oldName.compare(Settings::instance().activeProfile(), Qt::CaseInsensitive) == 0;
    if (wasActive)
    {
        Settings::instance().setActiveProfile(newName);
    }
    refresh();
    selectProfile(newName);
    if (wasActive)
    {
        QMessageBox::information(
            this,
            tr("Rename Profile"),
            tr("Restart FileCommander to apply the renamed active profile."));
    }
}

void ProfileDialog::deleteProfile()
{
    const QString name = selectedProfile();
    if (name.isEmpty())
    {
        return;
    }
    if (isDefaultProfile(name))
    {
        QMessageBox::warning(
            this, tr("Delete Profile"), tr("The \"Default\" profile cannot be deleted."));
        return;
    }
    if (name.compare(Settings::instance().activeProfile(), Qt::CaseInsensitive) == 0)
    {
        QMessageBox::warning(
            this, tr("Delete Profile"), tr("The active profile cannot be deleted."));
        return;
    }

    const QMessageBox::StandardButton answer = QMessageBox::question(
        this,
        tr("Delete Profile"),
        tr("Delete the profile \"%1\"?\nThis removes its settings file permanently.").arg(name),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (answer != QMessageBox::Yes)
    {
        return;
    }

    const QString path = Settings::profileSettingsPath(name);
    if (!QFile::remove(path))
    {
        QMessageBox::critical(
            this, tr("Delete Profile"), tr("Could not delete the profile file:\n%1").arg(path));
    }
    refresh();
}

void ProfileDialog::activateProfile()
{
    const QString name = selectedProfile();
    if (name.isEmpty())
    {
        return;
    }
    if (name.compare(Settings::instance().activeProfile(), Qt::CaseInsensitive) == 0)
    {
        QMessageBox::information(
            this, tr("Activate Profile"), tr("This profile is already active."));
        return;
    }

    Settings::instance().setActiveProfile(name);
    QMessageBox::information(
        this, tr("Activate Profile"), tr("Restart FileCommander to apply the profile."));
    refresh();
}

QString ProfileDialog::selectedProfile() const
{
    const QListWidgetItem* item = m_profileList->currentItem();
    return item != nullptr ? item->data(profileNameRole).toString() : QString();
}

void ProfileDialog::selectProfile(const QString& name)
{
    for (int row = 0; row < m_profileList->count(); ++row)
    {
        const QListWidgetItem* item = m_profileList->item(row);
        if (item != nullptr
            && item->data(profileNameRole).toString().compare(name, Qt::CaseInsensitive) == 0)
        {
            m_profileList->setCurrentRow(row);
            return;
        }
    }
}

void ProfileDialog::updateButtons()
{
    const bool portable = Settings::isPortableMode();
    const QString selected = selectedProfile();
    const bool hasSelection = !selected.isEmpty();
    const bool isDefault = hasSelection && isDefaultProfile(selected);
    const bool isActive =
        hasSelection
        && selected.compare(Settings::instance().activeProfile(), Qt::CaseInsensitive) == 0;

    m_newButton->setEnabled(!portable);
    m_renameButton->setEnabled(!portable && hasSelection && !isDefault);
    m_deleteButton->setEnabled(!portable && hasSelection && !isDefault && !isActive);
    m_activateButton->setEnabled(!portable && hasSelection && !isActive);
}

} // namespace fc
