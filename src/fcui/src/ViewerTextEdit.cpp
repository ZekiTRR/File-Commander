#include "ViewerTextEdit.h"

#include <QAbstractTextDocumentLayout>
#include <QColor>
#include <QEvent>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <QPair>
#include <QPalette>
#include <QPaintEvent>
#include <QPen>
#include <QPointF>
#include <QPolygonF>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSizeF>
#include <QString>
#include <QTextCharFormat>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextLayout>
#include <QTextLine>

#include <algorithm>
#include <utility>

namespace fc {
namespace {

constexpr int foldColumnWidthPx = 16;
constexpr int gutterPaddingPx = 6;
constexpr int maxIndentGuides = 32;
constexpr int indentGuideStep = 4;
constexpr int maxGuideScanChars = 512;
constexpr int maxBracketSteps = 200000;
constexpr int linePrefixScanLimit = 8192;

bool isNewline(QChar character)
{
    return character == u'\n' || character == u'\r' || character == QChar::ParagraphSeparator ||
           character == QChar::LineSeparator;
}

bool isOpeningBracket(QChar character)
{
    return character == u'(' || character == u'[' || character == u'{';
}

bool isClosingBracket(QChar character)
{
    return character == u')' || character == u']' || character == u'}';
}

QChar matchingClose(QChar open)
{
    switch (open.unicode())
    {
    case u'(':
        return u')';
    case u'[':
        return u']';
    case u'{':
        return u'}';
    default:
        return QChar();
    }
}

QChar matchingOpen(QChar close)
{
    switch (close.unicode())
    {
    case u')':
        return u'(';
    case u']':
        return u'[';
    case u'}':
        return u'{';
    default:
        return QChar();
    }
}

QColor colorWithAlpha(QColor color, int alpha)
{
    color.setAlpha(alpha);
    return color;
}

} // namespace

class ViewerTextEditGutter final : public QWidget
{
public:
    explicit ViewerTextEditGutter(ViewerTextEdit* editor)
        : QWidget(editor)
        , m_editor(editor)
    {
        setFocusPolicy(Qt::NoFocus);
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        if (m_editor == nullptr || event == nullptr)
        {
            return;
        }
        QPainter painter(this);
        m_editor->paintGutter(painter, event->rect());
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (m_editor != nullptr && event != nullptr && event->button() == Qt::LeftButton)
        {
            m_editor->handleGutterClick(event->position().toPoint());
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

private:
    ViewerTextEdit* m_editor;
};

ViewerTextEdit::ViewerTextEdit(QWidget* parent)
    : QPlainTextEdit(parent)
{
    m_gutter = new ViewerTextEditGutter(this);
    m_gutter->setAutoFillBackground(false);

    connect(this, &QPlainTextEdit::blockCountChanged, this, [this](int) { updateGutterGeometry(); });
    connect(this, &QPlainTextEdit::updateRequest, this, [this](const QRect&, int) {
        if (m_gutter != nullptr)
        {
            m_gutter->update();
        }
    });
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int) {
        if (m_gutter != nullptr)
        {
            m_gutter->update();
        }
    });
    if (QAbstractTextDocumentLayout* layout = document()->documentLayout())
    {
        connect(layout, &QAbstractTextDocumentLayout::documentSizeChanged, this, [this](const QSizeF&) {
            updateGutterGeometry();
            if (m_gutter != nullptr)
            {
                m_gutter->update();
            }
        });
    }
    connect(this, &QPlainTextEdit::cursorPositionChanged, this, &ViewerTextEdit::onCursorPositionChanged);
    connect(document(), &QTextDocument::contentsChange, this, [this](int, int, int) { onContentsChanged(); });
    viewport()->setMouseTracking(true);
    viewport()->installEventFilter(this);
    updateGutterGeometry();
}

bool ViewerTextEdit::lineNumbersVisible() const
{
    return m_lineNumbersVisible;
}

void ViewerTextEdit::setLineNumbersVisible(bool visible)
{
    if (m_lineNumbersVisible == visible)
    {
        return;
    }
    m_lineNumbersVisible = visible;
    updateGutterGeometry();
    if (m_gutter != nullptr)
    {
        m_gutter->update();
    }
    viewport()->update();
    emit lineNumbersVisibilityChanged(visible);
}

bool ViewerTextEdit::indentGuidesEnabled() const
{
    return m_indentGuidesEnabled;
}

void ViewerTextEdit::setIndentGuidesEnabled(bool enabled)
{
    if (m_indentGuidesEnabled == enabled)
    {
        return;
    }
    m_indentGuidesEnabled = enabled;
    viewport()->update();
}

int ViewerTextEdit::foldColumnWidth() const
{
    return m_regions.isEmpty() ? 0 : foldColumnWidthPx;
}

int ViewerTextEdit::gutterWidth() const
{
    const int fold = foldColumnWidth();
    if (!m_lineNumbersVisible)
    {
        return fold;
    }
    int digits = 1;
    int blocks = qMax(1, document() != nullptr ? document()->blockCount() : 1);
    while (blocks >= 10)
    {
        blocks /= 10;
        ++digits;
    }
    const int digitWidth = fontMetrics().horizontalAdvance(QLatin1Char('9'));
    return fold + digits * digitWidth + 2 * gutterPaddingPx;
}

void ViewerTextEdit::updateGutterGeometry()
{
    if (m_gutter == nullptr)
    {
        return;
    }
    const int width = gutterWidth();
    if (m_gutterWidth != width)
    {
        m_gutterWidth = width;
        setViewportMargins(m_gutterWidth, 0, 0, 0);
    }
    const QRect contents = contentsRect();
    m_gutter->setGeometry(QRect(contents.left(), contents.top(), m_gutterWidth, contents.height()));
    m_gutter->setVisible(m_gutterWidth > 0);
}

void ViewerTextEdit::resizeEvent(QResizeEvent* event)
{
    QPlainTextEdit::resizeEvent(event);
    updateGutterGeometry();
}

void ViewerTextEdit::changeEvent(QEvent* event)
{
    QPlainTextEdit::changeEvent(event);
    if (event == nullptr)
    {
        return;
    }
    switch (event->type())
    {
    case QEvent::FontChange:
    case QEvent::PaletteChange:
    case QEvent::StyleChange:
        updateGutterGeometry();
        if (m_gutter != nullptr)
        {
            m_gutter->update();
        }
        rebuildExtraSelections();
        viewport()->update();
        break;
    default:
        break;
    }
}

bool ViewerTextEdit::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == viewport() && event != nullptr)
    {
        switch (event->type())
        {
        case QEvent::MouseMove:
        {
            const auto* mouseEvent = static_cast<QMouseEvent*>(event);
            updateBraceFromHover(mouseEvent->position().toPoint());
            break;
        }
        case QEvent::Leave:
            clearHoverBrace();
            break;
        case QEvent::PaletteChange:
        case QEvent::FontChange:
            updateGutterGeometry();
            if (m_gutter != nullptr)
            {
                m_gutter->update();
            }
            rebuildExtraSelections();
            viewport()->update();
            break;
        default:
            break;
        }
    }
    return QPlainTextEdit::eventFilter(watched, event);
}

void ViewerTextEdit::paintEvent(QPaintEvent* event)
{
    QPlainTextEdit::paintEvent(event);
    if (event != nullptr && m_indentGuidesEnabled)
    {
        paintIndentGuides(event->rect());
    }
}

void ViewerTextEdit::scrollContentsBy(int dx, int dy)
{
    QPlainTextEdit::scrollContentsBy(dx, dy);
    if (dx != 0 || dy != 0)
    {
        clearHoverBrace();
    }
}

QTextBlock ViewerTextEdit::nextVisibleBlock(const QTextBlock& block) const
{
    QTextBlock next = block.next();
    while (next.isValid() && !next.isVisible())
    {
        const QTextBlock jumped = document()->findBlockByLineNumber(next.firstLineNumber());
        if (jumped.isValid() && jumped.blockNumber() > next.blockNumber())
        {
            next = jumped;
        }
        else
        {
            next = next.next();
        }
    }
    return next;
}

void ViewerTextEdit::paintGutter(QPainter& painter, const QRect& clipRect)
{
    const QPalette pal = palette();
    const QColor background = pal.color(QPalette::Window);
    const QColor foreground = pal.color(QPalette::Text);
    painter.save();
    painter.fillRect(clipRect, background);
    painter.setClipRect(clipRect);
    painter.setFont(font());
    const QFontMetrics metrics = fontMetrics();
    const qreal lineHeight = metrics.height();
    const int foldWidth = foldColumnWidth();
    const int numberWidth = qMax(0, m_gutterWidth - foldWidth);
    const QPointF offset = contentOffset();
    QTextBlock block = firstVisibleBlock();
    qreal top = block.isValid() ? blockBoundingGeometry(block).translated(offset).top() : 0.0;
    while (block.isValid())
    {
        const qreal height = block.isVisible() ? blockBoundingRect(block).height() : 0.0;
        const qreal bottom = top + height;
        if (top > clipRect.bottom() + 1)
        {
            break;
        }
        if (block.isVisible() && bottom + lineHeight >= clipRect.top())
        {
            const int blockNumber = block.blockNumber();
            if (m_lineNumbersVisible && numberWidth > 0)
            {
                painter.setPen(foreground);
                const QRectF textRect(foldWidth, top, qMax(0, numberWidth - gutterPaddingPx), lineHeight);
                painter.drawText(textRect, Qt::AlignRight | Qt::AlignTop, QString::number(blockNumber + 1));
            }
            if (foldWidth > 0 && m_regionByHeader.contains(blockNumber))
            {
                const bool collapsed = m_collapsed.contains(blockNumber);
                const qreal centerX = foldWidth * 0.5;
                const qreal centerY = top + lineHeight * 0.5;
                QPolygonF triangle;
                if (collapsed)
                {
                    triangle << QPointF(centerX - 3.0, centerY - 4.0) << QPointF(centerX + 4.0, centerY)
                             << QPointF(centerX - 3.0, centerY + 4.0);
                }
                else
                {
                    triangle << QPointF(centerX - 4.0, centerY - 2.0) << QPointF(centerX + 4.0, centerY - 2.0)
                             << QPointF(centerX, centerY + 4.0);
                }
                painter.setPen(Qt::NoPen);
                painter.setBrush(foreground);
                painter.drawPolygon(triangle);
            }
        }
        top = bottom;
        block = nextVisibleBlock(block);
    }
    painter.restore();
}

void ViewerTextEdit::handleGutterClick(const QPoint& position)
{
    const int foldWidth = foldColumnWidth();
    if (foldWidth <= 0 || position.x() < 0 || position.x() >= foldWidth || m_gutter == nullptr)
    {
        return;
    }
    const QPoint editorPoint = m_gutter->mapTo(this, position);
    const QPoint viewportPoint = viewport()->mapFrom(this, editorPoint);
    const QTextCursor cursor = cursorForPosition(QPoint(0, viewportPoint.y()));
    if (cursor.isNull())
    {
        return;
    }
    const int blockNumber = cursor.blockNumber();
    if (m_regionByHeader.contains(blockNumber))
    {
        toggleFold(blockNumber);
    }
}

void ViewerTextEdit::paintIndentGuides(const QRect& clipRect)
{
    if (clipRect.isEmpty())
    {
        return;
    }
    const qreal spaceWidth = static_cast<qreal>(fontMetrics().horizontalAdvance(QLatin1Char(' ')));
    if (spaceWidth <= 0.0)
    {
        return;
    }
    const qreal tabStop = qMax(spaceWidth, tabStopDistance());
    const qreal stepWidth = spaceWidth * indentGuideStep;
    const qreal maxWidth = stepWidth * maxIndentGuides;
    QColor guideColor = palette().color(QPalette::Text);
    guideColor.setAlpha(55);

    QTextDocument* doc = document();
    if (doc == nullptr)
    {
        return;
    }

    QPainter painter(viewport());
    painter.setClipRect(clipRect);
    painter.setPen(QPen(guideColor, 1));

    const QPointF offset = contentOffset();
    QTextBlock block = firstVisibleBlock();
    qreal top = block.isValid() ? blockBoundingGeometry(block).translated(offset).top() : 0.0;
    while (block.isValid())
    {
        const qreal height = block.isVisible() ? blockBoundingRect(block).height() : 0.0;
        const qreal bottom = top + height;
        if (top > clipRect.bottom() + 1)
        {
            break;
        }
        if (block.isVisible() && bottom >= clipRect.top() - 1)
        {
            QTextLayout* layout = block.layout();
            if (layout != nullptr && layout->lineCount() > 0)
            {
                const QTextLine firstLine = layout->lineAt(0);
                const qreal textX = offset.x() + firstLine.x();
                const int blockStart = block.position();
                const int maxChars = qMin(block.length() - 1, maxGuideScanChars);
                qreal indentWidth = 0.0;
                for (int i = 0; i < maxChars; ++i)
                {
                    const QChar character = doc->characterAt(blockStart + i);
                    if (character == u' ')
                    {
                        indentWidth += spaceWidth;
                    }
                    else if (character == u'\t')
                    {
                        const int stops = static_cast<int>(indentWidth / tabStop) + 1;
                        indentWidth = static_cast<qreal>(stops) * tabStop;
                    }
                    else
                    {
                        break;
                    }
                    if (indentWidth >= maxWidth)
                    {
                        indentWidth = maxWidth;
                        break;
                    }
                }
                int guideCount = static_cast<int>(indentWidth / stepWidth);
                if (guideCount > maxIndentGuides)
                {
                    guideCount = maxIndentGuides;
                }
                const int topPixel = qRound(top);
                const int bottomPixel = qRound(bottom);
                for (int guide = 1; guide <= guideCount; ++guide)
                {
                    const qreal x = textX + static_cast<qreal>(guide) * stepWidth;
                    if (x >= textX + indentWidth - 0.5)
                    {
                        break;
                    }
                    if (x < clipRect.left() - 1 || x > clipRect.right() + 1)
                    {
                        continue;
                    }
                    const int lineX = qRound(x);
                    painter.drawLine(lineX, topPixel, lineX, bottomPixel);
                }
            }
        }
        top = bottom;
        block = nextVisibleBlock(block);
    }
}

void ViewerTextEdit::setRangeVisible(int firstBlockNumber, int lastBlockNumber, bool visible)
{
    QTextDocument* doc = document();
    if (doc == nullptr)
    {
        return;
    }
    const int count = doc->blockCount();
    const int first = qMax(0, firstBlockNumber);
    const int last = qMin(count - 1, lastBlockNumber);
    for (int number = first; number <= last; ++number)
    {
        QTextBlock block = doc->findBlockByNumber(number);
        if (!block.isValid())
        {
            break;
        }
        if (block.isVisible() != visible)
        {
            block.setVisible(visible);
        }
    }
}

void ViewerTextEdit::markRangeDirty(int firstBlockNumber, int lastBlockNumber)
{
    QTextDocument* doc = document();
    if (doc == nullptr)
    {
        return;
    }
    const int firstNumber = qMax(0, firstBlockNumber);
    const int lastNumber = qMin(doc->blockCount() - 1, lastBlockNumber);
    if (firstNumber > lastNumber)
    {
        return;
    }
    const QTextBlock first = doc->findBlockByNumber(firstNumber);
    const QTextBlock last = doc->findBlockByNumber(lastNumber);
    if (!first.isValid() || !last.isValid())
    {
        return;
    }
    const int start = first.position();
    const int length = last.position() + last.length() - start;
    if (length > 0)
    {
        doc->markContentsDirty(start, length);
    }
}

bool ViewerTextEdit::hideNestedCollapsed(int parentHeader, int rangeEnd, int* dirtyEnd)
{
    QTextDocument* doc = document();
    if (doc == nullptr)
    {
        return false;
    }
    bool hidden = false;
    int hiddenUntil = parentHeader;
    for (const auto& region : std::as_const(m_regions))
    {
        if (region.headerLine <= parentHeader)
        {
            continue;
        }
        if (region.headerLine > rangeEnd)
        {
            break;
        }
        if (region.headerLine <= hiddenUntil || !m_collapsed.contains(region.headerLine))
        {
            continue;
        }
        setRangeVisible(region.headerLine + 1, region.lastLine, false);
        hiddenUntil = region.lastLine;
        if (dirtyEnd != nullptr && region.lastLine > *dirtyEnd)
        {
            *dirtyEnd = qMin(doc->blockCount() - 1, region.lastLine);
        }
        hidden = true;
    }
    return hidden;
}

bool ViewerTextEdit::collapseRegion(int headerBlockNumber)
{
    const auto it = m_regionByHeader.constFind(headerBlockNumber);
    if (it == m_regionByHeader.constEnd() || m_collapsed.contains(headerBlockNumber))
    {
        return false;
    }
    const fcsyntax::FoldRegion region = it.value();
    m_collapsed.insert(headerBlockNumber);
    setRangeVisible(region.headerLine + 1, region.lastLine, false);
    markRangeDirty(region.headerLine + 1, region.lastLine);
    return true;
}

bool ViewerTextEdit::expandRegion(int headerBlockNumber)
{
    const auto it = m_regionByHeader.constFind(headerBlockNumber);
    if (it == m_regionByHeader.constEnd() || !m_collapsed.contains(headerBlockNumber))
    {
        return false;
    }
    const fcsyntax::FoldRegion region = it.value();
    m_collapsed.remove(headerBlockNumber);
    setRangeVisible(region.headerLine + 1, region.lastLine, true);
    int dirtyEnd = region.lastLine;
    hideNestedCollapsed(headerBlockNumber, region.lastLine, &dirtyEnd);
    markRangeDirty(region.headerLine + 1, dirtyEnd);
    return true;
}

void ViewerTextEdit::refreshAfterFoldChange()
{
    updateBraceFromCursor();
    updateGutterGeometry();
    if (m_gutter != nullptr)
    {
        m_gutter->update();
    }
    viewport()->update();
    rebuildExtraSelections();
}

void ViewerTextEdit::setFoldRegions(const QList<fcsyntax::FoldRegion>& regions)
{
    QTextDocument* doc = document();
    if (doc != nullptr)
    {
        QList<QPair<int, int>> intervals;
        for (const auto& region : std::as_const(m_regions))
        {
            if (m_collapsed.contains(region.headerLine))
            {
                intervals.append(qMakePair(region.headerLine + 1, region.lastLine));
            }
        }
        std::sort(intervals.begin(), intervals.end(), [](const auto& left, const auto& right) {
            if (left.first != right.first)
            {
                return left.first < right.first;
            }
            return left.second < right.second;
        });
        QList<QPair<int, int>> merged;
        for (const auto& interval : std::as_const(intervals))
        {
            if (!merged.isEmpty() && interval.first <= merged.last().second + 1)
            {
                if (interval.second > merged.last().second)
                {
                    merged.last().second = interval.second;
                }
            }
            else
            {
                merged.append(interval);
            }
        }
        for (const auto& interval : std::as_const(merged))
        {
            setRangeVisible(interval.first, interval.second, true);
            markRangeDirty(interval.first, interval.second);
        }
    }

    m_regions.clear();
    m_regionByHeader.clear();
    m_collapsed.clear();

    const int count = doc != nullptr ? doc->blockCount() : 0;
    QList<fcsyntax::FoldRegion> valid;
    valid.reserve(regions.size());
    for (const auto& region : regions)
    {
        if (region.headerLine < 0 || region.lastLine <= region.headerLine || region.lastLine >= count)
        {
            continue;
        }
        valid.append(region);
    }
    std::sort(valid.begin(), valid.end(), [](const auto& left, const auto& right) {
        if (left.headerLine != right.headerLine)
        {
            return left.headerLine < right.headerLine;
        }
        return left.lastLine < right.lastLine;
    });
    for (const auto& region : std::as_const(valid))
    {
        if (m_regionByHeader.contains(region.headerLine))
        {
            continue;
        }
        m_regions.append(region);
        m_regionByHeader.insert(region.headerLine, region);
    }

    updateBraceFromCursor();
    updateGutterGeometry();
    if (m_gutter != nullptr)
    {
        m_gutter->update();
    }
    viewport()->update();
    rebuildExtraSelections();
    emit foldChanged();
}

QList<fcsyntax::FoldRegion> ViewerTextEdit::foldRegions() const
{
    return m_regions;
}

bool ViewerTextEdit::isLineCollapsed(int headerBlockNumber) const
{
    return m_regionByHeader.contains(headerBlockNumber) && m_collapsed.contains(headerBlockNumber);
}

void ViewerTextEdit::toggleFold(int headerBlockNumber)
{
    if (!m_regionByHeader.contains(headerBlockNumber))
    {
        return;
    }
    bool changed = false;
    if (m_collapsed.contains(headerBlockNumber))
    {
        changed = expandRegion(headerBlockNumber);
    }
    else
    {
        changed = collapseRegion(headerBlockNumber);
        if (changed)
        {
            QTextDocument* doc = document();
            const QTextCursor cursor = textCursor();
            const QTextBlock positionBlock = doc->findBlock(cursor.position());
            const QTextBlock anchorBlock = doc->findBlock(cursor.anchor());
            bool hiddenSelection = (positionBlock.isValid() && !positionBlock.isVisible()) ||
                                   (anchorBlock.isValid() && !anchorBlock.isVisible());
            if (!hiddenSelection && cursor.hasSelection())
            {
                const auto regionIt = m_regionByHeader.constFind(headerBlockNumber);
                const QTextBlock firstHidden = doc->findBlockByNumber(headerBlockNumber + 1);
                const QTextBlock lastHidden = doc->findBlockByNumber(regionIt != m_regionByHeader.constEnd()
                                                                         ? regionIt.value().lastLine
                                                                         : headerBlockNumber);
                if (firstHidden.isValid() && lastHidden.isValid())
                {
                    const int hiddenStart = firstHidden.position();
                    const int hiddenEnd = lastHidden.position() + lastHidden.length();
                    hiddenSelection = cursor.selectionEnd() > hiddenStart && cursor.selectionStart() < hiddenEnd;
                }
            }
            if (hiddenSelection)
            {
                const QTextBlock headerBlock = doc->findBlockByNumber(headerBlockNumber);
                if (headerBlock.isValid())
                {
                    m_guardCursor = true;
                    QTextCursor moved(doc);
                    moved.setPosition(headerBlock.position());
                    setTextCursor(moved);
                    ensureCursorVisible();
                    m_guardCursor = false;
                }
            }
        }
    }
    if (changed)
    {
        refreshAfterFoldChange();
        emit foldChanged();
    }
}

bool ViewerTextEdit::expandRegionsContainingBlock(int blockNumber)
{
    QList<int> headers;
    for (const int header : std::as_const(m_collapsed))
    {
        const auto it = m_regionByHeader.constFind(header);
        if (it != m_regionByHeader.constEnd() && header < blockNumber && blockNumber <= it.value().lastLine)
        {
            headers.append(header);
        }
    }
    if (headers.isEmpty())
    {
        return false;
    }
    std::sort(headers.begin(), headers.end());
    bool changed = false;
    for (const int header : std::as_const(headers))
    {
        if (m_collapsed.contains(header) && expandRegion(header))
        {
            changed = true;
        }
    }
    return changed;
}

void ViewerTextEdit::revealPosition(int position)
{
    QTextDocument* doc = document();
    if (doc == nullptr)
    {
        return;
    }
    const int maxCursor = qMax(0, doc->characterCount() - 1);
    const int clamped = qBound(0, position, maxCursor);
    const int blockNumber = doc->findBlock(clamped).blockNumber();
    const bool changed = expandRegionsContainingBlock(blockNumber);

    int target = clamped;
    QTextBlock block = doc->findBlock(target);
    if (block.isValid() && !block.isVisible())
    {
        QTextBlock visible = block.previous();
        while (visible.isValid() && !visible.isVisible())
        {
            visible = visible.previous();
        }
        if (!visible.isValid())
        {
            visible = block.next();
            while (visible.isValid() && !visible.isVisible())
            {
                visible = visible.next();
            }
        }
        if (visible.isValid())
        {
            target = visible.position();
        }
    }

    if (changed)
    {
        refreshAfterFoldChange();
    }
    m_guardCursor = true;
    QTextCursor cursor(doc);
    cursor.setPosition(target);
    setTextCursor(cursor);
    ensureCursorVisible();
    m_guardCursor = false;
    updateBraceFromCursor();
    if (changed)
    {
        emit foldChanged();
    }
}

void ViewerTextEdit::selectAndReveal(int position, int length)
{
    QTextDocument* doc = document();
    if (doc == nullptr)
    {
        return;
    }
    const int maxCursor = qMax(0, doc->characterCount() - 1);
    const int start = qBound(0, position, maxCursor);
    const int clampedLength = qMax(0, length);
    const int end = start > maxCursor - clampedLength ? maxCursor : start + clampedLength;
    bool changed = expandRegionsContainingBlock(doc->findBlock(start).blockNumber());
    const int endBlockPosition = end > start ? end - 1 : start;
    if (expandRegionsContainingBlock(doc->findBlock(endBlockPosition).blockNumber()))
    {
        changed = true;
    }
    if (changed)
    {
        refreshAfterFoldChange();
    }
    m_guardCursor = true;
    QTextCursor cursor(doc);
    cursor.setPosition(start);
    if (end > start)
    {
        cursor.setPosition(end, QTextCursor::KeepAnchor);
    }
    setTextCursor(cursor);
    ensureCursorVisible();
    m_guardCursor = false;
    updateBraceFromCursor();
    if (changed)
    {
        emit foldChanged();
    }
}

void ViewerTextEdit::onCursorPositionChanged()
{
    if (m_guardCursor)
    {
        return;
    }
    const QTextBlock block = textCursor().block();
    if (block.isValid() && !block.isVisible())
    {
        m_guardCursor = true;
        revealPosition(textCursor().position());
        m_guardCursor = false;
    }
    updateBraceFromCursor();
}

void ViewerTextEdit::onContentsChanged()
{
    m_hoverPosition = -1;
    m_lastHoverPoint = QPoint(-1, -1);
    m_hoverBraceOpen = -1;
    m_hoverBraceClose = -1;
    updateBraceFromCursor();
    rebuildExtraSelections();
}

bool ViewerTextEdit::matchBracketCandidate(int index, int* openPosition, int* closePosition) const
{
    QTextDocument* doc = document();
    if (doc == nullptr)
    {
        return false;
    }
    const int contentCount = qMax(0, doc->characterCount() - 1);
    if (index < 0 || index >= contentCount)
    {
        return false;
    }
    const QChar character = doc->characterAt(index);
    const bool opening = isOpeningBracket(character);
    if (!opening && !isClosingBracket(character))
    {
        return false;
    }
    const QTextBlock block = doc->findBlock(index);
    if (!block.isValid() || !block.isVisible())
    {
        return false;
    }
    if (opening)
    {
        if (!isCodePosition(index))
        {
            return false;
        }
        int match = -1;
        if (!scanForwardMatch(index, character, matchingClose(character), &match))
        {
            return false;
        }
        if (openPosition != nullptr)
        {
            *openPosition = index;
        }
        if (closePosition != nullptr)
        {
            *closePosition = match;
        }
        return true;
    }
    int match = -1;
    if (!scanBackwardMatch(index, matchingOpen(character), character, &match))
    {
        return false;
    }
    if (openPosition != nullptr)
    {
        *openPosition = match;
    }
    if (closePosition != nullptr)
    {
        *closePosition = index;
    }
    return true;
}

bool ViewerTextEdit::matchBracketsAt(int position, int* openPosition, int* closePosition) const
{
    QTextDocument* doc = document();
    if (doc == nullptr)
    {
        return false;
    }
    const int contentCount = qMax(0, doc->characterCount() - 1);
    const int candidates[2] = {position, position - 1};
    for (const int index : candidates)
    {
        if (index < 0 || index >= contentCount)
        {
            continue;
        }
        const QChar character = doc->characterAt(index);
        if (!isOpeningBracket(character) && !isClosingBracket(character))
        {
            continue;
        }
        return matchBracketCandidate(index, openPosition, closePosition);
    }
    return false;
}

bool ViewerTextEdit::isCodePosition(int index) const
{
    QTextDocument* doc = document();
    if (doc == nullptr)
    {
        return false;
    }
    const int contentCount = qMax(0, doc->characterCount() - 1);
    if (index < 0 || index >= contentCount)
    {
        return false;
    }
    const int minimumStart = qMax(0, index - linePrefixScanLimit);
    int lineStart = index;
    while (lineStart > minimumStart)
    {
        if (isNewline(doc->characterAt(lineStart - 1)))
        {
            break;
        }
        --lineStart;
    }

    bool lineComment = false;
    bool blockComment = false;
    QChar quote;
    for (int i = lineStart; i < index; ++i)
    {
        const QChar character = doc->characterAt(i);
        const bool hasNext = i + 1 < contentCount;
        const QChar next = hasNext ? doc->characterAt(i + 1) : QChar();
        if (lineComment)
        {
            if (isNewline(character))
            {
                lineComment = false;
            }
            continue;
        }
        if (blockComment)
        {
            if (character == u'*' && hasNext && next == u'/')
            {
                blockComment = false;
                ++i;
            }
            continue;
        }
        if (!quote.isNull())
        {
            if (character == u'\\' && hasNext)
            {
                ++i;
                continue;
            }
            if (character == quote || isNewline(character))
            {
                quote = QChar();
            }
            continue;
        }
        if (character == u'/' && hasNext && next == u'/')
        {
            lineComment = true;
            ++i;
            continue;
        }
        if (character == u'/' && hasNext && next == u'*')
        {
            blockComment = true;
            ++i;
            continue;
        }
        if (character == u'"' || character == u'\'' || character == u'`')
        {
            quote = character;
        }
    }
    return !lineComment && !blockComment && quote.isNull();
}

bool ViewerTextEdit::scanForwardMatch(int openIndex, QChar open, QChar close, int* closeIndex) const
{
    QTextDocument* doc = document();
    if (doc == nullptr)
    {
        return false;
    }
    const int contentCount = qMax(0, doc->characterCount() - 1);
    bool lineComment = false;
    bool blockComment = false;
    QChar quote;
    int depth = 0;
    int steps = 0;
    for (int i = openIndex; i < contentCount && steps < maxBracketSteps; ++i, ++steps)
    {
        const QChar character = doc->characterAt(i);
        const bool hasNext = i + 1 < contentCount;
        const QChar next = hasNext ? doc->characterAt(i + 1) : QChar();
        if (lineComment)
        {
            if (isNewline(character))
            {
                lineComment = false;
            }
            continue;
        }
        if (blockComment)
        {
            if (character == u'*' && hasNext && next == u'/')
            {
                blockComment = false;
                ++i;
                ++steps;
            }
            continue;
        }
        if (!quote.isNull())
        {
            if (character == u'\\' && hasNext)
            {
                ++i;
                ++steps;
                continue;
            }
            if (character == quote || isNewline(character))
            {
                quote = QChar();
            }
            continue;
        }
        if (character == u'/' && hasNext && next == u'/')
        {
            lineComment = true;
            ++i;
            ++steps;
            continue;
        }
        if (character == u'/' && hasNext && next == u'*')
        {
            blockComment = true;
            ++i;
            ++steps;
            continue;
        }
        if (character == u'"' || character == u'\'' || character == u'`')
        {
            quote = character;
            continue;
        }
        if (character == open)
        {
            ++depth;
        }
        else if (character == close)
        {
            if (depth > 0)
            {
                --depth;
                if (depth == 0)
                {
                    if (closeIndex != nullptr)
                    {
                        *closeIndex = i;
                    }
                    return true;
                }
            }
        }
    }
    return false;
}

bool ViewerTextEdit::scanBackwardMatch(int closeIndex, QChar open, QChar close, int* openIndex) const
{
    QTextDocument* doc = document();
    if (doc == nullptr)
    {
        return false;
    }
    const int contentCount = qMax(0, doc->characterCount() - 1);
    if (closeIndex < 0 || closeIndex >= contentCount)
    {
        return false;
    }
    const int windowStart = qMax(0, closeIndex - maxBracketSteps);
    int scanStart = windowStart;
    if (windowStart > 0)
    {
        int probe = windowStart;
        while (probe < closeIndex && !isNewline(doc->characterAt(probe)))
        {
            ++probe;
        }
        if (probe < closeIndex && isNewline(doc->characterAt(probe)))
        {
            scanStart = probe + 1;
        }
    }

    bool lineComment = false;
    bool blockComment = false;
    QChar quote;
    QList<int> openStack;
    int steps = 0;
    for (int i = scanStart; i <= closeIndex && i < contentCount && steps < maxBracketSteps; ++i, ++steps)
    {
        const QChar character = doc->characterAt(i);
        const bool hasNext = i + 1 < contentCount;
        const QChar next = hasNext ? doc->characterAt(i + 1) : QChar();
        bool code = false;
        if (lineComment)
        {
            if (isNewline(character))
            {
                lineComment = false;
            }
        }
        else if (blockComment)
        {
            if (character == u'*' && hasNext && next == u'/')
            {
                blockComment = false;
                ++i;
                ++steps;
            }
        }
        else if (!quote.isNull())
        {
            if (character == u'\\' && hasNext)
            {
                ++i;
                ++steps;
            }
            else if (character == quote || isNewline(character))
            {
                quote = QChar();
            }
        }
        else if (character == u'/' && hasNext && next == u'/')
        {
            lineComment = true;
            ++i;
            ++steps;
        }
        else if (character == u'/' && hasNext && next == u'*')
        {
            blockComment = true;
            ++i;
            ++steps;
        }
        else if (character == u'"' || character == u'\'' || character == u'`')
        {
            quote = character;
        }
        else
        {
            code = true;
        }
        if (i == closeIndex)
        {
            if (!code || openStack.isEmpty())
            {
                return false;
            }
            if (openIndex != nullptr)
            {
                *openIndex = openStack.constLast();
            }
            return true;
        }
        if (code)
        {
            if (character == open)
            {
                openStack.append(i);
            }
            else if (character == close && !openStack.isEmpty())
            {
                openStack.removeLast();
            }
        }
    }
    return false;
}

void ViewerTextEdit::updateBraceFromCursor()
{
    int open = -1;
    int close = -1;
    if (matchBracketsAt(textCursor().position(), &open, &close))
    {
        m_cursorBraceOpen = open;
        m_cursorBraceClose = close;
    }
    else
    {
        m_cursorBraceOpen = -1;
        m_cursorBraceClose = -1;
    }
    applyEffectiveBrace();
}

void ViewerTextEdit::updateBraceFromHover(const QPoint& viewportPosition)
{
    if (viewportPosition == m_lastHoverPoint)
    {
        return;
    }
    m_lastHoverPoint = viewportPosition;
    const int position = cursorForPosition(viewportPosition).position();
    if (position == m_hoverPosition)
    {
        return;
    }
    m_hoverPosition = position;
    int open = -1;
    int close = -1;
    if (matchBracketsAt(position, &open, &close))
    {
        m_hoverBraceOpen = open;
        m_hoverBraceClose = close;
    }
    else
    {
        m_hoverBraceOpen = -1;
        m_hoverBraceClose = -1;
    }
    applyEffectiveBrace();
}

void ViewerTextEdit::clearHoverBrace()
{
    m_hoverPosition = -1;
    m_lastHoverPoint = QPoint(-1, -1);
    m_hoverBraceOpen = -1;
    m_hoverBraceClose = -1;
    applyEffectiveBrace();
}

void ViewerTextEdit::applyEffectiveBrace()
{
    int open = -1;
    int close = -1;
    if (m_hoverBraceOpen >= 0 && m_hoverBraceClose >= 0)
    {
        open = m_hoverBraceOpen;
        close = m_hoverBraceClose;
    }
    else
    {
        open = m_cursorBraceOpen;
        close = m_cursorBraceClose;
    }
    if (open == m_braceOpen && close == m_braceClose)
    {
        return;
    }
    m_braceOpen = open;
    m_braceClose = close;
    rebuildExtraSelections();
}

void ViewerTextEdit::setSearchHighlights(const QList<QTextCursor>& matches, const QTextCursor& current)
{
    m_searchMatches = matches;
    m_searchCurrent = current;
    rebuildExtraSelections();
}

void ViewerTextEdit::clearSearchHighlights()
{
    m_searchMatches.clear();
    m_searchCurrent = QTextCursor();
    rebuildExtraSelections();
}

QTextCursor ViewerTextEdit::makeSelectionCursor(int position, int length) const
{
    QTextDocument* doc = document();
    if (doc == nullptr || length <= 0 || position < 0)
    {
        return {};
    }
    const int maxCursor = qMax(0, doc->characterCount() - 1);
    if (position >= maxCursor)
    {
        return {};
    }
    const int end = position > maxCursor - length ? maxCursor : position + length;
    if (end <= position)
    {
        return {};
    }
    QTextCursor cursor(doc);
    cursor.setPosition(position);
    cursor.setPosition(end, QTextCursor::KeepAnchor);
    return cursor;
}

void ViewerTextEdit::highlightSymbolOccurrences(const QList<int>& positions, int length, int declarationPosition)
{
    m_symbolOccurrences.clear();
    m_symbolDeclaration = QTextCursor();
    for (const int position : positions)
    {
        const QTextCursor cursor = makeSelectionCursor(position, length);
        if (!cursor.isNull())
        {
            m_symbolOccurrences.append(cursor);
        }
    }
    if (declarationPosition >= 0)
    {
        const QTextCursor cursor = makeSelectionCursor(declarationPosition, length);
        if (!cursor.isNull())
        {
            m_symbolDeclaration = cursor;
        }
    }
    rebuildExtraSelections();
}

void ViewerTextEdit::clearSymbolHighlights()
{
    m_symbolOccurrences.clear();
    m_symbolDeclaration = QTextCursor();
    rebuildExtraSelections();
}

bool ViewerTextEdit::selectionVisible(const QTextCursor& cursor) const
{
    QTextDocument* doc = document();
    if (doc == nullptr || cursor.isNull() || cursor.document() != doc || !cursor.hasSelection())
    {
        return false;
    }
    const int start = cursor.selectionStart();
    const int end = cursor.selectionEnd();
    if (end <= start)
    {
        return false;
    }
    const QTextBlock first = doc->findBlock(start);
    const QTextBlock last = doc->findBlock(qMax(start, end - 1));
    return first.isValid() && first.isVisible() && last.isValid() && last.isVisible();
}

void ViewerTextEdit::rebuildExtraSelections()
{
    QList<QTextEdit::ExtraSelection> selections;
    QTextDocument* doc = document();
    if (doc != nullptr)
    {
        const QColor highlight = palette().color(QPalette::Highlight);
        const QColor highlightedText = palette().color(QPalette::HighlightedText);

        QTextCharFormat searchMatchFormat;
        searchMatchFormat.setBackground(colorWithAlpha(highlight, 60));

        QTextCharFormat searchCurrentFormat;
        searchCurrentFormat.setBackground(colorWithAlpha(highlight, 140));
        searchCurrentFormat.setForeground(highlightedText);

        QTextCharFormat symbolFormat;
        symbolFormat.setBackground(colorWithAlpha(highlight, 45));

        QTextCharFormat declarationFormat;
        declarationFormat.setBackground(colorWithAlpha(highlight, 110));
        declarationFormat.setFontUnderline(true);
        declarationFormat.setUnderlineColor(highlight);

        QTextCharFormat braceFormat;
        braceFormat.setBackground(colorWithAlpha(highlight, 130));
        braceFormat.setForeground(highlightedText);

        const auto append = [&selections](const QTextCursor& cursor, const QTextCharFormat& format) {
            QTextEdit::ExtraSelection selection;
            selection.cursor = cursor;
            selection.format = format;
            selections.append(selection);
        };

        for (const QTextCursor& cursor : std::as_const(m_searchMatches))
        {
            if (selectionVisible(cursor))
            {
                append(cursor, searchMatchFormat);
            }
        }
        if (selectionVisible(m_searchCurrent))
        {
            append(m_searchCurrent, searchCurrentFormat);
        }
        for (const QTextCursor& cursor : std::as_const(m_symbolOccurrences))
        {
            if (selectionVisible(cursor))
            {
                append(cursor, symbolFormat);
            }
        }
        if (selectionVisible(m_symbolDeclaration))
        {
            append(m_symbolDeclaration, declarationFormat);
        }
        if (m_braceOpen >= 0 && m_braceClose >= 0)
        {
            const QTextCursor openCursor = makeSelectionCursor(m_braceOpen, 1);
            const QTextCursor closeCursor = makeSelectionCursor(m_braceClose, 1);
            if (selectionVisible(openCursor))
            {
                append(openCursor, braceFormat);
            }
            if (selectionVisible(closeCursor))
            {
                append(closeCursor, braceFormat);
            }
        }
    }
    setExtraSelections(selections);
}

} // namespace fc
