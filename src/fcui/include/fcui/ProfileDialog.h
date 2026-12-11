#pragma once

#include <QDialog>
#include <QString>

class QLabel;
class QListWidget;
class QPushButton;

namespace fc {

// Lets the user create, rename, delete and activate configuration profiles.
// Activating a profile only writes profile.txt; FileCommander must be
// restarted before the new profile's settings are loaded.
class ProfileDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit ProfileDialog(QWidget* parent = nullptr);

private:
    void refresh();
    void createProfile();
    void renameProfile();
    void deleteProfile();
    void activateProfile();
    [[nodiscard]] QString selectedProfile() const;
    void selectProfile(const QString& name);
    void updateButtons();

    QListWidget* m_profileList = nullptr;
    QLabel* m_portableLabel = nullptr;
    QPushButton* m_newButton = nullptr;
    QPushButton* m_renameButton = nullptr;
    QPushButton* m_deleteButton = nullptr;
    QPushButton* m_activateButton = nullptr;
};

} // namespace fc
