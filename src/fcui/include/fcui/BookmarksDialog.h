#pragma once

#include <QDialog>
#include <QStringList>

class QListWidget;
class QPushButton;

namespace fc {

// Manager for panel bookmarks (navigation/bookmarks): add the current folder,
// remove selected entries. The caller persists the result on acceptance.
class BookmarksDialog final : public QDialog
{
    Q_OBJECT

public:
    BookmarksDialog(QStringList bookmarks, QString currentPath, QWidget* parent = nullptr);

    [[nodiscard]] QStringList bookmarks() const;

private:
    void addCurrentPath();

    QListWidget* m_list = nullptr;
    QPushButton* m_removeButton = nullptr;
    QString m_currentPath;
};

} // namespace fc
