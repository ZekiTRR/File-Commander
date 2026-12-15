#include "ViewerSyntax.h"

#include "ViewerLex.h"
#include "ViewerSymbols.h"
#include "ViewerTextEdit.h"

#include <QAction>
#include <QEvent>
#include <QFutureWatcher>
#include <QMainWindow>
#include <QMenu>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QStatusBar>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <QtConcurrentRun>

#include <utility>

namespace fc {
namespace {

constexpr int maxLine = 8192;
constexpr int maxLayoutLength = 128 * 1024; // setFormats can relayout the entire block.
constexpr int maxChars = 256 * 1024;
constexpr int maxFormats = 32768;
constexpr int maxBlockFormats = 16384;
constexpr int maxContext = 16 * 1024;
constexpr int maxBlocks = 512;
constexpr int margin = 16;
constexpr int maxHiddenChars = 64 * 1024;
constexpr int foldDelayMs = 180;
constexpr int symbolStatusMs = 3750;

struct Line
{
    int number;
    int start;
    int length;
};

QString headerPrefix(const QTextBlock& block)
{
    QTextCursor cursor(block);
    cursor.setPosition(block.position() + qMin(1024, block.length() - 1), QTextCursor::KeepAnchor);
    QString text = cursor.selectedText();
    if (!text.isEmpty() && text.back().isHighSurrogate())
    {
        text.chop(1);
    }
    return text;
}

QString documentHeader(QTextDocument* document)
{
    const auto first = document->firstBlock();
    return first.length() <= maxLine ? first.text() : headerPrefix(first);
}

QColor color(fcsyntax::Role role, bool dark)
{
    using fcsyntax::Role;
    switch (role)
    {
    case Role::Comment: return dark ? QColor(0x86c88a) : QColor(0x397047);
    case Role::Keyword: return dark ? QColor(0x87bfff) : QColor(0x1646ad);
    case Role::String: return dark ? QColor(0xf5b391) : QColor(0xa13615);
    case Role::Number: return dark ? QColor(0xcab1ff) : QColor(0x73359c);
    case Role::Operator: return dark ? QColor(0xe0cc82) : QColor(0x805700);
    case Role::Type: return dark ? QColor(0x61d6cb) : QColor(0x006965);
    case Role::Preprocessor: return dark ? QColor(0xf4a8dc) : QColor(0x922270);
    case Role::Error: return dark ? QColor(0xff8787) : QColor(0xb10000);
    case Role::Plain: break;
    }
    return {};
}

} // namespace

ViewerSyntax::ViewerSyntax(QPlainTextEdit* editor)
    : QObject(editor), m_editor(editor)
{
    m_delay.setSingleShot(true);
    m_delay.setInterval(24);
    connect(&m_delay, &QTimer::timeout, this, &ViewerSyntax::highlight);
    m_foldDelay.setSingleShot(true);
    m_foldDelay.setInterval(foldDelayMs);
    connect(&m_foldDelay, &QTimer::timeout, this, &ViewerSyntax::startFold);
    if (auto* view = qobject_cast<ViewerTextEdit*>(editor))
    {
        m_view = view;
        connect(view, &ViewerTextEdit::foldChanged, this, &ViewerSyntax::invalidateHighlight);
    }
    connect(editor->verticalScrollBar(), &QScrollBar::valueChanged, this, &ViewerSyntax::schedule);
    connect(editor->document(), &QTextDocument::contentsChange, this, &ViewerSyntax::textChanged);
    editor->viewport()->installEventFilter(this);
    editor->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(editor, &QWidget::customContextMenuRequested, this, &ViewerSyntax::showMenu);
}

void ViewerSyntax::showMenu(const QPoint& position)
{
    auto* menu = m_editor->createStandardContextMenu(position);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addSeparator();
    auto* syntax = menu->addMenu(tr("Syntax highlighting"));
    syntax->setEnabled(!m_path.isEmpty());
    const auto add = [this](QMenu* target, const QString& title, const QByteArray& lexer, bool plain) {
        auto* action = target->addAction(title);
        action->setCheckable(true);
        action->setChecked(m_plain == plain && m_lexer == lexer);
        connect(action, &QAction::triggered, this, [this, lexer, plain, path = m_path] {
            if (path == m_path)
            {
                m_plain = plain;
                m_lexer = lexer;
                invalidate();
            }
        });
    };
    add(syntax, tr("Auto"), {}, false);
    add(syntax, tr("Plain Text"), {}, true);
    const auto dialects = fcsyntax::dialects();
    if (!dialects.isEmpty())
    {
        auto* languages = syntax->addMenu(tr("Languages and dialects"));
        for (const auto& [title, key] : dialects)
        {
            add(languages, title, key, false);
        }
    }
    syntax->addSeparator();
    const auto names = fcsyntax::lexerNames();
    for (const auto& name : names)
    {
        add(syntax, name, name.toUtf8(), false);
    }

    const int positionAtCursor = m_editor->cursorForPosition(position).position();
    const auto symbol = fcsyntax::analyzeSymbolAt(m_editor->toPlainText(), positionAtCursor);
    if (!symbol.name.isEmpty())
    {
        menu->addSeparator();
        auto* symbolMenu = menu->addMenu(tr("Symbol \"%1\"").arg(symbol.name));
        auto* declaration = symbolMenu->addAction(tr("Show declaration"));
        connect(declaration, &QAction::triggered, this, [this, path = m_path, symbol] {
            if (path != m_path)
                return;
            auto* editor = qobject_cast<ViewerTextEdit*>(m_editor);
            if (editor == nullptr)
                return;
            if (symbol.declarations.isEmpty())
            {
                showStatus(tr("Declaration not found in current file"));
                return;
            }
            const int first = symbol.declarations.first();
            editor->highlightSymbolOccurrences(symbol.declarations, symbol.length, first);
            editor->selectAndReveal(first, symbol.length);
            const int lineNumber = editor->document()->findBlock(first).blockNumber() + 1;
            showStatus(tr("Declaration at line %1 (%2 in current file)").arg(lineNumber).arg(symbol.declarations.size()));
        });
        auto* usages = symbolMenu->addAction(tr("Show usages in current file"));
        connect(usages, &QAction::triggered, this, [this, path = m_path, symbol] {
            if (path != m_path)
                return;
            auto* editor = qobject_cast<ViewerTextEdit*>(m_editor);
            if (editor == nullptr)
                return;
            if (symbol.usages.isEmpty())
            {
                editor->clearSymbolHighlights();
                showStatus(tr("No usages in current file"));
                return;
            }
            const int declaration = symbol.declarations.isEmpty() ? -1 : symbol.declarations.first();
            editor->highlightSymbolOccurrences(symbol.usages, symbol.length, declaration);
            editor->selectAndReveal(symbol.usages.first(), symbol.length);
            showStatus(tr("%1 usages in current file").arg(symbol.usages.size()));
        });
    }
    menu->popup(m_editor->viewport()->mapToGlobal(position));
}

void ViewerSyntax::showStatus(const QString& message)
{
    if (auto* window = qobject_cast<QMainWindow*>(m_editor->window()))
    {
        if (auto* bar = window->statusBar())
        {
            bar->showMessage(message, symbolStatusMs);
        }
    }
}

void ViewerSyntax::setPath(const QString& path)
{
    m_path = path;
    m_lexer.clear();
    m_plain = false;
    m_foldDelay.stop();
    m_foldPending = false;
    ++m_foldGeneration;
    clearFolds();
    if (m_view != nullptr)
    {
        m_view->clearSymbolHighlights();
    }
    invalidate();
}

bool ViewerSyntax::eventFilter(QObject*, QEvent* event)
{
    switch (event->type())
    {
    case QEvent::Hide:
        m_delay.stop();
        m_pending = false;
        ++m_generation;
        m_foldDelay.stop();
        m_foldPending = false;
        ++m_foldGeneration;
        break;
    case QEvent::PaletteChange:
    case QEvent::FontChange:
        invalidateHighlight();
        break;
    case QEvent::Show:
        schedule();
        scheduleFold();
        break;
    case QEvent::Resize:
        schedule();
        break;
    default:
        break;
    }
    return false;
}

void ViewerSyntax::clearFormats()
{
    for (const auto& cursor : std::as_const(m_formatted))
    {
        const auto block = cursor.block();
        if (block.isValid())
        {
            block.layout()->clearFormats();
            m_editor->document()->markContentsDirty(block.position(), block.length());
        }
    }
    m_formatted.clear();
    m_first = m_last = -1;
}

void ViewerSyntax::invalidate()
{
    clearFormats();
    textChanged();
}

void ViewerSyntax::invalidateHighlight()
{
    clearFormats();
    ++m_generation;
    m_first = m_last = -1;
    schedule();
}

void ViewerSyntax::textChanged()
{
    // The cursors track existing formats until the replacement snapshot arrives.
    ++m_generation;
    m_first = m_last = -1;
    schedule();
    ++m_foldGeneration;
    m_foldDelay.stop();
    m_foldPending = false;
    m_foldDirty = true;
    scheduleFold();
}

void ViewerSyntax::schedule()
{
    m_pending = !m_plain && !m_path.isEmpty() && m_editor->viewport()->isVisible();
    if (m_pending && !m_running && !m_delay.isActive())
    {
        m_delay.start();
    }
}

void ViewerSyntax::clearFolds()
{
    if (m_view != nullptr && !m_view->foldRegions().isEmpty())
    {
        m_view->setFoldRegions({});
    }
}

void ViewerSyntax::scheduleFold()
{
    if (m_view == nullptr || m_plain || m_path.isEmpty())
    {
        m_foldDelay.stop();
        m_foldPending = false;
        m_foldDirty = false;
        clearFolds();
        return;
    }
    if (!m_editor->viewport()->isVisible())
    {
        m_foldDelay.stop();
        m_foldPending = false;
        return; // Keep dirty so Show can catch up without refolding a current result.
    }
    if (!m_foldDirty && !m_foldRunning)
    {
        return;
    }
    m_foldPending = true;
    if (!m_foldRunning)
    {
        m_foldDelay.start();
    }
}

void ViewerSyntax::startFold()
{
    if (!m_foldPending || !m_editor->viewport()->isVisible())
    {
        return;
    }
    m_foldPending = false;
    if (m_view == nullptr || m_plain || m_path.isEmpty())
    {
        m_foldDirty = false;
        clearFolds();
        return;
    }
    auto* document = m_editor->document();
    const QString header = documentHeader(document);
    const auto profile = fcsyntax::profileFor(m_path, header, m_lexer);
    if (profile.lexer.isEmpty())
    {
        m_foldDirty = false;
        clearFolds();
        return;
    }

    // Copy the full text only when the debounced fold task actually starts.
    const QString fullText = m_editor->toPlainText();
    if (fullText.isEmpty())
    {
        m_foldDirty = false;
        clearFolds();
        return;
    }
    using FoldRegions = QList<fcsyntax::FoldRegion>;
    auto* watcher = new QFutureWatcher<FoldRegions>(this);
    m_foldRunning = true;
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, generation = m_foldGeneration, path = m_path, plain = m_plain, lexer = m_lexer] {
                watcher->deleteLater();
                m_foldRunning = false;
                if (m_foldPending)
                {
                    scheduleFold();
                }
                if (generation != m_foldGeneration || path != m_path || plain != m_plain || lexer != m_lexer
                    || !m_editor->viewport()->isVisible())
                {
                    return;
                }
                if (m_view == nullptr || m_plain || m_path.isEmpty())
                {
                    return;
                }
                m_foldDirty = false;
                m_view->setFoldRegions(watcher->result());
            });
    watcher->setFuture(QtConcurrent::run([fullText, profile] { return fcsyntax::fold(fullText, profile); }));
}

void ViewerSyntax::highlight()
{
    if (!m_pending || !m_editor->viewport()->isVisible())
    {
        return;
    }
    m_pending = false;
    auto* document = m_editor->document();
    const int top = m_editor->cursorForPosition(QPoint(0, 0)).blockNumber();
    const int bottom = m_editor->cursorForPosition(QPoint(0, m_editor->viewport()->height() - 1)).blockNumber();
    if (m_first >= 0 && top >= m_first && bottom <= m_last)
    {
        return;
    }

    // Measure visible blocks before spending any budget on context or overscan.
    auto firstVisible = document->findBlockByNumber(top);
    while (firstVisible.isValid() && !firstVisible.isVisible())
    {
        firstVisible = firstVisible.next();
    }
    if (!firstVisible.isValid())
    {
        return;
    }
    int visibleChars = 0;
    int visibleCount = 0;
    for (auto block = firstVisible; block.isValid() && block.blockNumber() <= bottom && visibleCount < maxBlocks;
         block = block.next())
    {
        if (!block.isVisible())
        {
            continue;
        }
        visibleChars += block.length() <= maxLayoutLength ? block.length() : 1;
        ++visibleCount;
    }
    if (!visibleCount)
    {
        return;
    }
    const int prefixLimit = qMin(maxContext, maxChars - visibleChars);
    QTextBlock begin = firstVisible;
    int prefix = 0;
    int contextBlocks = 0;
    const int contextLimit = qMin(128, maxBlocks - visibleCount);
    for (auto previous = begin.previous(); previous.isValid() && contextBlocks < contextLimit;
         previous = previous.previous())
    {
        if (!previous.isVisible())
        {
            continue;
        }
        if (previous.length() > maxLine || prefix + previous.length() > prefixLimit)
        {
            break;
        }
        prefix += previous.length();
        begin = previous;
        ++contextBlocks;
    }
    QString snapshot;
    QList<Line> lines;
    int snapshotBlocks = 0;
    int hiddenSnapshotChars = 0;
    bool hiddenClosed = false;
    for (auto block = begin; block.isValid() && block.blockNumber() <= bottom + margin
         && snapshotBlocks < maxBlocks; block = block.next())
    {
        if (!block.isVisible())
        {
            // Hidden folded text is needed only to carry lexer state across the
            // fold. Never add it to lines or let it consume visible budgets.
            if (hiddenClosed)
            {
                continue;
            }
            if (block.length() > maxLayoutLength)
            {
                if (hiddenSnapshotChars >= maxHiddenChars)
                {
                    hiddenClosed = true;
                    continue;
                }
                snapshot += u'\n';
                ++hiddenSnapshotChars;
                continue;
            }
            if (hiddenSnapshotChars >= maxHiddenChars
                || block.length() > maxHiddenChars - hiddenSnapshotChars)
            {
                hiddenClosed = true;
                continue;
            }
            const int hiddenStart = int(snapshot.size());
            snapshot += block.text();
            snapshot += u'\n';
            hiddenSnapshotChars += int(snapshot.size()) - hiddenStart;
            continue;
        }
        if (block.blockNumber() > bottom && block.length() > maxLine)
        {
            break; // Only process large blocks once they enter the viewport.
        }
        // Keep both ends of literals. Horizontal scrolling reuses the complete
        // block's layout, and no truncated token can affect subsequent lines.
        const int length = block.length() <= maxLayoutLength ? block.length() : 1;
        if (int(snapshot.size()) - hiddenSnapshotChars + length > maxChars)
        {
            break;
        }
        // Never materialize a huge line. Keep its newline so tokens stay separate.
        const int start = int(snapshot.size());
        if (length > 1)
        {
            snapshot += block.text();
        }
        if (block.blockNumber() >= top - margin)
        {
            lines.append(Line{block.blockNumber(), start, int(snapshot.size()) - start});
        }
        snapshot += u'\n';
        ++snapshotBlocks;
    }
    if (lines.isEmpty())
    {
        return;
    }
    const QString header = documentHeader(document);
    using Spans = QList<fcsyntax::Span>;
    auto* watcher = new QFutureWatcher<Spans>(this);
    m_running = true;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, lines, generation = m_generation] {
        watcher->deleteLater();
        m_running = false;
        if (m_pending)
        {
            schedule(); // One trailing viewport check, even for a discarded snapshot.
        }
        if (generation != m_generation || !m_editor->viewport()->isVisible())
        {
            return;
        }
        const int currentTop = m_editor->cursorForPosition(QPoint(0, 0)).blockNumber();
        const int currentBottom = m_editor->cursorForPosition(QPoint(0, m_editor->viewport()->height() - 1)).blockNumber();
        if (currentTop > lines.last().number || currentBottom < lines.first().number)
        {
            schedule();
            return;
        }
        const auto spans = watcher->result();
        clearFormats();
        m_first = lines.first().number;
        m_last = lines.last().number;
        int remainingFormats = maxFormats;
        const bool dark = m_editor->palette().color(QPalette::Base).lightness() < 128;
        qsizetype index = 0;
        for (const auto& line : lines)
        {
            while (index < spans.size() && spans[index].start + spans[index].length <= line.start)
            {
                ++index;
            }
            QList<QTextLayout::FormatRange> formats;
            const int end = line.start + line.length;
            for (auto i = index; i < spans.size() && spans[i].start < end; ++i)
            {
                const auto& span = spans[i];
                const int start = qMax(span.start, line.start);
                const int stop = qMin(span.start + span.length, end);
                if (stop > start && span.role != fcsyntax::Role::Plain)
                {
                    if (remainingFormats == 0 || formats.size() >= maxBlockFormats)
                    {
                        break;
                    }
                    --remainingFormats;
                    QTextCharFormat format;
                    format.setForeground(color(span.role, dark));
                    formats.append({start - line.start, stop - start, format});
                }
            }
            if (!formats.isEmpty())
            {
                const auto block = m_editor->document()->findBlockByNumber(line.number);
                if (!block.isValid() || !block.isVisible())
                {
                    continue;
                }
                block.layout()->setFormats(formats);
                m_formatted.append(QTextCursor(block));
                m_editor->document()->markContentsDirty(block.position(), block.length());
            }
        }
    });
    watcher->setFuture(QtConcurrent::run([snapshot, path = m_path, header, lexer = m_lexer] {
        const auto profile = fcsyntax::profileFor(path, header, lexer);
        return profile.lexer.isEmpty() ? Spans{} : fcsyntax::lex(snapshot, profile);
    }));
}

} // namespace fc
