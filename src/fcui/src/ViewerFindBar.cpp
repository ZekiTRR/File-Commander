#include "ViewerFindBar.h"

#include "fcui/Formatting.h"

#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QToolButton>

namespace fc {
namespace {

bool isHexDigit(QChar ch)
{
    const char16_t c = ch.unicode();
    return (c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f') || (c >= u'A' && c <= u'F');
}

bool isHexPrefixAt(const QString& text, qsizetype index)
{
    if (index + 1 >= text.size())
    {
        return false;
    }
    const QChar first = text.at(index);
    const QChar second = text.at(index + 1);
    if (second != u'x' && second != u'X')
    {
        return false;
    }
    return first == u'0' || first == u'\\';
}

} // namespace

ViewerFindBar::ViewerFindBar(QWidget* parent)
    : QWidget(parent)
{
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);

    // Every control of the panel filters keys: Esc and F3 must not reach the
    // viewer window's WidgetWithChildrenShortcut (which would close it) no
    // matter which find-bar control currently has focus.
    installEventFilter(this);

    m_edit = new QLineEdit(this);
    m_edit->setObjectName(QStringLiteral("viewerFindEdit"));
    m_edit->setPlaceholderText(tr("Find"));
    m_edit->setAccessibleName(tr("Find in viewer"));
    m_edit->setClearButtonEnabled(false);
    m_edit->installEventFilter(this);
    layout->addWidget(m_edit, 1);

    m_mode = new QComboBox(this);
    m_mode->setObjectName(QStringLiteral("viewerFindMode"));
    m_mode->setAccessibleName(tr("Search mode"));
    m_mode->addItem(tr("Hex signature"), static_cast<int>(HexMode::HexSignature));
    m_mode->addItem(tr("ASCII"), static_cast<int>(HexMode::Ascii));
    m_mode->addItem(tr("Unicode (UTF-16LE)"), static_cast<int>(HexMode::UnicodeLE));
    m_mode->addItem(tr("Unicode (UTF-16BE)"), static_cast<int>(HexMode::UnicodeBE));
    m_mode->setCurrentIndex(0);
    m_mode->installEventFilter(this);
    layout->addWidget(m_mode);

    m_previous = new QToolButton(this);
    m_previous->setObjectName(QStringLiteral("viewerFindPrevious"));
    m_previous->setText(tr("Previous"));
    m_previous->setToolTip(tr("Previous match (Shift+Enter)"));
    m_previous->setAccessibleName(tr("Previous match"));
    m_previous->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_previous->installEventFilter(this);
    layout->addWidget(m_previous);

    m_next = new QToolButton(this);
    m_next->setObjectName(QStringLiteral("viewerFindNext"));
    m_next->setText(tr("Next"));
    m_next->setToolTip(tr("Next match (Enter)"));
    m_next->setAccessibleName(tr("Next match"));
    m_next->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_next->installEventFilter(this);
    layout->addWidget(m_next);

    m_close = new QToolButton(this);
    m_close->setObjectName(QStringLiteral("viewerFindClose"));
    m_close->setText(tr("Close"));
    m_close->setToolTip(tr("Close find bar (Esc)"));
    m_close->setAccessibleName(tr("Close find bar"));
    m_close->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_close->installEventFilter(this);
    layout->addWidget(m_close);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("viewerFindStatus"));
    layout->addWidget(m_status);

    connect(m_mode, &QComboBox::currentIndexChanged, this, [this] {
        setStatus(QString());
        emit modeChanged();
    });
    connect(m_previous, &QToolButton::clicked, this, [this] { emit previousRequested(); });
    connect(m_next, &QToolButton::clicked, this, [this] { emit nextRequested(); });
    connect(m_close, &QToolButton::clicked, this, [this] { closeByUser(); });
    connect(m_edit, &QLineEdit::textChanged, this, [this] {
        setStatus(QString());
        emit queryChanged();
    });

    applyKindToControls();
}

void ViewerFindBar::setKind(Kind kind)
{
    if (m_kind == kind)
    {
        applyKindToControls();
        return;
    }
    m_kind = kind;
    applyKindToControls();
    emit modeChanged();
}

ViewerFindBar::Kind ViewerFindBar::kind() const
{
    return m_kind;
}

QString ViewerFindBar::query() const
{
    return m_edit != nullptr ? m_edit->text() : QString();
}

void ViewerFindBar::setQuery(const QString& text)
{
    if (m_edit != nullptr)
    {
        m_edit->setText(text);
    }
}

int ViewerFindBar::hexMode() const
{
    if (m_mode == nullptr)
    {
        return static_cast<int>(HexMode::HexSignature);
    }
    return m_mode->currentData().toInt();
}

bool ViewerFindBar::encodeHexPattern(QByteArray* pattern, QString* error) const
{
    const auto fail = [pattern, error](const QString& message) {
        if (pattern != nullptr)
        {
            pattern->clear();
        }
        if (error != nullptr)
        {
            *error = message;
        }
        return false;
    };
    const auto succeed = [pattern, error](const QByteArray& bytes) {
        if (pattern != nullptr)
        {
            *pattern = bytes;
        }
        if (error != nullptr)
        {
            error->clear();
        }
        return true;
    };

    const QString text = query();
    if (text.isEmpty())
    {
        return fail(tr("Enter text to search for"));
    }

    switch (static_cast<HexMode>(hexMode()))
    {
    case HexMode::HexSignature:
    {
        QString digits;
        digits.reserve(text.size());
        for (qsizetype i = 0; i < text.size(); ++i)
        {
            const QChar ch = text.at(i);
            if (ch.isSpace() || ch == u',')
            {
                continue;
            }
            if (isHexPrefixAt(text, i))
            {
                ++i; // skip both the prefix letter and 'x'/'X'
                continue;
            }
            if (!isHexDigit(ch))
            {
                return fail(tr("Invalid hex pattern: use hex digits, spaces, commas and 0x or \\x prefixes"));
            }
            digits.append(ch);
        }
        if (digits.isEmpty())
        {
            return fail(tr("Enter hex bytes to search for"));
        }
        if ((digits.size() % 2) != 0)
        {
            return fail(tr("Hex pattern must contain an even number of hex digits"));
        }
        const QByteArray bytes = QByteArray::fromHex(digits.toLatin1());
        if (bytes.isEmpty())
        {
            return fail(tr("Invalid hex pattern"));
        }
        return succeed(bytes);
    }
    case HexMode::Ascii:
    {
        QByteArray bytes;
        bytes.reserve(text.size());
        for (const QChar ch : text)
        {
            const char16_t code = ch.unicode();
            if (code > 0xFFu)
            {
                return fail(tr("ASCII mode supports only characters U+0000 to U+00FF"));
            }
            bytes.append(static_cast<char>(code));
        }
        return succeed(bytes);
    }
    case HexMode::UnicodeLE:
    case HexMode::UnicodeBE:
    {
        const bool littleEndian = static_cast<HexMode>(hexMode()) == HexMode::UnicodeLE;
        const auto* units = text.utf16();
        const qsizetype count = text.size();
        QByteArray bytes;
        bytes.reserve(count * 2);
        for (qsizetype i = 0; i < count; ++i)
        {
            const ushort codeUnit = static_cast<ushort>(units[i]);
            const char low = static_cast<char>(codeUnit & 0xFFu);
            const char high = static_cast<char>((codeUnit >> 8) & 0xFFu);
            if (littleEndian)
            {
                bytes.append(low);
                bytes.append(high);
            }
            else
            {
                bytes.append(high);
                bytes.append(low);
            }
        }
        return succeed(bytes);
    }
    }
    return fail(tr("Invalid hex pattern"));
}

void ViewerFindBar::showForMode(Kind kind, const QString& initialQuery)
{
    setKind(kind);
    if (!initialQuery.isNull())
    {
        setQuery(initialQuery);
    }
    setStatus(QString());
    show();
    raise();
    if (m_edit != nullptr)
    {
        m_edit->setFocus(Qt::OtherFocusReason);
        m_edit->selectAll();
    }
}

void ViewerFindBar::hideBar()
{
    hide();
}

void ViewerFindBar::setStatus(const QString& text, bool error)
{
    if (m_status == nullptr)
    {
        return;
    }
    m_status->setText(text);
    m_status->setStyleSheet(error ? QStringLiteral("color: %1;").arg(errorTextColor().name()) : QString());
}

QLineEdit* ViewerFindBar::lineEdit() const
{
    return m_edit;
}

bool ViewerFindBar::eventFilter(QObject* watched, QEvent* event)
{
    const bool isPanelControl = watched == this || watched == m_edit || watched == m_mode
        || watched == m_previous || watched == m_next || watched == m_close;
    if (!isPanelControl)
    {
        return QWidget::eventFilter(watched, event);
    }
    const bool isEdit = watched == m_edit;

    if (event->type() == QEvent::ShortcutOverride)
    {
        const auto* keyEvent = static_cast<const QKeyEvent*>(event);
        const int key = keyEvent->key();
        const Qt::KeyboardModifiers mods = keyEvent->modifiers();
        const bool plainOrShift = (mods & ~Qt::ShiftModifier) == Qt::NoModifier;
        // Esc (panel-wide, so the window's close shortcut never fires) and
        // F3/Shift+F3 (panel-wide: next/previous match). Return/Shift+Return
        // stay edit-only; buttons keep their normal Return/Space activation.
        bool intercept = key == Qt::Key_Escape || (key == Qt::Key_F3 && plainOrShift);
        if (!intercept && isEdit)
        {
            intercept = key == Qt::Key_Return || key == Qt::Key_Enter;
        }
        if (intercept)
        {
            // Accept the override so the viewer window's
            // WidgetWithChildrenShortcut (Esc/F3 close viewer) stays inactive
            // and the key press reaches the find-bar control instead.
            event->accept();
            return true;
        }
    }

    if (event->type() == QEvent::KeyPress)
    {
        const auto* keyEvent = static_cast<const QKeyEvent*>(event);
        const int key = keyEvent->key();
        const Qt::KeyboardModifiers mods = keyEvent->modifiers();
        if (key == Qt::Key_Escape)
        {
            closeByUser();
            return true;
        }
        const bool shift = (mods & Qt::ShiftModifier) != 0;
        if (key == Qt::Key_F3 && (mods & ~Qt::ShiftModifier) == Qt::NoModifier)
        {
            if (shift)
            {
                emit previousRequested();
            }
            else
            {
                emit nextRequested();
            }
            return true;
        }
        if (isEdit && (key == Qt::Key_Return || key == Qt::Key_Enter))
        {
            if (shift)
            {
                emit previousRequested();
            }
            else
            {
                emit nextRequested();
            }
            return true;
        }
    }

    return QWidget::eventFilter(watched, event);
}

void ViewerFindBar::applyKindToControls()
{
    if (m_mode != nullptr)
    {
        m_mode->setVisible(m_kind == Kind::Hex);
    }
}

void ViewerFindBar::closeByUser()
{
    hideBar();
    emit closed();
}

} // namespace fc
