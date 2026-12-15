#pragma once

#include "ViewerLex.h"

#include <QHash>
#include <QList>
#include <QPlainTextEdit>
#include <QPoint>
#include <QRect>
#include <QSet>
#include <QTextBlock>
#include <QTextCursor>

class QEvent;
class QPainter;
class QPaintEvent;
class QResizeEvent;

namespace fc {

class ViewerTextEditGutter;

class ViewerTextEdit final : public QPlainTextEdit
{
    Q_OBJECT

public:
    explicit ViewerTextEdit(QWidget* parent = nullptr);

    bool lineNumbersVisible() const;
    void setLineNumbersVisible(bool visible);

    bool indentGuidesEnabled() const;
    void setIndentGuidesEnabled(bool enabled);

    void setFoldRegions(const QList<fcsyntax::FoldRegion>& regions);
    QList<fcsyntax::FoldRegion> foldRegions() const;
    bool isLineCollapsed(int headerBlockNumber) const;
    void toggleFold(int headerBlockNumber);

    void revealPosition(int position);
    void selectAndReveal(int position, int length);

    void setSearchHighlights(const QList<QTextCursor>& matches, const QTextCursor& current = QTextCursor());
    void clearSearchHighlights();

    void highlightSymbolOccurrences(const QList<int>& positions, int length, int declarationPosition = -1);
    void clearSymbolHighlights();

    bool matchBracketsAt(int position, int* openPosition = nullptr, int* closePosition = nullptr) const;

signals:
    void foldChanged();
    void lineNumbersVisibilityChanged(bool visible);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void scrollContentsBy(int dx, int dy) override;
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    friend class ViewerTextEditGutter;

    void updateGutterGeometry();
    int gutterWidth() const;
    int foldColumnWidth() const;
    void paintGutter(QPainter& painter, const QRect& clipRect);
    void handleGutterClick(const QPoint& position);
    void paintIndentGuides(const QRect& clipRect);
    QTextBlock nextVisibleBlock(const QTextBlock& block) const;

    void markRangeDirty(int firstBlockNumber, int lastBlockNumber);
    void setRangeVisible(int firstBlockNumber, int lastBlockNumber, bool visible);
    bool hideNestedCollapsed(int parentHeader, int rangeEnd, int* dirtyEnd);
    bool expandRegion(int headerBlockNumber);
    bool collapseRegion(int headerBlockNumber);
    bool expandRegionsContainingBlock(int blockNumber);
    void refreshAfterFoldChange();
    void onCursorPositionChanged();
    void onContentsChanged();

    bool matchBracketCandidate(int index, int* openPosition, int* closePosition) const;
    bool scanForwardMatch(int openIndex, QChar open, QChar close, int* closeIndex) const;
    bool scanBackwardMatch(int closeIndex, QChar open, QChar close, int* openIndex) const;
    bool isCodePosition(int index) const;

    void updateBraceFromCursor();
    void updateBraceFromHover(const QPoint& viewportPosition);
    void clearHoverBrace();
    void applyEffectiveBrace();
    void rebuildExtraSelections();
    bool selectionVisible(const QTextCursor& cursor) const;
    QTextCursor makeSelectionCursor(int position, int length) const;

    ViewerTextEditGutter* m_gutter = nullptr;
    int m_gutterWidth = 0;
    bool m_lineNumbersVisible = true;
    bool m_indentGuidesEnabled = true;

    QList<fcsyntax::FoldRegion> m_regions;
    QHash<int, fcsyntax::FoldRegion> m_regionByHeader;
    QSet<int> m_collapsed;

    int m_braceOpen = -1;
    int m_braceClose = -1;
    int m_cursorBraceOpen = -1;
    int m_cursorBraceClose = -1;
    int m_hoverBraceOpen = -1;
    int m_hoverBraceClose = -1;
    int m_hoverPosition = -1;
    QPoint m_lastHoverPoint = QPoint(-1, -1);

    QList<QTextCursor> m_searchMatches;
    QTextCursor m_searchCurrent;
    QList<QTextCursor> m_symbolOccurrences;
    QTextCursor m_symbolDeclaration;

    bool m_guardCursor = false;
};

} // namespace fc
