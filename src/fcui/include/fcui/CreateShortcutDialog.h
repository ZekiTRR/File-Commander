#pragma once

#include "fcwin/ShellShortcut.h"

#include <QDialog>
#include <QString>

class QLineEdit;

namespace fc {

// Modal dialog collecting the parameters for a new .lnk shortcut to one
// target. The dialog itself creates nothing; MainWindow calls
// win::createShortcut() with shortcutPath()/options() after acceptance.
class CreateShortcutDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit CreateShortcutDialog(const QString& targetPath, QWidget* parent = nullptr);

    [[nodiscard]] QString shortcutPath() const;
    [[nodiscard]] win::ShortcutOptions options() const;

private:
    QString m_targetPath;
    QLineEdit* m_nameEdit = nullptr;       // NOLINT: Qt-parented widget
    QLineEdit* m_workingEdit = nullptr;    // NOLINT: Qt-parented widget
    QLineEdit* m_argumentsEdit = nullptr;  // NOLINT: Qt-parented widget
    QLineEdit* m_descriptionEdit = nullptr; // NOLINT: Qt-parented widget
};

} // namespace fc
