#include "fcui/UiStyle.h"

#include "fcui/Formatting.h"

#include <QApplication>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPalette>
#include <QPushButton>
#include <QStyle>

#include <algorithm>
#include <cmath>

namespace fc::uistyle {
namespace {

QString cssColor(const QColor& color)
{
    if (color.alpha() < 255)
    {
        return QStringLiteral("rgba(%1, %2, %3, %4)")
            .arg(color.red())
            .arg(color.green())
            .arg(color.blue())
            .arg(QString::number(color.alphaF(), 'f', 3));
    }
    return color.name(QColor::HexRgb);
}

QColor readableAccentText(const QColor& accent)
{
    const auto linear = [](double channel) {
        return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
    };
    const double luminance = 0.2126 * linear(accent.redF()) + 0.7152 * linear(accent.greenF())
                             + 0.0722 * linear(accent.blueF());
    return luminance > 0.36 ? QColor(8, 19, 31) : QColor(Qt::white);
}

} // namespace

QColor mix(const QColor& a, const QColor& b, int percentA)
{
    const int pa = std::clamp(percentA, 0, 100);
    const int pb = 100 - pa;
    return QColor((a.red() * pa + b.red() * pb) / 100, (a.green() * pa + b.green() * pb) / 100,
                  (a.blue() * pa + b.blue() * pb) / 100);
}

QColor withAlpha(const QColor& color, int alpha)
{
    QColor result = color;
    result.setAlpha(std::clamp(alpha, 0, 255));
    return result;
}

Tokens tokens()
{
    Tokens t;
    const QPalette pal = QApplication::palette();
    QColor base = pal.color(QPalette::Active, QPalette::Base);
    QColor window = pal.color(QPalette::Active, QPalette::Window);
    QColor text = pal.color(QPalette::Active, QPalette::WindowText);
    if (!base.isValid())
    {
        base = QColor(QStringLiteral("#232323"));
    }
    if (!window.isValid())
    {
        window = base;
    }
    if (!text.isValid())
    {
        text = base.lightness() < 128 ? QColor(QStringLiteral("#dcdcdc")) : QColor(QStringLiteral("#1c2025"));
    }
    t.dark = base.lightness() < 128;

    if (t.dark)
    {
        t.app = window;
        t.chrome = mix(window, base, 15);
        t.surface = mix(window, base, 30);
        t.sunken = mix(base, Qt::black, 66);
        t.raised = mix(base, text, 95);
        t.hover = mix(base, text, 89);
        t.line = mix(base, text, 83);
        t.lineSoft = mix(base, text, 92);
        t.text = text;
        t.text2 = mix(text, base, 70);
        t.text3 = mix(text, base, 46);
    }
    else
    {
        t.app = window;
        t.chrome = mix(window, base, 45);
        t.surface = base;
        t.sunken = mix(window, base, 55);
        t.raised = mix(base, text, 96);
        t.hover = mix(base, text, 91);
        t.line = mix(base, text, 82);
        t.lineSoft = mix(base, text, 92);
        t.text = text;
        t.text2 = mix(text, base, 65);
        t.text3 = mix(text, base, 45);
    }

    QColor accent = pal.color(QPalette::Active, QPalette::Highlight);
    if (!accent.isValid())
    {
        accent = t.dark ? QColor(QStringLiteral("#4c9df0")) : QColor(QStringLiteral("#1f6feb"));
    }
    accent.setAlpha(255);
    t.accent = accent;
    t.accentHover = t.dark ? mix(accent, Qt::white, 85) : mix(accent, Qt::black, 88);
    t.accentSoft = withAlpha(accent, t.dark ? 40 : 28);
    QColor onAccent = pal.color(QPalette::Active, QPalette::HighlightedText);
    if (!onAccent.isValid() || onAccent.alpha() != 255)
    {
        onAccent = readableAccentText(accent);
    }
    t.onAccent = onAccent;

    t.selection = mix(base, accent, t.dark ? 74 : 78);
    t.selectionText = t.text;

    t.danger = errorTextColor();
    t.dangerSoft = withAlpha(t.danger, 36);
    t.ok = t.dark ? QColor(QStringLiteral("#52b788")) : QColor(QStringLiteral("#2f8f5b"));
    t.warn = t.dark ? QColor(QStringLiteral("#d9a441")) : QColor(QStringLiteral("#a9741a"));
    t.warnSoft = withAlpha(t.warn, 38);

    t.codeBg = t.dark ? mix(base, Qt::black, 62) : mix(window, base, 40);
    if (t.dark)
    {
        t.kw = QColor(QStringLiteral("#c792ea"));
        t.str = QColor(QStringLiteral("#9fd3a2"));
        t.num = QColor(QStringLiteral("#f0b170"));
        t.com = QColor(QStringLiteral("#7f8a96"));
        t.fn = QColor(QStringLiteral("#7cc7ff"));
        t.folder = QColor(QStringLiteral("#dcb25c"));
    }
    else
    {
        t.kw = QColor(QStringLiteral("#8b3fc4"));
        t.str = QColor(QStringLiteral("#2c7a3f"));
        t.num = QColor(QStringLiteral("#b25a00"));
        t.com = QColor(QStringLiteral("#7a8490"));
        t.fn = QColor(QStringLiteral("#0b63c4"));
        t.folder = QColor(QStringLiteral("#d9a441"));
    }
    return t;
}

QString dialogStyleSheet()
{
    const Tokens t = tokens();
    const QString sheet = QStringLiteral(R"(
QDialog { background-color: %SURFACE%; }
QLabel { background: transparent; color: %TEXT%; }
QLabel[role="title"] { color: %TEXT%; }
QLabel[role="sub"] { color: %TEXT2%; }
QLabel[role="section"] { color: %TEXT3%; }
QLabel[role="field"] { color: %TEXT2%; }
QLabel[role="hint"] { color: %TEXT3%; }
QLabel[role="error"] { color: %DANGER%; }
QLabel[role="value"] { color: %TEXT%; }

QPushButton {
    background-color: %RAISED%; color: %TEXT%; border: 1px solid %LINE%;
    border-radius: 5px; padding: 4px 13px; min-height: 20px;
}
QPushButton:hover { background-color: %HOVER%; }
QPushButton:pressed { background-color: %SUNKEN%; }
QPushButton:focus { border-color: %ACCENT%; }
QPushButton:disabled { color: %TEXT3%; background-color: %SURFACE%; border-color: %LINESOFT%; }
QPushButton[kind="primary"] { background-color: %ACCENT%; border-color: %ACCENT%; color: %ONACCENT%; font-weight: 500; }
QPushButton[kind="primary"]:hover { background-color: %ACCENTHOVER%; border-color: %ACCENTHOVER%; }
QPushButton[kind="primary"]:disabled { background-color: %RAISED%; border-color: %LINESOFT%; color: %TEXT3%; }
QPushButton[kind="danger"] { background-color: %DANGER%; border-color: %DANGER%; color: #ffffff; font-weight: 500; }
QPushButton[kind="danger"]:hover { background-color: %DANGERHOVER%; border-color: %DANGERHOVER%; }
QPushButton[kind="ghost"] { background-color: transparent; border-color: transparent; color: %TEXT2%; padding: 4px 9px; }
QPushButton[kind="ghost"]:hover { background-color: %RAISED%; color: %TEXT%; }
QPushButton[kind="ghost"]:disabled { color: %TEXT3%; background-color: transparent; }
QPushButton[kind="soft"] { background-color: %ACCENTSOFT%; border-color: transparent; color: %ACCENT%; }
QPushButton[kind="soft"]:hover { background-color: %ACCENTSOFTHOVER%; }
QPushButton[kind="soft"]:disabled { background-color: %RAISED%; color: %TEXT3%; }
QPushButton[kind="segButton"] {
    background-color: transparent; border: 1px solid transparent; border-radius: 4px;
    color: %TEXT2%; padding: 2px 10px; min-height: 20px;
}
QPushButton[kind="segButton"]:hover { color: %TEXT%; }
QPushButton[kind="segButton"]:checked { background-color: %ACCENTSOFT%; color: %ACCENT%; border-color: transparent; font-weight: 500; }
QPushButton[kind="segButton"]:disabled { color: %TEXT3%; }
QWidget[seg="true"] { background-color: %SUNKEN%; border: 1px solid %LINE%; border-radius: 6px; }

QToolButton {
    background-color: %RAISED%; color: %TEXT%; border: 1px solid %LINE%;
    border-radius: 5px; padding: 3px 8px;
}
QToolButton:hover { background-color: %HOVER%; }
QToolButton:pressed { background-color: %SUNKEN%; }
QToolButton:disabled { color: %TEXT3%; background-color: %SURFACE%; border-color: %LINESOFT%; }
QToolButton::menu-indicator { image: none; width: 0px; }

QLineEdit, QPlainTextEdit, QTextEdit, QSpinBox, QDoubleSpinBox, QComboBox, QKeySequenceEdit {
    background-color: %SUNKEN%; color: %TEXT%; border: 1px solid %LINE%;
    border-radius: 5px; padding: 3px 8px;
    selection-background-color: %ACCENT%; selection-color: %ONACCENT%;
}
QLineEdit { min-height: 22px; }
QComboBox { min-height: 22px; }
QSpinBox, QDoubleSpinBox, QKeySequenceEdit { min-height: 22px; }
QLineEdit:hover, QPlainTextEdit:hover, QSpinBox:hover, QDoubleSpinBox:hover, QComboBox:hover, QKeySequenceEdit:hover { border-color: %TEXT3%; }
QLineEdit:focus, QPlainTextEdit:focus, QTextEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus, QComboBox:focus, QKeySequenceEdit:focus { border-color: %ACCENT%; }
QLineEdit:disabled, QPlainTextEdit:disabled, QSpinBox:disabled, QComboBox:disabled, QKeySequenceEdit:disabled { color: %TEXT3%; background-color: %RAISED%; }
QComboBox::drop-down { border: none; width: 20px; }
QComboBox QAbstractItemView {
    background-color: %SURFACE%; color: %TEXT%; border: 1px solid %LINE%;
    outline: none; selection-background-color: %SELECTION%; selection-color: %SELECTIONTEXT%;
}
QSpinBox::up-button, QSpinBox::down-button, QDoubleSpinBox::up-button, QDoubleSpinBox::down-button {
    width: 16px; border: none; background: transparent;
}

QListWidget, QTableWidget, QTreeWidget, QListView, QTableView {
    background-color: %SUNKEN%; alternate-background-color: %ALTERNATE%; color: %TEXT%;
    border: 1px solid %LINE%; border-radius: 6px; outline: none;
}
QListWidget::item { padding: 5px 7px; border-radius: 4px; }
QListWidget::item:hover { background-color: %RAISED%; }
QListWidget::item:selected { background-color: %SELECTION%; color: %SELECTIONTEXT%; }
QListWidget[fcColumnBrowser="true"] {
    background-color: %SUNKEN%; color: %TEXT%; border: none;
    border-right: 1px solid %LINESOFT%; border-radius: 0px; padding: 0px; outline: none;
}
QListWidget[fcColumnBrowser="true"]::item { padding: 2px 4px; border-radius: 0px; }
QListWidget[fcColumnBrowser="true"]::item:hover { background-color: %RAISED%; }
QListWidget[fcColumnBrowser="true"]::item:selected { background-color: %SELECTION%; color: %SELECTIONTEXT%; }
QTableWidget { gridline-color: %LINESOFT%; }
QTableWidget::item { padding: 2px 8px; border: none; }
QTableWidget::item:hover { background-color: %RAISED%; }
QTableWidget::item:selected { background-color: %SELECTION%; color: %SELECTIONTEXT%; }
QHeaderView { background-color: transparent; }
QHeaderView::section {
    background-color: %RAISED%; color: %TEXT2%; border: none;
    border-bottom: 1px solid %LINE%; padding: 4px 8px;
}
QTableCornerButton::section { background-color: %RAISED%; border: none; border-bottom: 1px solid %LINE%; }

QScrollBar:vertical { background: transparent; width: 10px; margin: 2px; }
QScrollBar::handle:vertical { background: %LINE%; border-radius: 3px; min-height: 24px; }
QScrollBar::handle:vertical:hover { background: %TEXT3%; }
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
QScrollBar:horizontal { background: transparent; height: 10px; margin: 2px; }
QScrollBar::handle:horizontal { background: %LINE%; border-radius: 3px; min-width: 24px; }
QScrollBar::handle:horizontal:hover { background: %TEXT3%; }
QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0; }
QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: transparent; }

QGroupBox {
    border: 1px solid %LINESOFT%; border-radius: 6px; margin-top: 9px;
    padding-top: 10px; color: %TEXT2%;
}
QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px; color: %TEXT2%; }

QCheckBox { color: %TEXT%; spacing: 8px; }
QMenu { background-color: %SURFACE%; border: 1px solid %LINE%; padding: 4px; }
QMenu::item { padding: 5px 18px 5px 10px; border-radius: 4px; background: transparent; color: %TEXT%; }
QMenu::item:selected { background-color: %RAISED%; }
QMenu::separator { height: 1px; background: %LINESOFT%; margin: 4px 6px; }
QToolTip { background-color: %SURFACE%; color: %TEXT%; border: 1px solid %LINE%; padding: 3px 6px; }
QSplitter::handle { background: %LINESOFT%; }
QDialogButtonBox QPushButton { min-width: 76px; }
)");
    QString result = sheet;
    const QList<QPair<QString, QColor>> values = {
        {QStringLiteral("%SURFACE%"), t.surface},
        {QStringLiteral("%TEXT%"), t.text},
        {QStringLiteral("%TEXT2%"), t.text2},
        {QStringLiteral("%TEXT3%"), t.text3},
        {QStringLiteral("%RAISED%"), t.raised},
        {QStringLiteral("%HOVER%"), t.hover},
        {QStringLiteral("%SUNKEN%"), t.sunken},
        {QStringLiteral("%LINE%"), t.line},
        {QStringLiteral("%LINESOFT%"), t.lineSoft},
        {QStringLiteral("%ACCENT%"), t.accent},
        {QStringLiteral("%ACCENTHOVER%"), t.accentHover},
        {QStringLiteral("%ACCENTSOFT%"), t.accentSoft},
        {QStringLiteral("%ACCENTSOFTHOVER%"), withAlpha(t.accent, t.dark ? 64 : 46)},
        {QStringLiteral("%ONACCENT%"), t.onAccent},
        {QStringLiteral("%SELECTION%"), t.selection},
        {QStringLiteral("%SELECTIONTEXT%"), t.selectionText},
        {QStringLiteral("%ALTERNATE%"), mix(t.sunken, t.text, 97)},
        {QStringLiteral("%DANGER%"), t.danger},
        {QStringLiteral("%DANGERHOVER%"), t.dark ? mix(t.danger, Qt::white, 88) : mix(t.danger, Qt::black, 90)},
    };
    for (const auto& [token, color] : values)
    {
        result.replace(token, cssColor(color));
    }
    return result;
}

void applyStyle(QWidget* root)
{
    if (root != nullptr)
    {
        root->setStyleSheet(dialogStyleSheet());
    }
}

void setRole(QWidget* widget, const char* role)
{
    if (widget == nullptr)
    {
        return;
    }
    widget->setProperty("role", QString::fromLatin1(role));
    if (widget->style() != nullptr)
    {
        widget->style()->unpolish(widget);
        widget->style()->polish(widget);
    }
}

void setKind(QWidget* widget, const char* kind)
{
    if (widget == nullptr)
    {
        return;
    }
    widget->setProperty("kind", QString::fromLatin1(kind));
    if (widget->style() != nullptr)
    {
        widget->style()->unpolish(widget);
        widget->style()->polish(widget);
    }
}

void applyLabelFont(QLabel* label, const char* role)
{
    if (label == nullptr)
    {
        return;
    }
    QFont f = QApplication::font();
    const QString r = QString::fromLatin1(role);
    if (r == QStringLiteral("title"))
    {
        f.setPointSizeF(f.pointSizeF() + 2.0);
        f.setWeight(QFont::Medium);
    }
    else if (r == QStringLiteral("section"))
    {
        f.setPointSizeF(std::max(7.0, f.pointSizeF() - 1.0));
        f.setWeight(QFont::Medium);
        f.setLetterSpacing(QFont::PercentageSpacing, 106);
    }
    else if (r == QStringLiteral("sub") || r == QStringLiteral("field") || r == QStringLiteral("hint")
             || r == QStringLiteral("error"))
    {
        f.setPointSizeF(std::max(7.0, f.pointSizeF() - 1.0));
    }
    label->setFont(f);
}

QLabel* makeLabel(const QString& text, const char* role, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    setRole(label, role);
    applyLabelFont(label, role);
    return label;
}

QPushButton* makeButton(const QString& text, const char* kind, QWidget* parent)
{
    auto* button = new QPushButton(text, parent);
    if (kind != nullptr && *kind != '\0')
    {
        setKind(button, kind);
    }
    return button;
}

SegmentedControl::SegmentedControl(QWidget* parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_StyledBackground, true);
    setProperty("seg", true);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->setSpacing(2);
}

void SegmentedControl::addOption(const QString& text, const QVariant& data)
{
    auto* layout = qobject_cast<QHBoxLayout*>(this->layout());
    auto* button = new QPushButton(text, this);
    button->setCheckable(true);
    setKind(button, "segButton");
    button->setProperty("segData", data);
    button->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    if (layout != nullptr)
    {
        layout->addWidget(button);
    }
    const int index = m_buttons.size();
    m_buttons.append(button);
    connect(button, &QPushButton::clicked, this, [this, button, index] {
        button->setChecked(true);
        setCurrentIndex(index);
    });
    if (m_current < 0)
    {
        m_current = 0;
        button->setChecked(true);
    }
}

int SegmentedControl::count() const
{
    return m_buttons.size();
}

int SegmentedControl::currentIndex() const
{
    return m_current;
}

QVariant SegmentedControl::currentData() const
{
    if (m_current < 0 || m_current >= m_buttons.size())
    {
        return {};
    }
    return m_buttons.at(m_current)->property("segData");
}

void SegmentedControl::setCurrentIndex(int index)
{
    if (index < 0 || index >= m_buttons.size())
    {
        return;
    }
    if (m_current == index)
    {
        for (int i = 0; i < m_buttons.size(); ++i)
        {
            m_buttons.at(i)->setChecked(i == index);
        }
        return;
    }
    m_current = index;
    for (int i = 0; i < m_buttons.size(); ++i)
    {
        m_buttons.at(i)->setChecked(i == index);
    }
    emit currentIndexChanged(index);
}

void SegmentedControl::setCurrentData(const QVariant& data)
{
    for (int i = 0; i < m_buttons.size(); ++i)
    {
        if (m_buttons.at(i)->property("segData") == data)
        {
            setCurrentIndex(i);
            return;
        }
    }
}

ToggleSwitch::ToggleSwitch(const QString& text, QWidget* parent)
    : QAbstractButton(parent)
{
    setCheckable(true);
    setText(text);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    setFocusPolicy(Qt::StrongFocus);
}

QSize ToggleSwitch::sizeHint() const
{
    const QFontMetrics fm = fontMetrics();
    int width = 30;
    if (!text().isEmpty())
    {
        width += 8 + fm.horizontalAdvance(text());
    }
    return {width, std::max(22, fm.height() + 4)};
}

QSize ToggleSwitch::minimumSizeHint() const
{
    return sizeHint();
}

void ToggleSwitch::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const Tokens t = tokens();
    const bool on = isChecked();
    const bool enabled = isEnabled();
    constexpr qreal trackWidth = 30.0;
    constexpr qreal trackHeight = 16.0;
    const QRectF track(0.0, (height() - trackHeight) / 2.0, trackWidth, trackHeight);
    QColor trackColor = on ? t.accent : mix(t.sunken, t.text3, 70);
    if (!enabled)
    {
        trackColor = withAlpha(trackColor, 110);
    }
    painter.setPen(Qt::NoPen);
    painter.setBrush(trackColor);
    painter.drawRoundedRect(track, trackHeight / 2.0, trackHeight / 2.0);
    const qreal knobX = on ? track.right() - 14.0 : track.left() + 2.0;
    painter.setBrush(enabled ? QColor(248, 250, 252) : QColor(190, 194, 198));
    painter.drawEllipse(QRectF(knobX, track.top() + 2.0, 12.0, 12.0));
    if (!text().isEmpty())
    {
        const int textX = static_cast<int>(trackWidth) + 8;
        const QRect textRect(textX, 0, width() - textX, height());
        painter.setFont(font());
        painter.setPen(enabled ? t.text : t.text3);
        painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft,
                         fontMetrics().elidedText(text(), Qt::ElideRight, textRect.width()));
    }
    if (hasFocus())
    {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(t.accent, 1.0));
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 4.0, 4.0);
    }
}

} // namespace fc::uistyle
