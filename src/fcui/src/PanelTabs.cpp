#include "fcui/PanelTabs.h"

#include "AppearanceRuntime.h"
#include "fccore/Settings.h"
#include "fcui/PanelWidget.h"
#include "fcui/UiStyle.h"
#include "fcui/VirtualFolders.h"

#include <QApplication>
#include <QDir>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QEvent>
#include <QMimeData>
#include <QColor>
#include <QColorDialog>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QContextMenuEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QPen>
#include <QPixmap>
#include <QResizeEvent>
#include <QScopeGuard>
#include <QStyle>
#include <QStyleOptionTab>
#include <QSet>
#include <QShowEvent>
#include <QShortcut>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QMetaType>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <utility>

namespace fc {
namespace {

const char tabMimeType[] = "application/x-filecommander-tab";

// Live tabs widgets, so a drop can validate the source pointer carried in the
// drag payload (same process, pointer never crosses a process boundary).
QSet<PanelTabs*>& livePanels()
{
    static QSet<PanelTabs*> panels;
    return panels;
}

// Compares two tab locations the same way MainWindow::sameLocation does:
// local paths are cleaned and case-folded (Windows); scheme paths are
// compared with trailing slashes trimmed and case-insensitively, without
// running QDir::cleanPath over the scheme.
bool sameTabLocation(const QString& left, const QString& right)
{
    QString a = left.trimmed();
    QString b = right.trimmed();
    if (a.isEmpty() || b.isEmpty())
    {
        return false;
    }
    const auto isSchemePath = [](const QString& path) {
        return path.contains(QStringLiteral("://"));
    };
    if (isSchemePath(a) || isSchemePath(b))
    {
        while (a.size() > 1 && a.endsWith(u'/'))
        {
            a.chop(1);
        }
        while (b.size() > 1 && b.endsWith(u'/'))
        {
            b.chop(1);
        }
        return a.compare(b, Qt::CaseInsensitive) == 0;
    }
    a = QDir::cleanPath(QDir::fromNativeSeparators(a));
    b = QDir::cleanPath(QDir::fromNativeSeparators(b));
    return a.compare(b, Qt::CaseInsensitive) == 0;
}

bool panelProp(const PanelWidget* panel, const char* name)
{
    return panel != nullptr && panel->property(name).toBool();
}

QList<TabGroupDef> loadTabGroups()
{
    QList<TabGroupDef> groups;
    const QJsonDocument document = QJsonDocument::fromJson(
        Settings::instance().value(QStringLiteral("tabs/groupsV1")).toString().toUtf8());
    if (document.isArray())
    {
        for (const QJsonValue& value : document.array())
        {
            const QJsonObject object = value.toObject();
            const QString name = object.value(QStringLiteral("name")).toString();
            if (!name.isEmpty())
            {
                groups.append({name, QColor(object.value(QStringLiteral("color")).toString())});
            }
        }
    }
    return groups;
}

void saveTabGroups(const QList<TabGroupDef>& groups)
{
    QJsonArray array;
    for (const TabGroupDef& group : groups)
    {
        array.append(QJsonObject{{QStringLiteral("name"), group.name},
                                 {QStringLiteral("color"), group.color.name()}});
    }
    Settings::instance().setValue(QStringLiteral("tabs/groupsV1"),
                                  QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

QColor colorOfGroup(const QString& name)
{
    for (const TabGroupDef& group : loadTabGroups())
    {
        if (group.name.compare(name, Qt::CaseInsensitive) == 0)
        {
            return group.color;
        }
    }
    return {};
}

// Stable per-tab decoration store: color/prefix are mirrored in Settings
// under "tabs/byId/<id>/<field>" the moment they change, keyed by the
// tab's stable id (fcTabId) rather than by pane/tab index. Ids are QUuids
// without braces; anything else is stripped to [A-Za-z0-9_-] so a hostile
// or legacy id can never escape the byId group. An empty result means
// "no stable key": nothing is read or written.
QString sanitizeTabId(const QString& id)
{
    QString sanitized;
    sanitized.reserve(id.size());
    for (const QChar ch : id)
    {
        if (ch.isLetterOrNumber() || ch == u'-' || ch == u'_')
        {
            sanitized.append(ch);
        }
    }
    return sanitized;
}

QString tabDecorationKey(const QString& id, const char* field)
{
    const QString clean = sanitizeTabId(id);
    return clean.isEmpty() ? QString() : QStringLiteral("tabs/byId/%1/%2").arg(clean, QLatin1String(field));
}

QString storedTabDecoration(const QString& id, const char* field)
{
    const QString key = tabDecorationKey(id, field);
    return key.isEmpty() ? QString() : Settings::instance().value(key).toString();
}

void storeTabDecoration(const QString& id, const char* field, const QString& value)
{
    const QString key = tabDecorationKey(id, field);
    if (key.isEmpty())
    {
        return;
    }
    if (value.isEmpty())
    {
        Settings::instance().remove(key);
    }
    else
    {
        Settings::instance().setValue(key, value);
    }
}

QColor mixColorOf(const QColor& a, const QColor& b, int percentA)
{
    const int pa = std::clamp(percentA, 0, 100);
    const int pb = 100 - pa;
    return QColor((a.red() * pa + b.red() * pb) / 100, (a.green() * pa + b.green() * pb) / 100,
                  (a.blue() * pa + b.blue() * pb) / 100);
}

QColor withAlphaOf(const QColor& color, int alpha)
{
    QColor result = color;
    result.setAlpha(std::clamp(alpha, 0, 255));
    return result;
}

struct TabAppearance
{
    QColor barBg;
    QColor activeBg;
    QColor inactiveBg;
    QColor hoverBg;
    QColor activeText;
    QColor inactiveText;
    QColor line;
    QColor lineSoft;
    QColor accent;
    QColor accentNeutral;
    QColor raised;
    QColor text2;
    QColor text3;
    QColor folder;
    bool paneActive = true;
    bool square = false;
};

class TabHost final : public QTabWidget
{
public:
    explicit TabHost(QWidget* parent = nullptr)
        : QTabWidget(parent)
    {
    }
    using QTabWidget::setTabBar; // protected in QTabWidget
};

// Fully custom-painted tab strip: rounded or square tabs, accent line on
// the active tab, group color dot + prefix chip, pin/lock glyphs and the
// close glyph. QTabBar still owns layout, scrolling, drag & drop and the
// context menu; painting and close hit-testing are ours.
class PanelTabBar final : public QTabBar
{
public:
    PanelTabBar(PanelTabs* owner, QWidget* parent)
        : QTabBar(parent)
        , m_owner(owner)
    {
        setAcceptDrops(true);
        setMouseTracking(true);
        setExpanding(false);
    }

    void setAppearance(const TabAppearance& appearance)
    {
        m_appearance = appearance;
        update();
    }

    // Qt lays out the scroll buttons through the style; we keep the
    // reserved area but place the pair ourselves, bottom aligned with the
    // tabs, and paint the classic bevel in paintEvent (the buttons
    // themselves are transparent click targets).
    void alignScrollButtons()
    {
        if (m_aligning)
        {
            return;
        }
        m_aligning = true;
        QToolButton* leftButton = nullptr;
        QToolButton* rightButton = nullptr;
        const QList<QToolButton*> buttons = findChildren<QToolButton*>(QString(), Qt::FindDirectChildrenOnly);
        for (QToolButton* button : buttons)
        {
            if (!button->accessibleName().startsWith(QStringLiteral("Scroll")))
            {
                continue;
            }
            if (!button->property("fcScrollHooked").toBool())
            {
                button->installEventFilter(this);
                button->setProperty("fcScrollHooked", true);
                button->setFocusPolicy(Qt::NoFocus);
            }
            if (button->accessibleName().contains(QStringLiteral("Left")))
            {
                leftButton = button;
            }
            else
            {
                rightButton = button;
            }
        }
        constexpr int size = 22;
        const int y = qMax(0, (height() - size) / 2);
        const int rightX = width() - 2 - size;
        const int leftX = rightX - size;
        const auto place = [&](QToolButton* button, int x) {
            if (button == nullptr)
            {
                return;
            }
            button->setArrowType(Qt::NoArrow);
            button->setIcon(QIcon());
            button->setFixedSize(size, size);
            button->move(x, y);
            button->setStyleSheet(
                QStringLiteral("QToolButton { background: transparent; border: none; padding: 0; }"));
        };
        place(leftButton, leftX);
        place(rightButton, rightX);
        m_aligning = false;
        update();
    }

protected:
    QSize tabSizeHint(int index) const override
    {
        return sizeHintFor(index);
    }

    QSize minimumTabSizeHint(int index) const override
    {
        return sizeHintFor(index);
    }

    void tabLayoutChange() override
    {
        QTabBar::tabLayoutChange();
        m_owner->scheduleNewTabButtonPosition();
        alignScrollButtons();
    }

    void resizeEvent(QResizeEvent* event) override
    {
        QTabBar::resizeEvent(event);
        alignScrollButtons();
    }

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        switch (event->type())
        {
        case QEvent::Enter:
        case QEvent::Leave:
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonRelease:
        case QEvent::EnabledChange:
            update();
            break;
        default:
            break;
        }
        return QTabBar::eventFilter(watched, event);
    }

    void leaveEvent(QEvent* event) override
    {
        m_hoverIndex = -1;
        m_hoverCloseIndex = -1;
        unsetCursor();
        update();
        QTabBar::leaveEvent(event);
    }

    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;

    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        const int index = tabAt(event->position().toPoint());
        if (index >= 0)
        {
            m_owner->closeTab(index);
        }
        else
        {
            const QString path = m_owner->currentPanel() != nullptr ? m_owner->currentPanel()->currentPath()
                                                                    : QDir::homePath();
            m_owner->addTab(path);
        }
        event->accept();
    }

    void contextMenuEvent(QContextMenuEvent* event) override
    {
        const int index = tabAt(event->pos());
        if (index < 0)
        {
            QTabBar::contextMenuEvent(event);
            return;
        }
        QMenu menu(this);
        auto* pinAction = menu.addAction(tr("Pin Tab"));
        pinAction->setCheckable(true);
        pinAction->setChecked(m_owner->isTabPinned(index));
        auto* lockAction = menu.addAction(tr("Lock Tab (prevent navigation)"));
        lockAction->setCheckable(true);
        lockAction->setChecked(m_owner->isTabLocked(index));
        auto* groupsMenu = menu.addMenu(tr("Tab Group"));
        const QList<TabGroupDef> groups = PanelTabs::tabGroups();
        QList<QAction*> groupActions;
        for (int i = 0; i < groups.size(); ++i)
        {
            auto* groupAction = groupsMenu->addAction(groups.at(i).name);
            groupAction->setCheckable(true);
            groupAction->setChecked(
                m_owner->tabGroup(index).compare(groups.at(i).name, Qt::CaseInsensitive) == 0);
            groupAction->setData(i);
            groupActions.append(groupAction);
        }
        auto* noGroupAction = groupsMenu->addAction(tr("No Group"));
        noGroupAction->setCheckable(true);
        noGroupAction->setChecked(m_owner->tabGroup(index).isEmpty());
        groupsMenu->addSeparator();
        auto* newGroupAction = groupsMenu->addAction(tr("New Group..."));

        auto* colorAction = menu.addAction(tr("Tab Color..."));
        auto* resetColorAction = menu.addAction(tr("Reset Tab Color"));
        resetColorAction->setEnabled(m_owner->tabColor(index).isValid());
        auto* prefixAction = menu.addAction(tr("Tab Prefix..."));
        auto* resetPrefixAction = menu.addAction(tr("Reset Tab Prefix"));
        resetPrefixAction->setEnabled(!m_owner->tabPrefix(index).isEmpty());
        menu.addSeparator();
        auto* duplicateAction = menu.addAction(tr("Duplicate Tab"));
        auto* closeAction = menu.addAction(tr("Close Tab"));
        auto* closeOthersAction = menu.addAction(tr("Close All Tabs Except This"));
        closeOthersAction->setEnabled(m_owner->tabCount() > 1);
        auto* detachAction = menu.addAction(tr("Detach to New Window"));
        detachAction->setEnabled(m_owner->tabCount() > 1);
        auto* reopenAction = menu.addAction(tr("Reopen Closed Tab"));
        reopenAction->setEnabled(m_owner->hasClosedTabs());
        QAction* chosen = menu.exec(event->globalPos());
        if (chosen == pinAction)
        {
            m_owner->setTabPinned(index, pinAction->isChecked());
        }
        else if (chosen == lockAction)
        {
            m_owner->setTabLocked(index, lockAction->isChecked());
        }
        else if (chosen == noGroupAction)
        {
            m_owner->setTabGroup(index, QString());
        }
        else if (chosen == newGroupAction)
        {
            const QString name = QInputDialog::getText(this, tr("New Tab Group"), tr("Group name:")).trimmed();
            if (!name.isEmpty())
            {
                const QColor color =
                    QColorDialog::getColor(QColor(QStringLiteral("#8a8f98")), this, tr("Group Color"));
                if (color.isValid())
                {
                    const TabGroupDef created = PanelTabs::addTabGroup(name, color);
                    m_owner->setTabGroup(index, created.name);
                }
            }
        }
        else if (groupActions.contains(chosen))
        {
            const int groupIndex = chosen->data().toInt();
            if (groupIndex >= 0 && groupIndex < groups.size())
            {
                m_owner->setTabGroup(index, groups.at(groupIndex).name);
            }
        }
        else if (chosen == colorAction)
        {
            const QColor chosenColor = QColorDialog::getColor(m_owner->tabColor(index), this, tr("Tab Color"));
            if (chosenColor.isValid())
            {
                m_owner->setTabColor(index, chosenColor);
            }
        }
        else if (chosen == resetColorAction)
        {
            m_owner->setTabColor(index, QColor());
        }
        else if (chosen == prefixAction)
        {
            bool accepted = false;
            const QString prefix = QInputDialog::getText(this, tr("Tab Prefix"),
                                                          tr("Prefix shown before the folder name (empty clears it):"),
                                                          QLineEdit::Normal, m_owner->tabPrefix(index), &accepted);
            if (accepted)
            {
                m_owner->setTabPrefix(index, prefix);
            }
        }
        else if (chosen == resetPrefixAction)
        {
            m_owner->setTabPrefix(index, QString());
        }
        else if (chosen == duplicateAction)
        {
            m_owner->duplicateTab(index);
        }
        else if (chosen == closeAction)
        {
            m_owner->closeTab(index);
        }
        else if (chosen == closeOthersAction)
        {
            m_owner->closeAllTabsExcept(index);
        }
        else if (chosen == detachAction)
        {
            m_owner->detachTab(index);
        }
        else if (chosen == reopenAction)
        {
            m_owner->reopenClosedTab();
        }
        event->accept();
    }

    void dragEnterEvent(QDragEnterEvent* event) override
    {
        if (event->mimeData()->hasFormat(tabMimeType))
        {
            event->acceptProposedAction();
            return;
        }
        QTabBar::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent* event) override
    {
        if (event->mimeData()->hasFormat(tabMimeType))
        {
            event->acceptProposedAction();
            return;
        }
        QTabBar::dragMoveEvent(event);
    }

    void dropEvent(QDropEvent* event) override
    {
        if (!event->mimeData()->hasFormat(tabMimeType))
        {
            QTabBar::dropEvent(event);
            return;
        }
        const QByteArray payload = event->mimeData()->data(tabMimeType);
        const qsizetype separator = payload.indexOf(';');
        if (separator <= 0)
        {
            return;
        }
        const auto sourcePointer = static_cast<quintptr>(payload.left(separator).toULongLong());
        const QString path = QString::fromUtf8(payload.mid(separator + 1));
        auto* source = reinterpret_cast<PanelTabs*>(sourcePointer);
        if (source == m_owner)
        {
            return; // reordering inside one bar is not handled by this drag
        }
        const int targetIndex = tabAt(event->position().toPoint());
        m_owner->adoptTab(path, targetIndex < 0 ? m_owner->tabCount() : targetIndex);
        if (livePanels().contains(source))
        {
            source->removeTabByPath(path);
        }
        event->acceptProposedAction();
    }

private:
    struct Visual
    {
        QRect shape;
        QRect close;
        QRect pin;
        QRect lock;
        QRect folder;
        QRect dot;
        QRect text;
        QRect prefix;
        bool hasColor = false;
        bool hasPrefix = false;
        bool hasPin = false;
        bool hasLock = false;
    };

    static constexpr int kPadLeft = 9;
    static constexpr int kPadRight = 6;
    static constexpr int kCloseSize = 15;
    static constexpr int kMaxText = 190;
    static constexpr int kMaxPrefix = 72;

    [[nodiscard]] QFont prefixFont() const
    {
        QFont f = font();
        f.setPointSizeF(std::max(7.0, f.pointSizeF() - 2.0));
        return f;
    }

    [[nodiscard]] QColor dotColorFor(int index) const
    {
        const QString group = m_owner->tabGroup(index);
        if (!group.isEmpty())
        {
            const QColor groupColor = colorOfGroup(group);
            if (groupColor.isValid())
            {
                return groupColor;
            }
        }
        return m_owner->tabColor(index);
    }

    [[nodiscard]] QSize sizeHintFor(int index) const
    {
        if (index < 0 || index >= count())
        {
            return {80, 28};
        }
        const QFontMetrics fm = fontMetrics();
        const QFontMetrics pfm(prefixFont());
        const QString title = tabText(index);
        int width = kPadLeft + 14 + 6;
        width += std::min(fm.horizontalAdvance(title), kMaxText);
        if (dotColorFor(index).isValid())
        {
            width += 7 + 6;
        }
        const QString prefix = m_owner->tabPrefix(index).trimmed();
        if (!prefix.isEmpty())
        {
            width += std::min(pfm.horizontalAdvance(prefix), kMaxPrefix) + 10 + 6;
        }
        if (m_owner->isTabPinned(index))
        {
            width += 4 + 11;
        }
        if (m_owner->isTabLocked(index))
        {
            width += 4 + 11;
        }
        width += 8 + kCloseSize + kPadRight;
        const int height = std::max(28, fm.height() + 9);
        return {width, height};
    }

    [[nodiscard]] Visual visualFor(int index) const
    {
        Visual v;
        const QRect r = tabRect(index);
        if (!r.isValid() || r.isEmpty() || index < 0 || index >= count())
        {
            return v;
        }
        const bool active = index == currentIndex();
        const int topOffset = active ? 0 : 1;
        const int top = r.top() + topOffset;
        const int bottom = height();
        v.shape = QRect(r.left(), top, r.width(), std::max(1, bottom - top));
        const int cy = height() / 2;
        const QFontMetrics fm = fontMetrics();
        const QFontMetrics pfm(prefixFont());
        int x = r.left() + kPadLeft;
        if (dotColorFor(index).isValid())
        {
            v.hasColor = true;
            v.dot = QRect(x, cy - 3, 7, 7);
            x += 7 + 6;
        }
        const QString prefix = m_owner->tabPrefix(index).trimmed();
        if (!prefix.isEmpty())
        {
            v.hasPrefix = true;
            const int chipWidth = std::min(pfm.horizontalAdvance(prefix), kMaxPrefix) + 10;
            const int chipHeight = std::max(16, pfm.height() + 4);
            v.prefix = QRect(x, cy - chipHeight / 2, chipWidth, chipHeight);
            x += chipWidth + 6;
        }
        v.folder = QRect(x, cy - 7, 14, 14);
        x += 14 + 6;
        const QString title = tabText(index);
        const int textWidth = std::min(fm.horizontalAdvance(title), kMaxText);
        v.text = QRect(x, cy - fm.height() / 2, textWidth, fm.height());
        x += textWidth;
        if (m_owner->isTabPinned(index))
        {
            v.hasPin = true;
            x += 4;
            v.pin = QRect(x, cy - 5, 11, 11);
            x += 11;
        }
        if (m_owner->isTabLocked(index))
        {
            v.hasLock = true;
            x += 4;
            v.lock = QRect(x, cy - 5, 11, 11);
            x += 11;
        }
        v.close = QRect(r.left() + r.width() - kPadRight - kCloseSize, cy - kCloseSize / 2, kCloseSize,
                        kCloseSize);
        return v;
    }

    void updateHover(const QPoint& pos)
    {
        const int index = tabAt(pos);
        int closeIndex = -1;
        if (index >= 0)
        {
            const Visual v = visualFor(index);
            if (v.close.contains(pos))
            {
                closeIndex = index;
            }
        }
        if (index != m_hoverIndex || closeIndex != m_hoverCloseIndex)
        {
            m_hoverIndex = index;
            m_hoverCloseIndex = closeIndex;
            update();
        }
        if (closeIndex >= 0)
        {
            setCursor(Qt::PointingHandCursor);
        }
        else
        {
            unsetCursor();
        }
    }

    PanelTabs* m_owner = nullptr;
    TabAppearance m_appearance;
    int m_hoverIndex = -1;
    int m_hoverCloseIndex = -1;
    int m_pressIndex = -1;
    QPoint m_pressPosition;
    bool m_aligning = false;
};

void PanelTabBar::mousePressEvent(QMouseEvent* event)
{
    const QPoint pos = event->position().toPoint();
    if (event->button() == Qt::LeftButton)
    {
        const int index = tabAt(pos);
        if (index >= 0 && visualFor(index).close.contains(pos))
        {
            m_pressIndex = -1;
            m_owner->closeTab(index);
            event->accept();
            return;
        }
        m_pressIndex = index;
        m_pressPosition = pos;
    }
    else if (event->button() == Qt::MiddleButton)
    {
        const int index = tabAt(pos);
        if (index >= 0)
        {
            m_pressIndex = -1;
            m_owner->closeTab(index);
            event->accept();
            return;
        }
    }
    QTabBar::mousePressEvent(event);
}

void PanelTabBar::mouseMoveEvent(QMouseEvent* event)
{
    const QPoint pos = event->position().toPoint();
    updateHover(pos);
    if ((event->buttons() & Qt::LeftButton) == 0 || m_pressIndex < 0)
    {
        QTabBar::mouseMoveEvent(event);
        return;
    }
    if ((pos - m_pressPosition).manhattanLength() < QApplication::startDragDistance())
    {
        QTabBar::mouseMoveEvent(event);
        return;
    }
    const QString path = m_owner->tabPathAt(m_pressIndex);
    m_pressIndex = -1;
    if (path.isEmpty())
    {
        return;
    }
    auto* mimeData = new QMimeData();
    mimeData->setData(tabMimeType, QByteArray::number(reinterpret_cast<quintptr>(m_owner)) + ';' + path.toUtf8());
    auto* drag = new QDrag(this);
    drag->setMimeData(mimeData);
    drag->exec(Qt::MoveAction);
}

void PanelTabBar::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const TabAppearance& a = m_appearance;
    painter.fillRect(rect(), a.barBg);
    if (height() <= 0)
    {
        return;
    }
    painter.fillRect(QRect(0, height() - 1, width(), 1), mixColorOf(a.lineSoft, a.barBg, 30));

    const QFontMetrics fm = fontMetrics();
    const QFontMetrics pfm(prefixFont());
    for (int i = 0; i < count(); ++i)
    {
        const QRect r = tabRect(i);
        if (!r.isValid() || r.isEmpty())
        {
            continue;
        }
        const bool active = i == currentIndex();
        const bool hovered = i == m_hoverIndex;
        const Visual v = visualFor(i);
        if (v.shape.isEmpty())
        {
            continue;
        }
        const qreal radius = a.square ? 0.0 : 6.0;
        QPainterPath path;
        const QRectF shape = QRectF(v.shape);
        if (radius > 0.0)
        {
            path.moveTo(shape.left(), shape.bottom() + 1.0);
            path.lineTo(shape.left(), shape.top() + radius);
            path.quadTo(shape.left(), shape.top(), shape.left() + radius, shape.top());
            path.lineTo(shape.right() + 1.0 - radius, shape.top());
            path.quadTo(shape.right() + 1.0, shape.top(), shape.right() + 1.0, shape.top() + radius);
            path.lineTo(shape.right() + 1.0, shape.bottom() + 1.0);
            path.closeSubpath();
        }
        else
        {
            path.addRect(shape);
        }
        QColor background = active ? a.activeBg : (hovered ? a.hoverBg : a.inactiveBg);
        if (!active && !hovered && a.square)
        {
            background = a.raised;
        }
        if (background.alpha() > 0)
        {
            painter.fillPath(path, background);
        }
        if (active)
        {
            const QColor accent = a.paneActive ? a.accent : a.accentNeutral;
            painter.save();
            painter.setClipPath(path);
            painter.fillRect(QRectF(shape.left(), shape.top(), shape.width(), 2.0), accent);
            painter.restore();
        }
        const QColor borderColor = active ? a.line : (a.square ? a.lineSoft : QColor());
        if (borderColor.isValid() && borderColor.alpha() > 0)
        {
            painter.save();
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(borderColor, 1.0));
            const QRectF br = shape.adjusted(0.5, 0.5, -0.5, 2.0);
            QPainterPath border;
            if (radius > 0.0)
            {
                const qreal brRadius = radius;
                border.moveTo(br.left(), br.bottom());
                border.lineTo(br.left(), br.top() + brRadius);
                border.arcTo(QRectF(br.left(), br.top(), brRadius * 2.0, brRadius * 2.0), 180.0, -90.0);
                border.lineTo(br.right() - brRadius, br.top());
                border.arcTo(QRectF(br.right() - brRadius * 2.0, br.top(), brRadius * 2.0, brRadius * 2.0), 90.0,
                             -90.0);
                border.lineTo(br.right(), br.bottom());
            }
            else
            {
                border.moveTo(br.left(), br.bottom());
                border.lineTo(br.left(), br.top());
                border.lineTo(br.right(), br.top());
                border.lineTo(br.right(), br.bottom());
            }
            painter.drawPath(border);
            painter.restore();
        }
        // Folder glyph.
        {
            const QRectF f(v.folder);
            const qreal fx = f.left();
            const qreal fy = f.top() + 2.0;
            const qreal fw = 14.0;
            const qreal fh = 11.0;
            QPainterPath folder;
            folder.moveTo(fx, fy + 2.0);
            folder.quadTo(fx, fy, fx + 2.0, fy);
            folder.lineTo(fx + 4.5, fy);
            folder.lineTo(fx + 6.0, fy + 1.5);
            folder.lineTo(fx + fw - 1.5, fy + 1.5);
            folder.quadTo(fx + fw, fy + 1.5, fx + fw, fy + 3.0);
            folder.lineTo(fx + fw, fy + fh - 1.5);
            folder.quadTo(fx + fw, fy + fh, fx + fw - 1.5, fy + fh);
            folder.lineTo(fx + 1.5, fy + fh);
            folder.quadTo(fx, fy + fh, fx, fy + fh - 1.5);
            folder.closeSubpath();
            QColor folderColor = a.folder;
            if (!active && !hovered)
            {
                folderColor = mixColorOf(folderColor, a.barBg, 45);
            }
            painter.setPen(Qt::NoPen);
            painter.setBrush(folderColor);
            painter.drawPath(folder);
        }
        if (v.hasColor)
        {
            painter.setPen(Qt::NoPen);
            painter.setBrush(dotColorFor(i));
            painter.drawEllipse(QRectF(v.dot));
        }
        if (v.hasPrefix)
        {
            painter.setPen(QPen(a.lineSoft, 1.0));
            painter.setBrush(a.raised);
            painter.drawRoundedRect(QRectF(v.prefix).adjusted(0.5, 0.5, -0.5, -0.5), 3.0, 3.0);
            painter.setFont(prefixFont());
            painter.setPen(a.text2);
            painter.drawText(v.prefix, Qt::AlignCenter,
                             pfm.elidedText(m_owner->tabPrefix(i).trimmed(), Qt::ElideRight,
                                            v.prefix.width() - 10));
            painter.setFont(font());
        }
        // Title.
        {
            QColor titleColor = active ? a.activeText : (hovered ? a.activeText : a.inactiveText);
            painter.setPen(titleColor);
            painter.setFont(font());
            painter.drawText(v.text, Qt::AlignVCenter | Qt::AlignLeft,
                             fm.elidedText(tabText(i), Qt::ElideRight, v.text.width()));
        }
        if (v.hasPin)
        {
            const QRectF pr(v.pin);
            painter.setPen(QPen(a.text3, 1.2));
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(QRectF(pr.center().x() - 2.0, pr.top() + 1.0, 4.0, 4.0));
            painter.drawLine(QPointF(pr.center().x(), pr.top() + 5.0), QPointF(pr.center().x(), pr.bottom() + 1.0));
            painter.drawLine(QPointF(pr.center().x() - 3.0, pr.top() + 8.5),
                             QPointF(pr.center().x() + 3.0, pr.top() + 8.5));
        }
        if (v.hasLock)
        {
            const QRectF lr(v.lock);
            const QColor lockColor = a.paneActive ? a.accent : a.text3;
            painter.setPen(QPen(lockColor, 1.2));
            painter.setBrush(Qt::NoBrush);
            painter.drawRoundedRect(QRectF(lr.left() + 1.5, lr.top() + 4.5, lr.width() - 3.0, 6.0), 1.5, 1.5);
            painter.drawArc(QRectF(lr.left() + 3.0, lr.top() + 0.5, lr.width() - 6.0, 8.0), 0, 180 * 16);
            painter.setPen(Qt::NoPen);
            painter.setBrush(lockColor);
            painter.drawEllipse(QPointF(lr.center().x(), lr.center().y() + 1.5), 1.1, 1.1);
        }
        const bool showClose = active || hovered || m_hoverCloseIndex == i;
        if (showClose)
        {
            if (m_hoverCloseIndex == i)
            {
                painter.setPen(Qt::NoPen);
                painter.setBrush(a.raised);
                painter.drawRoundedRect(QRectF(v.close), 3.0, 3.0);
            }
            QColor crossColor = (m_hoverCloseIndex == i) ? a.activeText : a.text2;
            crossColor.setAlpha(m_hoverCloseIndex == i ? 235 : (active ? 185 : 150));
            painter.setPen(QPen(crossColor, 1.4, Qt::SolidLine, Qt::RoundCap));
            const QRectF cr = QRectF(v.close).adjusted(4.5, 4.5, -4.5, -4.5);
            painter.drawLine(cr.topLeft(), cr.bottomRight());
            painter.drawLine(cr.topRight(), cr.bottomLeft());
        }
    }

    // Classic beveled scroll-button pair, painted behind the transparent
    // QToolButton click targets.
    const QList<QToolButton*> buttons = findChildren<QToolButton*>(QString(), Qt::FindDirectChildrenOnly);
    for (QToolButton* button : buttons)
    {
        if (!button->isVisible() || !button->accessibleName().startsWith(QStringLiteral("Scroll")))
        {
            continue;
        }
        const QRect r = button->geometry();
        const bool enabled = button->isEnabled();
        const bool pressed = button->isDown() && enabled;
        const bool hovered = button->underMouse() && enabled;
        QColor bg = pressed ? a.barBg : (hovered ? a.hoverBg : a.raised);
        if (!enabled)
        {
            bg = mixColorOf(a.raised, a.barBg, 40);
        }
        painter.fillRect(r, bg);
        const QColor light = enabled ? mixColorOf(bg, Qt::white, 78) : a.lineSoft;
        const QColor dark = enabled ? mixColorOf(bg, Qt::black, 72) : a.lineSoft;
        painter.setPen(QPen(light, 1.0));
        painter.drawLine(r.topLeft(), r.topRight());
        painter.drawLine(r.topLeft(), r.bottomLeft());
        painter.setPen(QPen(dark, 1.0));
        painter.drawLine(r.bottomLeft(), r.bottomRight());
        painter.drawLine(r.topRight(), r.bottomRight());
        painter.setPen(QPen(a.line, 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(r.adjusted(0, 0, -1, -1));
        const QPointF c = QRectF(r).center();
        QPainterPath triangle;
        if (button->accessibleName().contains(QStringLiteral("Left")))
        {
            triangle.moveTo(c.x() + 1.5, c.y() - 3.0);
            triangle.lineTo(c.x() + 1.5, c.y() + 3.0);
            triangle.lineTo(c.x() - 3.5, c.y());
        }
        else
        {
            triangle.moveTo(c.x() - 1.5, c.y() - 3.0);
            triangle.lineTo(c.x() - 1.5, c.y() + 3.0);
            triangle.lineTo(c.x() + 3.5, c.y());
        }
        triangle.closeSubpath();
        QColor arrowColor = enabled ? a.text2 : withAlphaOf(a.text3, 120);
        painter.setPen(Qt::NoPen);
        painter.setBrush(arrowColor);
        painter.drawPath(triangle);
    }
}

} // namespace

PanelTabs::PanelTabs(IconService* icons, QWidget* parent)
    : QWidget(parent)
    , m_icons(icons)
{
    // detachTabRequestedWithState carries a TabSessionState by const
    // reference; register it once so queued connections and signal
    // spies can store the argument.
    static const bool tabStateRegistered = qRegisterMetaType<TabSessionState>("fc::TabSessionState");
    Q_UNUSED(tabStateRegistered);

    // The enclosing column splitter owns this pane's size; content
    // minimums must not resize it during navigation.
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    livePanels().insert(this);

    auto* tabHost = new TabHost(this);
    tabHost->setTabBar(new PanelTabBar(this, tabHost));
    m_tabs = tabHost;
    // Tabs are custom painted (PanelTabBar), including the close glyph:
    // native close buttons are disabled and clicks on the glyph close the tab.
    m_tabs->setTabsClosable(false);
    m_tabs->setMovable(false);
    m_tabs->setDocumentMode(true);
    m_tabs->setUsesScrollButtons(true);
    m_tabs->setElideMode(Qt::ElideRight);
    m_tabs->tabBar()->setExpanding(false);
    refreshTabStyle(); // refreshed again on ApplicationPaletteChange (see event())

    // The "+" button is a sibling of the tab widget (see the layout
    // below), not a QTabWidget corner widget: the corner area is laid
    // out by the widget style below the tab tops, which parked the
    // button at the bottom edge of the tab bar at any font size.
    auto* newTabButton = new QToolButton(this);
    m_newTabButton = newTabButton;
    newTabButton->setIconSize(QSize(16, 16));
    newTabButton->setFixedSize(24, 24);
    newTabButton->setAutoRaise(false);
    newTabButton->setCursor(Qt::PointingHandCursor);
    newTabButton->setToolTip(tr("New Tab (Ctrl+T)"));
    newTabButton->setAccessibleName(tr("New Tab"));
    refreshTabStyle(); // also builds the "+" glyph in the current theme colors
    connect(newTabButton, &QToolButton::clicked, this, [this] {
        const QString path = currentPanel() != nullptr ? currentPanel()->currentPath() : QDir::homePath();
        addTab(path);
    });

    connect(m_tabs, &QTabWidget::currentChanged, this, [this](int) {
        if (m_restoringTabs)
        {
            return; // restoreTabs() activates the target tab once, at the end
        }
        if (PanelWidget* panel = currentPanel())
        {
            activatePanel(panel);
            emit currentPanelChanged(panel);
        }
        if (m_tabsChangeDepth == 0)
        {
            emit tabsChanged();
        }
    });
    connect(m_tabs, &QTabWidget::tabCloseRequested, this, &PanelTabs::closeTab);

    // No reserved column for "+": positionNewTabButton() places it right
    // after the last tab (or hides it when the tabs overflow). The drive
    // combo lives in each panel's header row (left of the tree button).
    // The top spacing keeps the tab tops below the single separator
    // line under the toolbars (fcTopRule in MainWindow), with a modest
    // gap: the tab bar's own top-edge line is erased in paintEvent, so
    // the tabs' top borders sit under the rule without touching it.
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addSpacing(5);
    layout->addWidget(m_tabs, 1);

    const auto addShortcut = [this](const QKeySequence& sequence, const std::function<void()>& handler) {
        auto* shortcut = new QShortcut(sequence, m_tabs);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(shortcut, &QShortcut::activated, this, handler);
        return shortcut;
    };
    auto* newTabShortcut = addShortcut(QKeySequence(QStringLiteral("Ctrl+T")), [this] {
        const QString path = currentPanel() != nullptr ? currentPanel()->currentPath() : QDir::homePath();
        addTab(path);
    });
    auto* closeTabShortcut =
        addShortcut(QKeySequence(QStringLiteral("Ctrl+W")), [this] { closeTab(m_tabs->currentIndex()); });
    const auto applyTabShortcuts = [newTabShortcut, closeTabShortcut] {
        const auto customSequence = [](const QString& id) {
            return Settings::instance().value(QStringLiteral("shortcuts/%1").arg(id));
        };
        if (const QVariant value = customSequence(QStringLiteral("newTab")); value.isValid())
        {
            newTabShortcut->setKey(QKeySequence(value.toString()));
        }
        if (const QVariant value = customSequence(QStringLiteral("closeTab")); value.isValid())
        {
            closeTabShortcut->setKey(QKeySequence(value.toString()));
        }
    };
    applyTabShortcuts();
    connect(&Settings::instance(), &Settings::changed, this, [this, applyTabShortcuts](const QString& key) {
        if (key.startsWith(QStringLiteral("shortcuts/")))
        {
            applyTabShortcuts();
        }
        else if (key == QStringLiteral("layout/tabShape"))
        {
            refreshTabStyle();
        }
    });
    addShortcut(QKeySequence(QStringLiteral("Ctrl+Tab")), [this] {
        if (m_tabs->count() > 1)
        {
            m_tabs->setCurrentIndex((m_tabs->currentIndex() + 1) % m_tabs->count());
        }
    });
    for (int digit = 1; digit <= 9; ++digit)
    {
        addShortcut(QKeySequence(QStringLiteral("Ctrl+%1").arg(digit)), [this, digit] {
            if (m_tabs->count() >= digit)
            {
                m_tabs->setCurrentIndex(digit - 1);
            }
        });
    }
}

void PanelTabs::setNewTabButtonExternal(QWidget* parent, int rightColumnWidth, QLayout* stripLayout)
{
    if (m_newTabButton == nullptr)
    {
        return;
    }
    const bool external = parent != nullptr;
    const int columnWidth = external ? qMax(rightColumnWidth, 0) : 0;
    QWidget* desiredParent = external ? parent : this;
    // A null stripLayout keeps the previously registered one (callers
    // that only toggle the column width need not repeat it).
    QLayout* effectiveStripLayout = stripLayout != nullptr ? stripLayout : m_externalStripLayout;
    if (external == m_newTabButtonExternal && columnWidth == m_newTabButtonColumnWidth
        && effectiveStripLayout == m_externalStripLayout
        && m_newTabButton->parentWidget() == desiredParent)
    {
        return;
    }
    m_newTabButtonExternal = external;
    m_newTabButtonColumnWidth = columnWidth;
    m_externalStripLayout = effectiveStripLayout;
    if (m_newTabButton->parentWidget() != desiredParent)
    {
        m_newTabButton->setParent(desiredParent);
    }
    m_newTabButton->raise();
    scheduleNewTabButtonPosition();
    positionNewTabButton();
}

void PanelTabs::positionNewTabButton()
{
    if (m_newTabButton == nullptr || m_tabs == nullptr || m_tabs->tabBar() == nullptr)
    {
        return;
    }
    const QTabBar* tabBar = m_tabs->tabBar();
    // The external "+" is not a child of this pane (it lives in the middle
    // strip container), so hiding the pane (Quick View) or the tab header
    // ("Show tab header" off) would otherwise leave it floating over the
    // viewer: hide it explicitly whenever there is no tab row to sit on.
    if (!isVisible() || !tabBar->isVisible())
    {
        m_newTabButton->setVisible(false);
        return;
    }
    if (tabBar->height() <= 0 || width() <= 0)
    {
        return;
    }
    const int tabBarTop = m_tabs->y() + tabBar->y();
    int y = tabBarTop + (tabBar->height() - m_newTabButton->height()) / 2;
    if (m_externalStripLayout != nullptr)
    {
        // The strip buttons must start below the tab bar row that the
        // external "+" occupies, not behind it: offset the strip
        // layout by the lower of the tab bar / "+" bottom edges (0
        // while the external column is inactive: strip hidden or
        // stacked layout).
        int topMargin = 0;
        if (m_newTabButtonExternal && m_newTabButtonColumnWidth > 0
            && m_externalStripLayout->parentWidget() != nullptr)
        {
            // The strip host is a sibling of this widget, not an
            // ancestor, so mapTo() cannot be used: go via global
            // coordinates (re-synced on show/resize once mapped).
            const int tabBarBottomGlobalY =
                mapToGlobal(QPoint(0, qMax(tabBarTop + tabBar->height(), y + m_newTabButton->height()))).y();
            const int stripTopGlobalY =
                m_externalStripLayout->parentWidget()->mapToGlobal(QPoint(0, 0)).y();
            topMargin = qMax(0, tabBarBottomGlobalY - stripTopGlobalY);
        }
        if (m_externalStripLayout->contentsMargins().top() != topMargin)
        {
            m_externalStripLayout->setContentsMargins(0, topMargin, 0, 0);
        }
    }
    int x = 0;
    bool fits = true;
    if (!m_newTabButtonExternal || m_newTabButtonColumnWidth <= 0)
    {
        // Internal (and flush-external): immediately after the last tab,
        // hidden when the tabs overflow the bar (Ctrl+T still works).
        const int tabBarLeft = m_tabs->x() + tabBar->x();
        const int count = tabBar->count();
        if (count <= 0)
        {
            fits = false;
        }
        else
        {
            // Overflow shows Qt's scroll buttons at the right edge of the
            // tab bar. Their hit area (our stylesheet/alignScrollButtons
            // widen them to 22 px each) sits on top of the tab strip, so the
            // "+" placed right after the last tab would cover the right
            // arrow whenever the last tab ends near the right edge. Treat
            // any visible scroll button as overflow and hide "+" instead.
            const QList<QToolButton*> scrollButtons =
                tabBar->findChildren<QToolButton*>(QString(), Qt::FindDirectChildrenOnly);
            const bool scrollButtonsVisible =
                std::any_of(scrollButtons.cbegin(), scrollButtons.cend(), [](const QToolButton* button) {
                    return button->isVisible()
                           && button->accessibleName().startsWith(QStringLiteral("Scroll"));
                });
            const QRect last = tabBar->tabRect(count - 1);
            x = tabBarLeft + last.right() + 6;
            y = tabBarTop + last.center().y() - m_newTabButton->height() / 2;
            fits = !scrollButtonsVisible && last.isValid() && !last.isEmpty()
                && x + m_newTabButton->width() <= tabBarLeft + tabBar->width();
        }
    }
    else
    {
        // Centered over the external column that starts at this
        // widget's right edge (the between-panels strip column).
        x = width() + (m_newTabButtonColumnWidth - m_newTabButton->width()) / 2;
    }
    if (!fits)
    {
        m_newTabButton->setVisible(false);
        return;
    }
    m_newTabButton->setVisible(true);
    if (m_newTabButton->parentWidget() == this)
    {
        m_newTabButton->setGeometry(x, y, m_newTabButton->width(), m_newTabButton->height());
    }
    else if (m_newTabButton->parentWidget() != nullptr)
    {
        const QPoint inParent = mapTo(m_newTabButton->parentWidget(), QPoint(x, y));
        m_newTabButton->setGeometry(inParent.x(), inParent.y(), m_newTabButton->width(), m_newTabButton->height());
    }
    m_newTabButton->raise();
}

void PanelTabs::scheduleNewTabButtonPosition()
{
    if (m_newTabButtonFixScheduled)
    {
        return;
    }
    m_newTabButtonFixScheduled = true;
    // Deferred: the tab widget lays out its tab bar during its own
    // resize handling, so the final tab-bar height is only known after
    // this widget's resize event finishes.
    QTimer::singleShot(0, this, [this] {
        m_newTabButtonFixScheduled = false;
        positionNewTabButton();
    });
}

void PanelTabs::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    positionNewTabButton();
    scheduleNewTabButtonPosition();
}

void PanelTabs::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    // Hidden panes are only marked stale (MainWindow never reloads off
    // screen); catch the active tab up now that the pane is visible again.
    // Deferred: reloading during showEvent runs while the window is still
    // being laid out.
    QTimer::singleShot(0, this, [this] {
        PanelWidget* panel = currentPanel();
        if (panel != nullptr
            && (m_stalePanels.contains(panel) || !panel->property("fcPendingPath").toString().isEmpty()))
        {
            activatePanel(panel);
        }
    });
}

bool PanelTabs::event(QEvent* event)
{
    const bool handled = QWidget::event(event);
    if (event->type() == QEvent::FontChange || event->type() == QEvent::LayoutRequest
        || event->type() == QEvent::Show || event->type() == QEvent::Hide)
    {
        scheduleNewTabButtonPosition();
    }
    if (event->type() == QEvent::ApplicationPaletteChange)
    {
        refreshTabStyle();
    }
    return handled;
}

void PanelTabs::setPaneActive(bool active)
{
    if (m_paneActiveKnown && m_paneActive == active)
    {
        return;
    }
    m_paneActiveKnown = true;
    m_paneActive = active;
    refreshTabStyle();
}

void PanelTabs::refreshTabStyle()
{
    if (m_tabs == nullptr || m_tabs->tabBar() == nullptr)
    {
        return;
    }
    const uistyle::Tokens t = uistyle::tokens();
    const QPalette pal = palette();
    const QString region = QStringLiteral("tabs");
    const QColor customInactive = fcappearance::customColor(region, QStringLiteral("InactiveTab"), {});
    const QColor customActive = fcappearance::customColor(region, QStringLiteral("ActiveTab"), {});
    const QColor customActiveText = fcappearance::customColor(region, QStringLiteral("ActiveTabText"), {});
    const QColor customInactiveText = fcappearance::customColor(region, QStringLiteral("InactiveTabText"), {});

    TabAppearance appearance;
    appearance.barBg = m_paneActive ? t.chrome : mixColorOf(t.chrome, t.app, 40);
    appearance.activeBg = customActive.isValid() ? customActive : pal.color(QPalette::Base);
    appearance.inactiveBg = customInactive.isValid() ? customInactive : QColor(0, 0, 0, 0);
    appearance.hoverBg = mixColorOf(appearance.barBg, t.text, t.dark ? 91 : 94);
    if (!m_paneActive)
    {
        // The inactive pane stays visibly calmer: dimmer active face and hover.
        appearance.activeBg = mixColorOf(appearance.activeBg, appearance.barBg, 18);
        appearance.hoverBg = mixColorOf(appearance.hoverBg, appearance.barBg, 30);
    }
    appearance.activeText = customActiveText.isValid() ? customActiveText : t.text;
    appearance.inactiveText = customInactiveText.isValid() ? customInactiveText : t.text2;
    appearance.line = t.line;
    appearance.lineSoft = t.lineSoft;
    // Palette Highlight follows the accent color from Settings.
    appearance.accent = t.accent;
    appearance.accentNeutral = t.text3;
    appearance.raised = t.raised;
    appearance.text2 = t.text2;
    appearance.text3 = t.text3;
    appearance.folder = t.folder;
    appearance.paneActive = m_paneActive;
    appearance.square =
        Settings::instance().value(QStringLiteral("layout/tabShape"), QStringLiteral("rounded")).toString()
        == QStringLiteral("square");
    auto* bar = static_cast<PanelTabBar*>(m_tabs->tabBar());
    bar->setAppearance(appearance);
    bar->alignScrollButtons();

    // PanelTabBar paints the strip itself; the sheet only keeps the pane
    // flat and reserves a fixed hit area for the scroll button pair.
    const QString sheet = QStringLiteral(
        "QTabWidget::pane { border: none; }"
        "QTabBar QToolButton { min-width: 22px; max-width: 22px; min-height: 22px; max-height: 22px;"
        " background: transparent; border: none; padding: 0; }");
    if (m_tabs->styleSheet() != sheet)
    {
        m_tabs->setStyleSheet(sheet);
    }
    if (m_newTabButton != nullptr)
    {
        m_newTabButton->setStyleSheet(
            QStringLiteral("QToolButton { background: transparent; border: none; border-radius: 4px; }"
                           "QToolButton:hover { background: %1; }"
                           "QToolButton:pressed { background: %2; }")
                .arg(t.hover.name(), t.sunken.name()));
        QPixmap pixmap(32, 32);
        pixmap.fill(Qt::transparent);
        pixmap.setDevicePixelRatio(2.0);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(t.text2, 1.5, Qt::SolidLine, Qt::RoundCap));
        painter.drawLine(QPointF(8.0, 3.5), QPointF(8.0, 12.5));
        painter.drawLine(QPointF(3.5, 8.0), QPointF(12.5, 8.0));
        m_newTabButton->setIcon(QIcon(pixmap));
    }
}

PanelTabs::~PanelTabs()
{
    livePanels().remove(this);
}

PanelWidget* PanelTabs::currentPanel() const
{
    return qobject_cast<PanelWidget*>(m_tabs->currentWidget());
}

QList<PanelWidget*> PanelTabs::panels() const
{
    QList<PanelWidget*> result;
    result.reserve(m_tabs->count());
    for (int index = 0; index < m_tabs->count(); ++index)
    {
        if (auto* panel = qobject_cast<PanelWidget*>(m_tabs->widget(index)))
        {
            result.append(panel);
        }
    }
    return result;
}

QString PanelTabs::tabPathAt(int index) const
{
    if (auto* panel = qobject_cast<PanelWidget*>(m_tabs->widget(index)))
    {
        const QString path = panel->currentPath();
        // A lazily restored tab has not read its directory yet; the pending
        // path is what the session/persistence must see.
        return path.isEmpty() ? panel->property("fcPendingPath").toString() : path;
    }
    return {};
}

int PanelTabs::indexOfPath(const QString& path) const
{
    if (path.trimmed().isEmpty())
    {
        return -1;
    }
    for (int index = 0; index < m_tabs->count(); ++index)
    {
        if (sameTabLocation(tabPathAt(index), path))
        {
            return index;
        }
    }
    return -1;
}

bool PanelTabs::activateTab(int index)
{
    if (m_tabs == nullptr || index < 0 || index >= m_tabs->count())
    {
        return false;
    }
    if (m_tabs->currentIndex() != index)
    {
        // currentChanged (connected in the constructor) runs activatePanel()
        // and emits currentPanelChanged/tabsChanged.
        m_tabs->setCurrentIndex(index);
    }
    else if (PanelWidget* panel = currentPanel())
    {
        activatePanel(panel);
    }
    return true;
}

QString PanelTabs::tabTitleAt(int index) const
{
    if (m_tabs == nullptr || index < 0 || index >= m_tabs->count())
    {
        return {};
    }
    return m_tabs->tabText(index);
}

PanelWidget* PanelTabs::createTab(const QString& path, int index, bool loadContent)
{
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    auto* panel = new PanelWidget(m_icons, m_tabs);
    // Every tab gets its stable identity up front (before panelAdded, so
    // handlers can read it); session restore may later replace it with
    // the persisted id via applyStateToTab().
    panel->setProperty("fcTabId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    connect(panel, &PanelWidget::pathChanged, this, [this, panel](const QString&, int) { updateTabTitle(panel); });
    connect(panel, &PanelWidget::switchPanelRequested, this, [this, panel] { emit switchPanelRequested(panel); });
    emit panelAdded(panel);

    if (!loadContent)
    {
        // Deferred load: nothing is read from disk until the tab is shown.
        // Set before insertTab so handlers already see the tab's path.
        panel->setProperty("fcPendingPath", path);
    }
    const int inserted = m_tabs->insertTab(index, panel, tr("New Tab"));
    m_tabs->setCurrentIndex(inserted);
    if (loadContent)
    {
        panel->navigateTo(path);
    }
    updateTabTitle(panel);
    return panel;
}

PanelWidget* PanelTabs::addTab(const QString& path)
{
    return createTab(path, m_tabs->count());
}

void PanelTabs::adoptTab(const QString& path, int index)
{
    createTab(path, index);
}

void PanelTabs::removeTabByPath(const QString& path)
{
    for (int index = 0; index < m_tabs->count(); ++index)
    {
        if (tabPathAt(index) == path)
        {
            closeTabInternal(index, false); // a drag-move is not a close
            return;
        }
    }
}

void PanelTabs::restoreTabs(const QStringList& paths, int activeIndex)
{
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    // Lazily: only the active tab reads its directory now; the others load
    // when first activated. Restoring a session of many tabs on slow paths
    // otherwise blocks startup for one directory read per tab.
    m_restoringTabs = true;
    for (const QString& path : paths)
    {
        createTab(path, m_tabs->count(), false);
    }
    m_restoringTabs = false;

    // Invalid index keeps the previous behaviour: the last created tab (which
    // insertTab made current) stays active.
    const int target = (activeIndex >= 0 && activeIndex < m_tabs->count())
                           ? activeIndex
                           : m_tabs->count() - 1;
    if (target < 0)
    {
        return; // no tabs at all
    }
    if (m_tabs->currentIndex() == target)
    {
        // insertTab already made the last tab current, so no currentChanged
        // fires for the target: activate it directly.
        if (PanelWidget* panel = currentPanel())
        {
            activatePanel(panel);
            emit currentPanelChanged(panel);
        }
    }
    else
    {
        m_tabs->setCurrentIndex(target); // handler loads it and emits
    }
}

void PanelTabs::resetTabs(const QStringList& paths, int activeIndex)
{
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    m_stalePanels.clear();
    m_restoringTabs = true; // removals promote the next tab; do not load it
    while (m_tabs->count() > 0)
    {
        QWidget* widget = m_tabs->widget(0);
        m_tabs->removeTab(0);
        widget->deleteLater();
    }
    m_restoringTabs = false;
    restoreTabs(paths, activeIndex);
}

QStringList PanelTabs::tabPaths() const
{
    QStringList paths;
    paths.reserve(m_tabs->count());
    for (int index = 0; index < m_tabs->count(); ++index)
    {
        paths.append(tabPathAt(index));
    }
    return paths;
}

int PanelTabs::currentIndex() const
{
    return m_tabs->currentIndex();
}

int PanelTabs::tabCount() const
{
    return m_tabs->count();
}

void PanelTabs::navigateTo(const QString& path)
{
    PanelWidget* panel = currentPanel();
    if (panel == nullptr)
    {
        return;
    }
    const int index = currentIndex();
    if (isTabLocked(index))
    {
        const QString currentPath = panel->currentPath();
        // Re-navigating to the shown path is not a directory change:
        // never ask, never emit.
        if (QDir::cleanPath(currentPath).compare(QDir::cleanPath(path), Qt::CaseInsensitive) == 0)
        {
            return;
        }
        bool approved = false;
        if (m_lockedNavigationCallback)
        {
            approved = m_lockedNavigationCallback(index, currentPath, path);
        }
        if (!approved)
        {
            emit lockedNavigationRequested(index, currentPath, path);
            return; // hard lock: no callback, or the callback declined
        }
        // Approved: the confirmation unlocks the tab, then navigates.
        setTabLocked(index, false);
    }
    panel->navigateTo(path);
}

void PanelTabs::setLockedNavigationCallback(LockedNavigationCallback callback)
{
    m_lockedNavigationCallback = std::move(callback);
}

bool PanelTabs::hasLockedNavigationCallback() const
{
    return static_cast<bool>(m_lockedNavigationCallback);
}

void PanelTabs::refreshAll()
{
    for (PanelWidget* panel : panels())
    {
        panel->refresh();
    }
    m_stalePanels.clear(); // everything was just reloaded
}

void PanelTabs::refreshActive()
{
    PanelWidget* panel = currentPanel();
    if (panel == nullptr)
    {
        return;
    }
    m_stalePanels.remove(panel);
    panel->refresh();
}

void PanelTabs::markStale(bool includeActiveTab)
{
    PanelWidget* current = currentPanel();
    for (PanelWidget* panel : panels())
    {
        if (panel != current || includeActiveTab)
        {
            m_stalePanels.insert(panel);
        }
    }
}

void PanelTabs::activatePanel(PanelWidget* panel)
{
    if (panel == nullptr)
    {
        return;
    }
    const QString pendingPath = panel->property("fcPendingPath").toString();
    if (!pendingPath.isEmpty())
    {
        panel->setProperty("fcPendingPath", QString());
        m_stalePanels.remove(panel);
        // Apply the restored view mode before navigating: navigate() supports
        // Flat/Branch chosen at startup (it adopts the target as flat root), and
        // applying it after navigate() would race with the asynchronous read.
        const QVariant pendingMode = panel->property("fcPendingViewMode");
        if (pendingMode.isValid())
        {
            panel->setProperty("fcPendingViewMode", QVariant());
            panel->restoreViewMode(pendingMode.toInt());
        }
        panel->navigateTo(pendingPath);
        return;
    }
    if (m_stalePanels.remove(panel))
    {
        panel->refresh();
    }
}

void PanelTabs::setTabHeaderVisible(bool visible)
{
    if (m_tabs != nullptr && m_tabs->tabBar() != nullptr)
    {
        m_tabs->tabBar()->setVisible(visible);
        scheduleNewTabButtonPosition();
    }
}

void PanelTabs::setTabPinned(int index, bool pinned)
{
    QWidget* widget = (index >= 0 && index < m_tabs->count()) ? m_tabs->widget(index) : nullptr;
    if (widget != nullptr)
    {
        widget->setProperty("fcTabPinned", pinned);
        updateTabTitle(static_cast<PanelWidget*>(widget));
    }
}

void PanelTabs::setTabLocked(int index, bool locked)
{
    QWidget* widget = (index >= 0 && index < m_tabs->count()) ? m_tabs->widget(index) : nullptr;
    if (widget != nullptr)
    {
        widget->setProperty("fcTabLocked", locked);
        updateTabTitle(static_cast<PanelWidget*>(widget));
    }
}

bool PanelTabs::isTabPinned(int index) const
{
    PanelWidget* panel = (index >= 0 && index < m_tabs->count())
                             ? static_cast<PanelWidget*>(m_tabs->widget(index))
                             : nullptr;
    return panelProp(panel, "fcTabPinned");
}

bool PanelTabs::isTabLocked(int index) const
{
    PanelWidget* panel = (index >= 0 && index < m_tabs->count())
                             ? static_cast<PanelWidget*>(m_tabs->widget(index))
                             : nullptr;
    return panelProp(panel, "fcTabLocked");
}

void PanelTabs::setTabColor(int index, const QColor& color)
{
    QWidget* widget = (index >= 0 && index < m_tabs->count()) ? m_tabs->widget(index) : nullptr;
    if (widget != nullptr)
    {
        widget->setProperty("fcTabColor", color.isValid() ? color.name() : QString());
        // Mirror under the tab's stable id so the color survives by
        // identity, not only via the index-based session snapshot.
        storeTabDecoration(widget->property("fcTabId").toString(), "color",
                           color.isValid() ? color.name() : QString());
        updateTabTitle(static_cast<PanelWidget*>(widget));
    }
}

QColor PanelTabs::tabColor(int index) const
{
    if (index < 0 || index >= m_tabs->count())
    {
        return {};
    }
    return QColor(m_tabs->widget(index)->property("fcTabColor").toString());
}

void PanelTabs::setTabPrefix(int index, const QString& prefix)
{
    QWidget* widget = (index >= 0 && index < m_tabs->count()) ? m_tabs->widget(index) : nullptr;
    if (widget != nullptr)
    {
        const QString trimmed = prefix.trimmed();
        widget->setProperty("fcTabPrefix", trimmed);
        storeTabDecoration(widget->property("fcTabId").toString(), "prefix", trimmed);
        updateTabTitle(static_cast<PanelWidget*>(widget));
    }
}

QString PanelTabs::tabPrefix(int index) const
{
    if (index < 0 || index >= m_tabs->count())
    {
        return {};
    }
    return m_tabs->widget(index)->property("fcTabPrefix").toString();
}

QString PanelTabs::tabIdAt(int index) const
{
    if (index < 0 || index >= m_tabs->count())
    {
        return {};
    }
    return m_tabs->widget(index)->property("fcTabId").toString();
}

QList<TabGroupDef> PanelTabs::tabGroups()
{
    return loadTabGroups();
}

TabGroupDef PanelTabs::addTabGroup(const QString& name, const QColor& color)
{
    QList<TabGroupDef> groups = loadTabGroups();
    const QString trimmed = name.trimmed();
    for (const TabGroupDef& group : groups)
    {
        if (group.name.compare(trimmed, Qt::CaseInsensitive) == 0)
        {
            return group;
        }
    }
    TabGroupDef created{trimmed, color.isValid() ? color : QColor(QStringLiteral("#8a8f98"))};
    groups.append(created);
    saveTabGroups(groups);
    return created;
}

void PanelTabs::setTabGroup(int index, const QString& groupName)
{
    QWidget* widget = (index >= 0 && index < m_tabs->count()) ? m_tabs->widget(index) : nullptr;
    if (widget != nullptr)
    {
        widget->setProperty("fcTabGroup", groupName.trimmed());
        updateTabTitle(static_cast<PanelWidget*>(widget));
    }
}

QString PanelTabs::tabGroup(int index) const
{
    if (index < 0 || index >= m_tabs->count())
    {
        return {};
    }
    return m_tabs->widget(index)->property("fcTabGroup").toString();
}

QColor PanelTabs::effectiveTabColor(int index) const
{
    const QString group = tabGroup(index);
    if (!group.isEmpty())
    {
        if (const QColor groupColor = colorOfGroup(group); groupColor.isValid())
        {
            return groupColor;
        }
    }
    return tabColor(index);
}

QList<TabSessionState> PanelTabs::tabSessionStates() const
{
    QList<TabSessionState> states;
    states.reserve(tabCount());
    for (int index = 0; index < tabCount(); ++index)
    {
        TabSessionState state;
        state.path = tabPathAt(index);
        state.pinned = isTabPinned(index);
        state.locked = isTabLocked(index);
        const QColor color = tabColor(index);
        state.color = color.isValid() ? color.name() : QString();
        state.group = tabGroup(index);
        state.id = tabIdAt(index);
        state.prefix = tabPrefix(index);
        state.viewMode = panels().at(index)->currentViewMode();
        // A lazily restored tab carries its not-yet-applied view mode in a
        // property; persist that instead of the default the panel shows now.
        const QVariant pendingMode = panels().at(index)->property("fcPendingViewMode");
        if (pendingMode.isValid())
        {
            state.viewMode = pendingMode.toInt();
        }
        states.append(state);
    }
    return states;
}

void PanelTabs::applyTabSessionStates(const QList<TabSessionState>& states)
{
    if (states.size() != tabCount())
    {
        return;
    }
    // Validate every path before touching any tab, so a mismatch applies
    // nothing instead of half-applying state to the wrong tabs.
    for (int index = 0; index < states.size(); ++index)
    {
        const QString& path = states.at(index).path;
        if (!path.isEmpty() && path != tabPathAt(index))
        {
            return;
        }
    }
    if (states.isEmpty())
    {
        return; // nothing to apply (also avoids a spurious tabsChanged)
    }
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    // Property-only restore: the tabs already sit on their restored paths
    // and locked tabs must not be navigated anywhere.
    for (int index = 0; index < states.size(); ++index)
    {
        applyStateToTab(index, states.at(index), true);
    }
}

void PanelTabs::applyStateToTab(int index, const TabSessionState& state, bool restoreId)
{
    QWidget* widget = (index >= 0 && index < m_tabs->count()) ? m_tabs->widget(index) : nullptr;
    if (widget == nullptr)
    {
        return;
    }
    // Adopt the persisted stable id first, so the by-id Settings lookup
    // below (and the setters' write-back) use the restored identity.
    const QString restoredId = restoreId ? sanitizeTabId(state.id) : QString();
    if (!restoredId.isEmpty())
    {
        widget->setProperty("fcTabId", restoredId);
    }
    const QString id = widget->property("fcTabId").toString();

    QColor color = state.color.isEmpty() ? QColor() : QColor(state.color);
    if (!color.isValid())
    {
        color = QColor(storedTabDecoration(id, "color"));
    }
    QString prefix = state.prefix.trimmed();
    if (prefix.isEmpty())
    {
        prefix = storedTabDecoration(id, "prefix").trimmed();
    }

    // View mode before the lock: Flat/Branch entry inside setViewMode
    // must not be refused by a restored locked tab.
    if (state.viewMode >= 0)
    {
        if (auto* panel = qobject_cast<PanelWidget*>(widget))
        {
            const bool needsDirectory =
                state.viewMode == static_cast<int>(PanelWidget::FlatMode)
                || state.viewMode == static_cast<int>(PanelWidget::BranchMode);
            if (needsDirectory && !panel->property("fcPendingPath").toString().isEmpty())
            {
                // Lazily restored tab: entering Flat/Branch now would build a
                // flat view with no root. activatePanel() applies it after the
                // deferred load instead.
                panel->setProperty("fcPendingViewMode", state.viewMode);
            }
            else
            {
                panel->restoreViewMode(state.viewMode);
            }
        }
    }
    setTabPinned(index, state.pinned);
    setTabLocked(index, state.locked);
    setTabColor(index, color);
    setTabGroup(index, state.group);
    setTabPrefix(index, prefix);
}

QString PanelTabs::serializeTabStates(const QList<TabSessionState>& states)
{
    QJsonArray array;
    for (const TabSessionState& state : states)
    {
        QJsonObject object;
        object.insert(QStringLiteral("path"), state.path);
        if (state.pinned)
        {
            object.insert(QStringLiteral("pinned"), true);
        }
        if (state.locked)
        {
            object.insert(QStringLiteral("locked"), true);
        }
        if (!state.color.isEmpty())
        {
            object.insert(QStringLiteral("color"), state.color);
        }
        if (!state.group.isEmpty())
        {
            object.insert(QStringLiteral("group"), state.group);
        }
        if (!state.id.isEmpty())
        {
            object.insert(QStringLiteral("id"), state.id);
        }
        if (!state.prefix.isEmpty())
        {
            object.insert(QStringLiteral("prefix"), state.prefix);
        }
        if (state.viewMode >= 0)
        {
            object.insert(QStringLiteral("viewMode"), qBound(0, state.viewMode, 10));
        }
        array.append(object);
    }
    return QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact));
}

QList<TabSessionState> PanelTabs::deserializeTabStates(const QStringView& text)
{
    QList<TabSessionState> states;
    if (text.isEmpty())
    {
        return states;
    }
    const QJsonDocument document = QJsonDocument::fromJson(text.toString().toUtf8());
    if (!document.isArray())
    {
        return states;
    }
    for (const QJsonValue& value : document.array())
    {
        const QJsonObject object = value.toObject();
        TabSessionState state;
        state.path = object.value(QStringLiteral("path")).toString();
        state.pinned = object.value(QStringLiteral("pinned")).toBool();
        state.locked = object.value(QStringLiteral("locked")).toBool();
        state.color = object.value(QStringLiteral("color")).toString();
        state.group = object.value(QStringLiteral("group")).toString();
        state.id = object.value(QStringLiteral("id")).toString();
        state.prefix = object.value(QStringLiteral("prefix")).toString();
        const QJsonValue viewModeValue = object.value(QStringLiteral("viewMode"));
        state.viewMode = viewModeValue.isDouble() ? qBound(0, viewModeValue.toInt(), 10) : -1;
        states.append(state);
    }
    return states;
}

QString PanelTabs::detachTab(int index)
{
    if (m_tabs->count() <= 1 || index < 0 || index >= m_tabs->count())
    {
        return {};
    }
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    // Snapshot before removal so the WithState signal carries the tab's
    // full decoration; detach is a move, so nothing goes on the
    // closed-tab stack and the pinned guard does not apply.
    const TabSessionState state = tabSessionStates().at(index);
    QWidget* widget = m_tabs->widget(index);
    const QString path = tabPathAt(index);
    m_stalePanels.remove(static_cast<PanelWidget*>(widget));
    m_tabs->removeTab(index);
    widget->deleteLater();
    emit detachTabRequested(path);
    emit detachTabRequestedWithState(path, state);
    return path;
}

PanelWidget* PanelTabs::duplicateTab(int index)
{
    if (index < 0 || index >= m_tabs->count())
    {
        return nullptr;
    }
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    const TabSessionState source = tabSessionStates().at(index);
    // createTab navigates the fresh (unlocked) panel to the source path;
    // applying the snapshot afterwards re-locks/re-pins/re-colors the
    // copy without a second navigation. restoreId=false: the copy gets
    // its own stable id and its decoration is stored under it.
    PanelWidget* panel = createTab(source.path, index + 1);
    const int newIndex = m_tabs->indexOf(panel);
    if (newIndex >= 0)
    {
        applyStateToTab(newIndex, source, false);
    }
    return panel;
}

void PanelTabs::closeTab(int index)
{
    closeTabInternal(index, true);
}

int PanelTabs::closeAllTabsExcept(int index)
{
    if (index < 0 || index >= m_tabs->count())
    {
        return 0;
    }
    PanelWidget* keep = qobject_cast<PanelWidget*>(m_tabs->widget(index));
    if (keep == nullptr)
    {
        return 0;
    }
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    int closed = 0;
    // Descending order: closing a tab never shifts the indices still to
    // visit, and recording in this order means repeated reopenClosedTab()
    // calls bring the tabs back in their original left-to-right order.
    // Pinned tabs are skipped by closeTabInternal's guard.
    for (int i = m_tabs->count() - 1; i >= 0; --i)
    {
        if (i == index)
        {
            continue;
        }
        const int before = m_tabs->count();
        closeTabInternal(i, true);
        if (m_tabs->count() < before)
        {
            ++closed;
        }
    }
    const int keepIndex = m_tabs->indexOf(keep);
    if (keepIndex >= 0)
    {
        m_tabs->setCurrentIndex(keepIndex);
    }
    return closed;
}

int PanelTabs::closeAllTabsExceptCurrent()
{
    return closeAllTabsExcept(currentIndex());
}

void PanelTabs::closeTabInternal(int index, bool recordClosed)
{
    if (m_tabs->count() <= 1 || index < 0 || index >= m_tabs->count())
    {
        return; // always keep one tab
    }
    if (isTabPinned(index))
    {
        return; // pinned tabs survive closing (unlock by unpinning first)
    }
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    QWidget* widget = m_tabs->widget(index);
    if (recordClosed)
    {
        // Full snapshot, not just the path: reopening restores the
        // pin/lock/color/group/prefix and the stable id as well.
        m_closedTabs.append(tabSessionStates().at(index));
        while (m_closedTabs.size() > 20)
        {
            m_closedTabs.removeFirst();
        }
    }
    m_tabs->removeTab(index);
    m_stalePanels.remove(static_cast<PanelWidget*>(widget));
    widget->deleteLater();
}

bool PanelTabs::reopenClosedTab()
{
    if (m_closedTabs.isEmpty())
    {
        return false;
    }
    const TabSessionState state = m_closedTabs.takeLast();
    if (state.path.isEmpty())
    {
        return false;
    }
    beginTabsMutation();
    const auto tabsMutation = qScopeGuard([this] { finishTabsMutation(); });
    PanelWidget* panel = addTab(state.path);
    const int index = m_tabs->indexOf(panel);
    if (index >= 0)
    {
        applyStateToTab(index, state, true);
    }
    return true;
}

bool PanelTabs::hasClosedTabs() const
{
    return !m_closedTabs.isEmpty();
}

void PanelTabs::updateTabTitle(PanelWidget* panel)
{
    if (m_tabs == nullptr || panel == nullptr)
    {
        return;
    }
    const int index = m_tabs->indexOf(panel);
    if (index < 0)
    {
        return;
    }
    QString path = panel->currentPath();
    if (path.isEmpty())
    {
        path = panel->property("fcPendingPath").toString(); // lazy tab not loaded yet
    }
    QString title;
    {
        VirtualFolderKind kind;
        QString name;
        if (parseVirtualFolderPath(path, kind, name))
        {
            title = kind == VirtualFolderKind::RecycleBin ? tr("Recycle Bin") : name;
        }
    }
    if (title.isEmpty())
    {
        title = QFileInfo(path).fileName();
    }
    if (title.isEmpty())
    {
        title = QDir::toNativeSeparators(path);
    }
    // The prefix is painted as a chip by PanelTabBar, not baked into the title.
    const bool titleChanged = m_tabs->tabText(index) != title;
    // Called unconditionally: setTabText() also re-measures the tab, which
    // picks up prefix/dot/pin/lock changes for the custom-painted strip.
    m_tabs->setTabText(index, title);
    m_tabs->setTabToolTip(index, QDir::toNativeSeparators(path));
    m_tabs->tabBar()->update();
    if (titleChanged)
    {
        notifyTabsChanged();
    }
}

void PanelTabs::beginTabsMutation()
{
    ++m_tabsChangeDepth;
}

void PanelTabs::finishTabsMutation()
{
    if (m_tabsChangeDepth > 0)
    {
        --m_tabsChangeDepth;
    }
    if (m_tabsChangeDepth == 0 && m_tabs != nullptr)
    {
        emit tabsChanged();
    }
}

void PanelTabs::notifyTabsChanged()
{
    if (m_tabsChangeDepth == 0 && m_tabs != nullptr)
    {
        emit tabsChanged();
    }
}

} // namespace fc
