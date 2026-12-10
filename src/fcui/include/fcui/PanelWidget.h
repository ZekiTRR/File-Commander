#pragma once

#include <QString>
#include <QStringList>
#include <QWidget>

class QFileSystemWatcher;
class QLabel;
class QLineEdit;
class QModelIndex;
class QObject;
class QTableView;
class QTimer;
class QToolButton;

namespace fc {

class FileTableModel;
class IconService;

// One file panel: navigation toolbar, quick filter, table view and status.
class PanelWidget final : public QWidget
{
    Q_OBJECT

public:
    explicit PanelWidget(IconService* icons, QWidget* parent = nullptr);

    [[nodiscard]] QString currentPath() const;
    [[nodiscard]] FileTableModel* model() const noexcept;
    [[nodiscard]] QStringList selectedPaths() const;
    void focusView();

public slots:
    void navigateTo(const QString& path);
    void goBack();
    void goForward();
    void goUp();
    void refresh();
    void focusAddressBar();

signals:
    void pathChanged(const QString& path, int itemCount);
    void switchPanelRequested();

private:
    void navigate(const QString& path, bool recordHistory);
    void loadDirectory(const QString& path);
    void activateIndex(const QModelIndex& index);
    void recordHistoryEntry(const QString& path);
    void updateNavigationButtons();
    void showQuickFilter();
    void hideQuickFilter();

    QLineEdit* m_pathEdit = nullptr;
    QLineEdit* m_filterEdit = nullptr;
    QTableView* m_view = nullptr;
    FileTableModel* m_model = nullptr;
    QLabel* m_statusLabel = nullptr;
    QToolButton* m_backButton = nullptr;
    QToolButton* m_forwardButton = nullptr;
    QToolButton* m_upButton = nullptr;
    QObject* m_watcher = nullptr;
    QFileSystemWatcher* m_directoryWatcher = nullptr;
    QTimer* m_reloadTimer = nullptr;
    QStringList m_history;
    qsizetype m_historyPos = -1;
    QString m_currentPath;
    QString m_watchedPath;
    quint64 m_loadGeneration = 0;
};

} // namespace fc
