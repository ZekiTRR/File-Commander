#pragma once

#include <QMainWindow>
#include <QPointer>

class QSplitter;

namespace fc {

class IconService;
class OperationQueue;
class PanelTabs;
class PanelWidget;

class MainWindow final : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);

    void openPath(const QString& path);

protected:
    void closeEvent(QCloseEvent* event) override;
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;

private:
    void createActions();
    void createOperationsDock();
    void connectPanel(PanelWidget* panel);
    void setActivePanel(PanelWidget* panel);
    [[nodiscard]] PanelTabs* tabsForPanel(PanelWidget* panel) const;
    [[nodiscard]] PanelWidget* otherPanel() const;
    void switchPanel(PanelWidget* from);
    void updateWindowTitle();
    void openSettings();
    void applySettings();
    void restoreSession();
    void toggleSplitOrientation();

    void copySelected();
    void moveSelected();
    void viewSelected();
    void deleteSelected(bool permanent);
    void createFolder();
    void createFile();
    void openWithSelected();
    void showProperties();
    void renameSelected();
    void selectByMask();
    void invertSelection();
    void handleDrop(const QStringList& sources, const QString& targetDirectory, bool move);
    void openFindDialog();
    void openMultiRename();
    void openHashDialog();

    IconService* m_icons = nullptr;
    OperationQueue* m_queue = nullptr;
    QSplitter* m_splitter = nullptr;
    PanelTabs* m_leftTabs = nullptr;
    PanelTabs* m_rightTabs = nullptr;
    PanelTabs* m_activeTabs = nullptr;
    QPointer<PanelWidget> m_activePanel;
};

} // namespace fc
