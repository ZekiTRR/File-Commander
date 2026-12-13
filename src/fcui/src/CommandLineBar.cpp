#include "fcui/CommandLineBar.h"

#include "fccore/Settings.h"

#include <QAction>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QToolButton>

namespace fc {
namespace {

// Exe-local INI key (Settings, portable layout), most recent first.
const char commandHistoryKey[] = "commandLine/historyV1";

// Quotes a value for a command line when it contains a space, tab or
// quote: embedded quotes are backslash-escaped and trailing backslashes
// are doubled so they cannot escape the closing quote. An empty value
// expands to "" so it still occupies one (empty) argument.
QString quoteForCommandLine(const QString& value)
{
    if (value.isEmpty())
    {
        return QStringLiteral("\"\"");
    }
    if (!value.contains(QLatin1Char(' ')) && !value.contains(QLatin1Char('\t'))
        && !value.contains(QLatin1Char('"')))
    {
        return value;
    }
    qsizetype trailingBackslashes = 0;
    for (qsizetype i = value.size() - 1; i >= 0 && value.at(i) == u'\\'; --i)
    {
        ++trailingBackslashes;
    }
    QString quoted = value;
    quoted.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    if (trailingBackslashes > 0)
    {
        quoted += QString(trailingBackslashes, u'\\');
    }
    return QLatin1Char('"') + quoted + QLatin1Char('"');
}

bool isPathSeparator(QChar ch)
{
    return ch == u'/' || ch == u'\\';
}

// Directory part of a file path, mirroring PlaceholderExpander's
// directoryOf(): trailing separators are trimmed (a drive root "C:\"
// is kept), a bare file name yields empty (the caller then falls back
// to the panel directory), and "\" / "C:\" roots survive intact.
QString directoryOfPath(const QString& path)
{
    QString trimmed = path;
    while (trimmed.size() > 1 && isPathSeparator(trimmed.at(trimmed.size() - 1)))
    {
        if (trimmed.size() == 3 && trimmed.at(1) == u':')
        {
            break; // keep "C:\"
        }
        if (trimmed.size() == 2 && trimmed.at(0) == u'\\' && trimmed.at(1) == u'\\')
        {
            break; // keep the UNC prefix "\\"
        }
        trimmed.chop(1);
    }
    qsizetype sep = -1;
    for (qsizetype i = trimmed.size() - 1; i >= 0; --i)
    {
        if (isPathSeparator(trimmed.at(i)))
        {
            sep = i;
            break;
        }
    }
    if (sep < 0)
    {
        return {};
    }
    if (sep == 0)
    {
        return trimmed.left(1);
    }
    QString result = trimmed.left(sep);
    if (sep == 2 && trimmed.at(1) == u':')
    {
        result += trimmed.at(sep); // "C:" + '\' -> "C:\"
    }
    return result;
}

} // namespace

CommandLineBar::CommandLineBar(QWidget* parent)
    : QWidget(parent)
{
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);

    m_edit = new QLineEdit(this);
    m_edit->setPlaceholderText(tr("Command (%f = files, %p = active, %t = other, %d = cursor dir)"));
    m_edit->setAccessibleName(tr("Command line"));
    m_edit->installEventFilter(this);
    layout->addWidget(m_edit, 1);

    m_historyButton = new QToolButton(this);
    m_historyButton->setText(tr("History"));
    m_historyButton->setToolTip(tr("Command history (Up/Down to browse, Enter to run, Esc to clear)"));
    m_historyButton->setAccessibleName(tr("Command history"));
    layout->addWidget(m_historyButton);
    connect(m_historyButton, &QToolButton::clicked, this, [this] { showHistoryMenu(); });

    connect(m_edit, &QLineEdit::textChanged, this, [this](const QString& text) {
        if (!m_settingText)
        {
            // Genuine typing cancels history browsing (the line being
            // typed becomes the new draft-of-record; see navigateHistory).
            m_historyIndex = -1;
            m_draft.clear();
        }
        emit textChanged(text);
    });
    connect(m_edit, &QLineEdit::returnPressed, this, [this] {
        const QString raw = m_edit->text().trimmed();
        m_historyIndex = -1;
        m_draft.clear();
        setLineText(QString());
        if (raw.isEmpty())
        {
            return;
        }
        const QString expanded =
            expandCommand(raw, m_leftPath, m_rightPath, m_selectedFiles, m_activeIsLeft, m_cursorFile);
        // History first, expansion second: handlers of commandEntered
        // already see the raw command in history() and an empty line.
        addToHistory(raw);
        emit commandEntered(expanded);
    });

    // Settings tolerates being called before initialize() (it simply
    // returns the default), so loading here is safe in any host.
    const QStringList stored = Settings::instance().value(QLatin1String(commandHistoryKey)).toStringList();
    for (const QString& entry : stored)
    {
        const QString trimmed = entry.trimmed();
        if (!trimmed.isEmpty() && m_history.size() < kMaxHistoryEntries)
        {
            m_history.append(trimmed);
        }
    }
    updateHistoryButtonState();
    updateContextToolTips();
}

void CommandLineBar::setContextPaths(const QString& leftPath, const QString& rightPath,
                                     const QStringList& selectedFiles, const QString& cursorFile)
{
    m_leftPath = leftPath;
    m_rightPath = rightPath;
    m_selectedFiles = selectedFiles;
    m_cursorFile = cursorFile;
    updateContextToolTips();
}

void CommandLineBar::setActiveIsLeft(bool activeIsLeft)
{
    m_activeIsLeft = activeIsLeft;
    updateContextToolTips();
}

bool CommandLineBar::activeIsLeft() const
{
    return m_activeIsLeft;
}

QString CommandLineBar::leftPath() const
{
    return m_leftPath;
}

QString CommandLineBar::rightPath() const
{
    return m_rightPath;
}

QStringList CommandLineBar::selectedFiles() const
{
    return m_selectedFiles;
}

QString CommandLineBar::cursorFile() const
{
    return m_cursorFile;
}

QString CommandLineBar::text() const
{
    return m_edit != nullptr ? m_edit->text() : QString();
}

QString CommandLineBar::expandedText() const
{
    return expandCommand(text(), m_leftPath, m_rightPath, m_selectedFiles, m_activeIsLeft, m_cursorFile);
}

void CommandLineBar::setText(const QString& text)
{
    m_historyIndex = -1;
    m_draft.clear();
    setLineText(text);
}

void CommandLineBar::clear()
{
    setText(QString());
}

QStringList CommandLineBar::history() const
{
    return m_history;
}

void CommandLineBar::clearHistory()
{
    m_history.clear();
    m_historyIndex = -1;
    m_draft.clear();
    saveHistory();
    updateHistoryButtonState();
}

void CommandLineBar::focusLine()
{
    if (m_edit != nullptr)
    {
        m_edit->setFocus();
        m_edit->setCursorPosition(m_edit->text().size());
    }
}

QString CommandLineBar::expandCommand(const QString& text, const QString& leftPath, const QString& rightPath,
                                      const QStringList& selectedFiles, bool activeIsLeft,
                                      const QString& cursorFile)
{
    // PlaceholderExpander semantics for the supported tokens: %p is the
    // active panel, %t the other one; the effective file list is the
    // selection, or the cursor file alone when nothing is selected.
    const QString activePath = activeIsLeft ? leftPath : rightPath;
    const QString inactivePath = activeIsLeft ? rightPath : leftPath;
    QStringList effectiveFiles = selectedFiles;
    if (effectiveFiles.isEmpty() && !cursorFile.isEmpty())
    {
        effectiveFiles.append(cursorFile);
    }
    const QString effectiveFile = effectiveFiles.isEmpty() ? QString() : effectiveFiles.first();
    QString effectiveDirectory = effectiveFile.isEmpty() ? activePath : directoryOfPath(effectiveFile);
    if (effectiveDirectory.isEmpty())
    {
        effectiveDirectory = activePath;
    }

    QString result;
    result.reserve(text.size());
    for (qsizetype i = 0; i < text.size(); ++i)
    {
        const QChar ch = text.at(i);
        if (ch != u'%' || i + 1 >= text.size())
        {
            result.append(ch);
            continue;
        }
        const QChar token = text.at(i + 1);
        if (token == u'%')
        {
            result.append(u'%');
            ++i;
        }
        else if (token == u'f')
        {
            QStringList quoted;
            quoted.reserve(effectiveFiles.size());
            for (const QString& file : effectiveFiles)
            {
                quoted.append(quoteForCommandLine(file));
            }
            result.append(quoted.join(QLatin1Char(' ')));
            ++i;
        }
        else if (token == u'p')
        {
            result.append(quoteForCommandLine(activePath));
            ++i;
        }
        else if (token == u't')
        {
            result.append(quoteForCommandLine(inactivePath));
            ++i;
        }
        else if (token == u'd')
        {
            result.append(quoteForCommandLine(effectiveDirectory));
            ++i;
        }
        else if (token == u'a')
        {
            result.append(quoteForCommandLine(effectiveFile));
            ++i;
        }
        else
        {
            // Unknown %x: pass the '%' through; the next character is
            // handled (and copied) by the following iteration.
            result.append(ch);
        }
    }
    return result;
}

QStringList CommandLineBar::supportedPlaceholders()
{
    return {QStringLiteral("%f"), QStringLiteral("%p"), QStringLiteral("%t"), QStringLiteral("%d"),
            QStringLiteral("%a"), QStringLiteral("%%")};
}

bool CommandLineBar::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_edit && event->type() == QEvent::KeyPress)
    {
        const auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (keyEvent->modifiers() == Qt::NoModifier)
        {
            if (keyEvent->key() == Qt::Key_Escape)
            {
                m_historyIndex = -1;
                m_draft.clear();
                setLineText(QString());
                return true;
            }
            if (keyEvent->key() == Qt::Key_Up)
            {
                navigateHistory(-1);
                return true;
            }
            if (keyEvent->key() == Qt::Key_Down)
            {
                navigateHistory(1);
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void CommandLineBar::addToHistory(const QString& rawCommand)
{
    const QString trimmed = rawCommand.trimmed();
    if (trimmed.isEmpty())
    {
        return;
    }
    m_history.removeAll(trimmed);
    m_history.prepend(trimmed);
    while (m_history.size() > kMaxHistoryEntries)
    {
        m_history.removeLast();
    }
    saveHistory();
    updateHistoryButtonState();
}

void CommandLineBar::saveHistory() const
{
    Settings::instance().setValue(QLatin1String(commandHistoryKey), m_history);
}

void CommandLineBar::navigateHistory(int step)
{
    if (m_history.isEmpty())
    {
        return;
    }
    if (step < 0)
    {
        if (m_historyIndex < 0)
        {
            m_draft = m_edit->text();
            m_historyIndex = 0;
        }
        else if (m_historyIndex + 1 < m_history.size())
        {
            ++m_historyIndex;
        }
        else
        {
            return; // already at the oldest entry
        }
    }
    else
    {
        if (m_historyIndex < 0)
        {
            return; // not browsing: Down has nothing newer to show
        }
        if (m_historyIndex > 0)
        {
            --m_historyIndex;
        }
        else
        {
            m_historyIndex = -1;
            setLineText(m_draft);
            m_draft.clear();
            return;
        }
    }
    setLineText(m_history.at(m_historyIndex));
}

void CommandLineBar::showHistoryMenu()
{
    if (m_historyButton == nullptr)
    {
        return;
    }
    QMenu menu(this);
    QList<QAction*> entryActions;
    if (m_history.isEmpty())
    {
        auto* noneAction = menu.addAction(tr("No command history"));
        noneAction->setEnabled(false);
    }
    else
    {
        for (const QString& entry : m_history)
        {
            auto* entryAction = menu.addAction(entry);
            entryAction->setData(entry);
            entryActions.append(entryAction);
        }
        menu.addSeparator();
    }
    auto* clearAction = menu.addAction(tr("Clear History"));
    clearAction->setEnabled(!m_history.isEmpty());

    const QPoint at = m_historyButton->mapToGlobal(m_historyButton->rect().bottomLeft());
    QAction* const chosen = menu.exec(at);
    if (chosen == clearAction)
    {
        clearHistory();
        m_edit->setFocus();
        return;
    }
    if (entryActions.contains(chosen))
    {
        m_historyIndex = -1;
        m_draft.clear();
        setLineText(chosen->data().toString());
        m_edit->setFocus();
    }
}

void CommandLineBar::setLineText(const QString& text)
{
    m_settingText = true;
    m_edit->setText(text);
    m_settingText = false;
    m_edit->setCursorPosition(m_edit->text().size());
}

void CommandLineBar::updateContextToolTips()
{
    if (m_edit == nullptr)
    {
        return;
    }
    const QString activePath = m_activeIsLeft ? m_leftPath : m_rightPath;
    const QString inactivePath = m_activeIsLeft ? m_rightPath : m_leftPath;
    const QString activeLabel = m_activeIsLeft ? tr("left") : tr("right");
    const QString inactiveLabel = m_activeIsLeft ? tr("right") : tr("left");
    const QString effectiveFile =
        !m_selectedFiles.isEmpty() ? m_selectedFiles.first() : m_cursorFile;
    QString effectiveDirectory = effectiveFile.isEmpty() ? activePath : directoryOfPath(effectiveFile);
    if (effectiveDirectory.isEmpty())
    {
        effectiveDirectory = activePath;
    }

    QString tip;
    tip += tr("%p (active, %1 panel): %2\n")
               .arg(activeLabel, activePath.isEmpty() ? tr("(not set)") : activePath);
    tip += tr("%t (other, %1 panel): %2\n")
               .arg(inactiveLabel, inactivePath.isEmpty() ? tr("(not set)") : inactivePath);
    tip += tr("%f: %1 selected file(s)\n").arg(m_selectedFiles.size());
    tip += tr("%a (first effective file): %1\n")
               .arg(effectiveFile.isEmpty() ? tr("(not set)") : effectiveFile);
    tip += tr("%d (its directory): %1\n")
               .arg(effectiveDirectory.isEmpty() ? tr("(not set)") : effectiveDirectory);
    tip += tr("Enter runs, Esc clears, Up/Down browse history");
    m_edit->setToolTip(tip);
}

void CommandLineBar::updateHistoryButtonState()
{
    if (m_historyButton != nullptr)
    {
        m_historyButton->setEnabled(!m_history.isEmpty());
    }
}

} // namespace fc
