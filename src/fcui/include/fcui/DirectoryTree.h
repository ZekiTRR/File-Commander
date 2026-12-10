#pragma once

#include <QTreeView>

namespace fc {

class DirectoryTreeModel;

// Tree view that follows the panel's current directory and reports
// double-clicked/activated folders.
class DirectoryTree final : public QTreeView
{
    Q_OBJECT

public:
    explicit DirectoryTree(QWidget* parent = nullptr);

    void setCurrentPath(const QString& path);

signals:
    void pathActivated(const QString& path);

private:
    void syncToPendingPath();

    DirectoryTreeModel* m_model = nullptr;
    QString m_pendingPath;
    QString m_root;
};

} // namespace fc
