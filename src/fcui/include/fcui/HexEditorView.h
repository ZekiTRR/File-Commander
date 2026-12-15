#pragma once

#include <QAbstractScrollArea>
#include <QByteArray>
#include <QList>
#include <QPoint>
#include <QRect>
#include <QString>

namespace fc {

// Editable hex editor: virtualized painting (only visible rows),
// with nibble typing (overwrite/insert), selection, undo/redo and save/revert.
// Bytes differing from the loaded/last-saved buffer are tinted amber.
class HexEditorView final : public QAbstractScrollArea
{
    Q_OBJECT

public:
    explicit HexEditorView(QWidget* parent = nullptr);

    // Reads the whole file (bounded to 512 MiB; larger files are refused
    // with lastError set); clears edits/undo.
    void loadFile(const QString& path);
    // In-memory buffer mode: save() is a no-op returning false unless
    // displayPath is given, in which case it is used as the save path.
    void setData(const QByteArray& bytes, const QString& displayPath = {});
    [[nodiscard]] QString filePath() const;
    [[nodiscard]] QByteArray data() const;
    [[nodiscard]] bool isModified() const;
    void setReadOnly(bool readOnly);
    [[nodiscard]] bool isReadOnly() const;
    [[nodiscard]] QString lastError() const;
    [[nodiscard]] qint64 cursorOffset() const;
    [[nodiscard]] bool hasSelection() const;
    [[nodiscard]] qint64 selectionBegin() const;
    [[nodiscard]] qint64 selectionEnd() const;

public slots:
    // Writes the buffer to filePath (truncate). False when read-only, when
    // there is no path, or on write failure (lastError is set).
    bool save();
    void revert(); // reload from file (or the original buffer)
    void undo();
    void redo();
    // Selects the next/previous match, moves the cursor to it and scrolls.
    bool findNext(const QByteArray& needle, bool backwards = false);
    void gotoOffset(qint64 offset);

signals:
    void modifiedChanged(bool modified);
    void cursorOffsetChanged(qint64 offset);
    // Emitted instead of saving directly (Ctrl+S): the owner decides when a
    // write is safe (confirmation + backup), then calls save().
    void saveRequested();

protected:
    void changeEvent(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;

private:
    struct Edit {
        qsizetype offset = 0;
        QByteArray removed;
        QByteArray inserted;
    };

    void updateFontMetrics();
    void updateScrollBars();
    void ensureCursorVisible();
    void applyEdit(const Edit& edit, bool record);
    // Commits a half-typed overwrite byte as a single undo Edit (the high
    // nibble is already applied to m_data; the Edit is recorded here).
    void commitPendingOverwrite();
    void cancelPendingNibble();
    void prepareForCursorMove();
    void refreshModifiedFlag();
    void resetBuffer(const QByteArray& bytes, const QString& path);
    void deleteRange(qsizetype begin, qsizetype end);
    void typeHexDigit(int value);
    void moveCursorTo(qsizetype offset, bool extendSelection);
    void setCursorOffset(qsizetype offset, int nibble = 0);
    void clearSelection();
    void updateSelectionFromAnchor();
    [[nodiscard]] qsizetype clampOffset(qsizetype offset) const;
    [[nodiscard]] bool byteDiffersFromOriginal(qsizetype offset) const;
    [[nodiscard]] qsizetype offsetAtPoint(const QPoint& pos, int* nibble = nullptr) const;
    [[nodiscard]] int hexAreaWidth() const;
    [[nodiscard]] int hexColumnX(int column) const;
    [[nodiscard]] int asciiX() const;
    [[nodiscard]] QRect hexByteRect(qsizetype offset) const;
    [[nodiscard]] QRect asciiByteRect(qsizetype offset) const;

    QByteArray m_data; // current buffer
    QByteArray m_original; // buffer as loaded/last saved
    QString m_filePath;
    bool m_readOnly = false;
    bool m_dirty = false; // cached (m_data != m_original), refreshed per mutation
    qsizetype m_cursor = 0; // byte offset of cursor
    int m_nibble = 0; // 0 = high nibble next, 1 = low nibble next (overwrite mode)
    bool m_insertMode = false;
    int m_pendingNibble = -1; // insert/selection-replace first nibble, -1 = none
    QByteArray m_overwriteRemoved; // pre-edit byte(s) of a half-typed overwrite
    qsizetype m_selectionBegin = -1; // -1 = no selection active
    qsizetype m_selectionEnd = -1; // exclusive
    qsizetype m_selectionAnchor = -1; // drag/shift-selection anchor, -1 = none
    QList<Edit> m_undoStack, m_redoStack;
    int m_bytesPerRow = 16;
    int m_rowHeight = 0, m_addressWidth = 0, m_hexCharWidth = 0;
    QString m_lastError;
};

} // namespace fc
