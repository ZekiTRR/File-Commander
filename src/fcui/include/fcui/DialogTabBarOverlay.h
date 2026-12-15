#pragma once

#include <QList>
#include <QString>
#include <QWidget>

class QByteArray;
class QEvent;
class QMouseEvent;
class QPaintEvent;
class QPoint;
class QShowEvent;
class QWheelEvent;

namespace fc {

struct DialogTabEntry {
    QString title;
    QString path;
    bool active = false;
};

// Compact bottom tab bar shown over a dialog window. It is a native popup
// tool window (WS_POPUP, WS_EX_TOOLWINDOW, WS_EX_NOACTIVATE) that never
// takes activation/focus from the dialog: clicks emit tabActivated(path)
// and overflowing tabs scroll horizontally with the mouse wheel.
class DialogTabBarOverlay final : public QWidget {
    Q_OBJECT
public:
    explicit DialogTabBarOverlay(QWidget* parent = nullptr);

    void setTabs(const QList<DialogTabEntry>& tabs);
    [[nodiscard]] QList<DialogTabEntry> tabs() const;
    void applyNativeWindowStyles();

signals:
    void tabActivated(const QString& path);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;

private:
    [[nodiscard]] QString displayTitle(const DialogTabEntry& entry) const;
    [[nodiscard]] int tabWidthFor(const DialogTabEntry& entry) const;
    [[nodiscard]] int totalTabsWidth() const;
    [[nodiscard]] int maxScrollOffset() const;
    void clampScrollOffset();
    [[nodiscard]] int tabIndexAt(const QPoint& position) const;
    void updateHover(const QPoint& position, bool showTooltip);

    QList<DialogTabEntry> m_tabs;
    int m_hoverIndex = -1;
    int m_pressedIndex = -1;
    int m_scrollOffset = 0;
};

} // namespace fc
