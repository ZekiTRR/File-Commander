#pragma once

#include <QMainWindow>

class QSplitter;

namespace fc {

class IconService;
class PanelWidget;

class MainWindow final : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);

    void openPath(const QString& path);

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void createActions();
    void setActivePanel(PanelWidget* panel);
    [[nodiscard]] PanelWidget* panelForWidget(QWidget* widget) const;
    [[nodiscard]] PanelWidget* otherPanel(PanelWidget* panel) const;
    void updateWindowTitle();

    IconService* m_icons = nullptr;
    QSplitter* m_splitter = nullptr;
    PanelWidget* m_leftPanel = nullptr;
    PanelWidget* m_rightPanel = nullptr;
    PanelWidget* m_activePanel = nullptr;
};

} // namespace fc
