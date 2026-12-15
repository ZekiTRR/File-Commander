// WIN32_LEAN_AND_MEAN / NOMINMAX must be set before windows.h (included
// below, Windows only) so its macros cannot clash with the Qt and STL headers.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "fcui/DialogTabBarOverlay.h"

#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPoint>
#include <QRect>
#include <QShowEvent>
#include <QToolTip>
#include <QWheelEvent>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace fc {
namespace {

constexpr int kHorizontalPadding = 6;
constexpr int kVerticalMargin = 4;
constexpr int kMinTabWidth = 70;
constexpr int kMaxTabWidth = 240;
constexpr int kTabTextPadding = 12;
constexpr int kTabGap = 2;
constexpr int kWheelScrollStep = 60;
constexpr qreal kTabCornerRadius = 4.0;

QColor blendColors(const QColor& foreground, const QColor& background, qreal foregroundRatio)
{
    const qreal ratio = qBound(0.0, foregroundRatio, 1.0);
    const auto mix = [ratio](int front, int back) {
        return static_cast<int>(front * ratio + back * (1.0 - ratio) + 0.5);
    };
    return QColor(mix(foreground.red(), background.red()), mix(foreground.green(), background.green()),
                  mix(foreground.blue(), background.blue()));
}

bool sameTabEntry(const DialogTabEntry& first, const DialogTabEntry& second)
{
    return first.title == second.title && first.path == second.path && first.active == second.active;
}

bool sameTabs(const QList<DialogTabEntry>& first, const QList<DialogTabEntry>& second)
{
    if (first.size() != second.size())
    {
        return false;
    }
    for (qsizetype index = 0; index < first.size(); ++index)
    {
        if (!sameTabEntry(first.at(index), second.at(index)))
        {
            return false;
        }
    }
    return true;
}

} // namespace

DialogTabBarOverlay::DialogTabBarOverlay(QWidget* parent)
    : QWidget(parent)
{
    setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setAttribute(Qt::WA_NativeWindow, true);
    setFocusPolicy(Qt::NoFocus);
    setMouseTracking(true);
}

void DialogTabBarOverlay::setTabs(const QList<DialogTabEntry>& tabs)
{
    if (sameTabs(m_tabs, tabs))
    {
        return; // keep hover and scroll position on unchanged refreshes
    }
    m_tabs = tabs;
    m_pressedIndex = -1;
    if (m_hoverIndex < 0 || m_hoverIndex >= static_cast<int>(m_tabs.size()))
    {
        m_hoverIndex = -1;
        QToolTip::hideText();
    }
    clampScrollOffset();
    update();
}

QList<DialogTabEntry> DialogTabBarOverlay::tabs() const
{
    return m_tabs;
}

void DialogTabBarOverlay::applyNativeWindowStyles()
{
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(winId());
    if (hwnd == nullptr)
    {
        return;
    }
    DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
    style |= static_cast<DWORD>(WS_POPUP);
    style &= ~static_cast<DWORD>(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX
                                 | WS_CHILD);
    SetWindowLongPtrW(hwnd, GWL_STYLE, static_cast<LONG_PTR>(style));

    DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
    exStyle |= static_cast<DWORD>(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE);
    exStyle &= ~static_cast<DWORD>(WS_EX_APPWINDOW | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, static_cast<LONG_PTR>(exStyle));

    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
#endif
}

QString DialogTabBarOverlay::displayTitle(const DialogTabEntry& entry) const
{
    if (!entry.title.isEmpty())
    {
        return entry.title;
    }
    if (!entry.path.isEmpty())
    {
        const QString name = QFileInfo(entry.path).fileName();
        return name.isEmpty() ? QDir::toNativeSeparators(entry.path) : name;
    }
    return {};
}

int DialogTabBarOverlay::tabWidthFor(const DialogTabEntry& entry) const
{
    const int textWidth = fontMetrics().horizontalAdvance(displayTitle(entry));
    return qBound(kMinTabWidth, textWidth + 2 * kTabTextPadding, kMaxTabWidth);
}

int DialogTabBarOverlay::totalTabsWidth() const
{
    if (m_tabs.isEmpty())
    {
        return 0;
    }
    int total = 2 * kHorizontalPadding;
    for (const DialogTabEntry& entry : m_tabs)
    {
        total += tabWidthFor(entry);
    }
    total += static_cast<int>(m_tabs.size() - 1) * kTabGap;
    return total;
}

int DialogTabBarOverlay::maxScrollOffset() const
{
    return qMax(0, totalTabsWidth() - width());
}

void DialogTabBarOverlay::clampScrollOffset()
{
    m_scrollOffset = qBound(0, m_scrollOffset, maxScrollOffset());
}

int DialogTabBarOverlay::tabIndexAt(const QPoint& position) const
{
    const int itemHeight = height() - 2 * kVerticalMargin;
    if (itemHeight <= 0 || position.y() < kVerticalMargin || position.y() >= height() - kVerticalMargin)
    {
        return -1;
    }
    int x = kHorizontalPadding - m_scrollOffset;
    for (int index = 0; index < static_cast<int>(m_tabs.size()); ++index)
    {
        const int tabWidth = tabWidthFor(m_tabs.at(index));
        if (position.x() >= x && position.x() < x + tabWidth)
        {
            return index;
        }
        x += tabWidth + kTabGap;
    }
    return -1;
}

void DialogTabBarOverlay::updateHover(const QPoint& position, bool showTooltip)
{
    const int index = tabIndexAt(position);
    if (index == m_hoverIndex)
    {
        return;
    }
    m_hoverIndex = index;
    update();
    if (m_hoverIndex < 0)
    {
        QToolTip::hideText();
        return;
    }
    if (showTooltip)
    {
        const DialogTabEntry& entry = m_tabs.at(m_hoverIndex);
        if (!entry.path.isEmpty())
        {
            QToolTip::showText(mapToGlobal(position), QDir::toNativeSeparators(entry.path), this);
        }
    }
}

void DialogTabBarOverlay::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event);
    if (width() <= 0 || height() <= 0)
    {
        return;
    }
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QPalette pal = palette();
    const QColor background = pal.color(QPalette::Window);
    painter.fillRect(rect(), background);
    const QColor borderColor = blendColors(pal.color(QPalette::WindowText), background, 0.35);
    painter.setPen(QPen(borderColor, 1));
    painter.drawLine(0, 0, width() - 1, 0);

    if (m_tabs.isEmpty())
    {
        return;
    }
    clampScrollOffset();
    const int itemHeight = height() - 2 * kVerticalMargin;
    if (itemHeight <= 0)
    {
        return;
    }

    const QColor highlight = pal.color(QPalette::Highlight);
    const QColor highlightText = pal.color(QPalette::HighlightedText);
    const QColor normalText = pal.color(QPalette::WindowText);
    const QFontMetrics metrics = fontMetrics();
    int x = kHorizontalPadding - m_scrollOffset;
    for (int index = 0; index < static_cast<int>(m_tabs.size()); ++index)
    {
        const DialogTabEntry& entry = m_tabs.at(index);
        const int tabWidth = tabWidthFor(entry);
        const QRect itemRect(x, kVerticalMargin, tabWidth, itemHeight);
        x += tabWidth + kTabGap;
        if (itemRect.right() < 0 || itemRect.left() >= width())
        {
            continue; // scrolled out of view
        }

        const bool active = entry.active;
        const bool hovered = index == m_hoverIndex;
        const bool pressed = index == m_pressedIndex;
        QColor fill;
        if (active)
        {
            fill = pressed ? blendColors(highlight, background, 0.8) : highlight;
        }
        else if (pressed)
        {
            fill = blendColors(highlight, background, 0.30);
        }
        else if (hovered)
        {
            fill = blendColors(highlight, background, 0.16);
        }
        if (fill.isValid())
        {
            painter.setPen(Qt::NoPen);
            painter.setBrush(fill);
            painter.drawRoundedRect(QRectF(itemRect).adjusted(0.5, 0.5, -0.5, -0.5), kTabCornerRadius,
                                    kTabCornerRadius);
        }

        const QString title = displayTitle(entry);
        if (!title.isEmpty())
        {
            const QString elided =
                metrics.elidedText(title, Qt::ElideRight, qMax(0, tabWidth - 2 * kTabTextPadding));
            painter.setPen(active ? highlightText : normalText);
            painter.setBrush(Qt::NoBrush);
            painter.drawText(itemRect.adjusted(kTabTextPadding, 0, -kTabTextPadding, 0), Qt::AlignCenter,
                             elided);
        }
    }
}

void DialogTabBarOverlay::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
    {
        m_pressedIndex = tabIndexAt(event->position().toPoint());
        update();
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void DialogTabBarOverlay::mouseMoveEvent(QMouseEvent* event)
{
    updateHover(event->position().toPoint(), true);
    event->accept();
}

void DialogTabBarOverlay::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
    {
        const int pressed = m_pressedIndex;
        const int releaseIndex = tabIndexAt(event->position().toPoint());
        m_pressedIndex = -1;
        const bool activated =
            pressed >= 0 && pressed == releaseIndex && pressed < static_cast<int>(m_tabs.size());
        if (activated)
        {
            const QString path = m_tabs.at(pressed).path;
            update();
            event->accept();
            emit tabActivated(path);
            return;
        }
        update();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void DialogTabBarOverlay::wheelEvent(QWheelEvent* event)
{
    int delta = event->angleDelta().x();
    if (delta == 0)
    {
        delta = event->angleDelta().y();
    }
    int pixels = 0;
    if (delta != 0)
    {
        const int notches = delta / 120;
        const int steps = notches != 0 ? notches : (delta > 0 ? 1 : -1);
        pixels = -steps * kWheelScrollStep;
    }
    else if (!event->pixelDelta().isNull())
    {
        const QPoint pixelDelta = event->pixelDelta();
        const int horizontal = pixelDelta.x() != 0 ? pixelDelta.x() : pixelDelta.y();
        pixels = -horizontal;
    }
    if (pixels != 0)
    {
        const int before = m_scrollOffset;
        m_scrollOffset = qBound(0, m_scrollOffset + pixels, maxScrollOffset());
        if (m_scrollOffset != before)
        {
            update();
        }
    }
    event->accept(); // do not let the wheel leak to the dialog or move focus
}

void DialogTabBarOverlay::leaveEvent(QEvent* event)
{
    QToolTip::hideText();
    if (m_hoverIndex != -1)
    {
        m_hoverIndex = -1;
        update();
    }
    QWidget::leaveEvent(event);
}

void DialogTabBarOverlay::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    applyNativeWindowStyles();
}

bool DialogTabBarOverlay::nativeEvent(const QByteArray& eventType, void* message, qintptr* result)
{
#ifdef Q_OS_WIN
    if ((eventType == QByteArrayLiteral("windows_generic_MSG")
         || eventType == QByteArrayLiteral("windows_dispatcher_MSG"))
        && message != nullptr)
    {
        const auto* msg = static_cast<const MSG*>(message);
        if (msg->message == WM_MOUSEACTIVATE)
        {
            if (result != nullptr)
            {
                *result = MA_NOACTIVATE;
            }
            return true; // clicking the panel must not activate it / deactivate the dialog
        }
    }
#endif
    return QWidget::nativeEvent(eventType, message, result);
}

} // namespace fc
