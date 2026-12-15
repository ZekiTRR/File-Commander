#include "fcui/HexEditorView.h"

#include "fccore/PathUtils.h"

#include <QEvent>
#include <QFile>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>

#include <algorithm>
#include <cmath>

namespace fc {
namespace {

constexpr char hexDigits[] = "0123456789ABCDEF";

// Whole-file loads are bounded: the editor edits an in-memory buffer, so
// refuse files that cannot reasonably be held (mirrors the archive cap).
constexpr qint64 maxLoadBytes = 512ll * 1024 * 1024;

// Amber foreground for bytes that differ from the loaded/last-saved buffer.
const QColor modifiedColor(217, 119, 6);

} // namespace

HexEditorView::HexEditorView(QWidget* parent)
    : QAbstractScrollArea(parent)
{
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPointSize(10);
    setFont(font);
    setFocusPolicy(Qt::StrongFocus);
    viewport()->setCursor(Qt::IBeamCursor);
    viewport()->setMouseTracking(true);
    setMouseTracking(true);

    verticalScrollBar()->setSingleStep(1);
    connect(verticalScrollBar(), &QScrollBar::valueChanged, viewport(), qOverload<>(&QWidget::update));
    updateFontMetrics();
    updateScrollBars();
}

QString HexEditorView::filePath() const
{
    return m_filePath;
}

QByteArray HexEditorView::data() const
{
    return m_data;
}

bool HexEditorView::isModified() const
{
    // Cached flag refreshed after every mutation; no comparison on query.
    return m_dirty;
}

bool HexEditorView::isReadOnly() const
{
    return m_readOnly;
}

QString HexEditorView::lastError() const
{
    return m_lastError;
}

void HexEditorView::setReadOnly(bool readOnly)
{
    if (m_readOnly == readOnly)
    {
        return;
    }
    if (readOnly)
    {
        // Finish/cancel any half-typed byte before locking the buffer.
        commitPendingOverwrite();
        cancelPendingNibble();
    }
    m_readOnly = readOnly;
    viewport()->update();
}

void HexEditorView::loadFile(const QString& path)
{
    QFile file(toWin32Path(path));
    if (!file.open(QIODevice::ReadOnly))
    {
        resetBuffer({}, {});
        m_lastError = file.errorString();
        return;
    }
    if (file.size() > maxLoadBytes)
    {
        resetBuffer({}, {});
        m_lastError = tr("File is too large for the hex editor (%1 bytes, limit %2)")
                          .arg(file.size())
                          .arg(maxLoadBytes);
        return;
    }
    const QByteArray bytes = file.readAll();
    if (file.error() != QFileDevice::NoError)
    {
        resetBuffer({}, {});
        m_lastError = file.errorString();
        return;
    }
    // Deliberately leaves the read-only flag untouched: the caller decides
    // via setReadOnly() whether a loaded file starts out editable.
    resetBuffer(bytes, path);
}

void HexEditorView::setData(const QByteArray& bytes, const QString& displayPath)
{
    // Without displayPath the buffer has no path and save() returns false.
    resetBuffer(bytes, displayPath);
}

void HexEditorView::resetBuffer(const QByteArray& bytes, const QString& path)
{
    const bool wasModified = m_dirty;
    m_data = bytes;
    m_original = bytes;
    m_filePath = path;
    m_undoStack.clear();
    m_redoStack.clear();
    m_lastError.clear();
    m_nibble = 0;
    m_pendingNibble = -1;
    m_overwriteRemoved.clear();
    clearSelection();
    verticalScrollBar()->setValue(0);
    horizontalScrollBar()->setValue(0);
    updateScrollBars();
    m_dirty = false;
    if (wasModified)
    {
        emit modifiedChanged(false);
    }
    setCursorOffset(0, 0);
    viewport()->update();
}

bool HexEditorView::save()
{
    if (m_readOnly)
    {
        m_lastError = tr("Cannot save a read-only buffer.");
        return false;
    }
    if (m_filePath.isEmpty())
    {
        m_lastError = tr("Cannot save without a file path.");
        return false;
    }
    // A half-typed overwrite byte belongs to the saved data; a pending
    // insert/selection nibble is not part of the buffer and is discarded.
    commitPendingOverwrite();
    cancelPendingNibble();

    QFile file(toWin32Path(m_filePath));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        m_lastError = file.errorString();
        return false;
    }
    const qint64 written = file.write(m_data);
    bool ok = written == static_cast<qint64>(m_data.size());
    if (ok && !file.flush())
    {
        ok = false;
    }
    const QString error = file.errorString();
    file.close();
    if (!ok)
    {
        m_lastError = error.isEmpty() ? tr("Failed to write the file.") : error;
        return false;
    }

    m_original = m_data;
    m_lastError.clear();
    m_undoStack.clear();
    m_redoStack.clear();
    refreshModifiedFlag();
    viewport()->update();
    return true;
}

void HexEditorView::revert()
{
    // Discard any half-typed byte; the reload below replaces the buffer.
    m_pendingNibble = -1;
    m_nibble = 0;
    m_overwriteRemoved.clear();
    clearSelection();

    QByteArray restored = m_original;
    if (!m_filePath.isEmpty())
    {
        QFile file(toWin32Path(m_filePath));
        if (file.open(QIODevice::ReadOnly) && file.size() <= maxLoadBytes)
        {
            const QByteArray fromFile = file.readAll();
            if (file.error() == QFileDevice::NoError)
            {
                restored = fromFile;
                m_original = fromFile;
                m_lastError.clear();
            }
            else
            {
                m_lastError = file.errorString();
            }
        }
        else
        {
            // Fall back to the in-memory original buffer.
            m_lastError = file.isOpen()
                              ? tr("File is too large for the hex editor (%1 bytes, limit %2)")
                                    .arg(file.size())
                                    .arg(maxLoadBytes)
                              : file.errorString();
        }
    }

    m_data = restored;
    m_undoStack.clear();
    m_redoStack.clear();
    refreshModifiedFlag();
    setCursorOffset(m_cursor, 0); // clamps to the restored size
    updateScrollBars();
    ensureCursorVisible();
    viewport()->update();
}

void HexEditorView::undo()
{
    // Committing first makes Ctrl+Z revert a half-typed overwrite byte too.
    commitPendingOverwrite();
    cancelPendingNibble();
    if (m_undoStack.isEmpty())
    {
        return;
    }
    const Edit edit = m_undoStack.takeLast();
    applyEdit(Edit{edit.offset, edit.inserted, edit.removed}, false);
    m_redoStack.push_back(edit);
    clearSelection();
    setCursorOffset(edit.offset, 0);
    ensureCursorVisible();
    viewport()->update();
}

void HexEditorView::redo()
{
    // Committing a half-typed overwrite clears the redo stack (new branch).
    commitPendingOverwrite();
    cancelPendingNibble();
    if (m_redoStack.isEmpty())
    {
        return;
    }
    const Edit edit = m_redoStack.takeLast();
    applyEdit(edit, false);
    m_undoStack.push_back(edit);
    clearSelection();
    setCursorOffset(edit.offset, 0);
    ensureCursorVisible();
    viewport()->update();
}

bool HexEditorView::findNext(const QByteArray& needle, bool backwards)
{
    if (needle.isEmpty())
    {
        return false;
    }

    const qsizetype maxStart = m_data.size() >= needle.size() ? m_data.size() - needle.size() : -1;
    if (maxStart < 0)
    {
        return false;
    }

    qsizetype found = -1;
    const bool atSelectionStart = hasSelection() && m_cursor == m_selectionBegin;
    if (!backwards)
    {
        const qsizetype start = atSelectionStart ? m_selectionEnd : m_cursor;
        if (start <= maxStart)
        {
            found = m_data.indexOf(needle, start);
        }
        if (found < 0)
        {
            found = m_data.indexOf(needle, 0); // wrap around
        }
    }
    else
    {
        if (atSelectionStart)
        {
            if (m_selectionBegin > 0)
            {
                found = m_data.lastIndexOf(needle, std::min(m_selectionBegin - 1, maxStart));
            }
        }
        else
        {
            found = m_data.lastIndexOf(needle, std::min(m_cursor, maxStart));
        }
        if (found < 0)
        {
            found = m_data.lastIndexOf(needle); // wrap around
        }
    }
    if (found < 0)
    {
        return false;
    }

    prepareForCursorMove();
    m_selectionBegin = found;
    m_selectionEnd = found + needle.size();
    m_selectionAnchor = found;
    setCursorOffset(found, 0);
    ensureCursorVisible();
    viewport()->update();
    return true;
}

void HexEditorView::gotoOffset(qint64 offset)
{
    prepareForCursorMove();
    clearSelection();
    qsizetype target = 0;
    if (offset > 0)
    {
        target = clampOffset(static_cast<qsizetype>(
            std::min<qint64>(offset, static_cast<qint64>(m_data.size()))));
    }
    setCursorOffset(target, 0);
    ensureCursorVisible();
}

void HexEditorView::updateFontMetrics()
{
    const QFontMetricsF metrics(font(), viewport());
    m_rowHeight = static_cast<int>(std::ceil(metrics.height())) + 2;
    // Printable ASCII includes all hex digits and the pending-nibble marker.
    // Allow for ink extending past either side of a centered glyph's advance.
    qreal cellWidth = 1;
    for (char16_t code = u' '; code <= u'~'; ++code)
    {
        const QChar glyph(code);
        const qreal advance = metrics.horizontalAdvance(glyph);
        const QRectF ink = metrics.boundingRect(glyph);
        const qreal overhang = std::max({qreal(0), -ink.left(), ink.right() - advance});
        cellWidth = std::max(cellWidth, advance + 2 * overhang);
    }
    m_hexCharWidth = static_cast<int>(std::ceil(cellWidth));
    m_addressWidth = 9 * m_hexCharWidth + 12; // Eight hex digits and a colon.
    horizontalScrollBar()->setSingleStep(m_hexCharWidth);
}

void HexEditorView::changeEvent(QEvent* event)
{
    QAbstractScrollArea::changeEvent(event);
    // The constructor's setFont() can deliver FontChange before initial layout.
    if (event->type() != QEvent::FontChange || m_rowHeight == 0)
    {
        return;
    }

    const double firstColumn = static_cast<double>(horizontalScrollBar()->value()) / m_hexCharWidth;
    updateFontMetrics();
    updateScrollBars(); // Vertical values are already in rows.
    horizontalScrollBar()->setValue(qRound(firstColumn * m_hexCharWidth));
    viewport()->update();
}

void HexEditorView::updateScrollBars()
{
    const qsizetype rows = (m_data.size() + m_bytesPerRow - 1) / m_bytesPerRow;
    const int pageRows = m_rowHeight > 0 ? std::max(1, viewport()->height() / m_rowHeight) : 1;
    verticalScrollBar()->setRange(0, std::max(0, static_cast<int>(rows) - pageRows));
    verticalScrollBar()->setPageStep(pageRows);
    const int contentWidth = asciiX() + m_bytesPerRow * m_hexCharWidth;
    horizontalScrollBar()->setRange(0, std::max(0, contentWidth - viewport()->width()));
    horizontalScrollBar()->setPageStep(viewport()->width());
}

void HexEditorView::ensureCursorVisible()
{
    if (m_rowHeight <= 0 || m_bytesPerRow <= 0)
    {
        return;
    }
    const int row = static_cast<int>(m_cursor / m_bytesPerRow);
    const int pageRows = std::max(1, viewport()->height() / m_rowHeight);
    QScrollBar* bar = verticalScrollBar();
    if (row < bar->value())
    {
        bar->setValue(row);
    }
    else if (row >= bar->value() + pageRows)
    {
        bar->setValue(row - pageRows + 1);
    }

    QScrollBar* horizontal = horizontalScrollBar();
    const int x = hexColumnX(static_cast<int>(m_cursor % m_bytesPerRow));
    const int right = x + 2 * m_hexCharWidth;
    if (x < horizontal->value())
    {
        horizontal->setValue(x);
    }
    else if (right > horizontal->value() + viewport()->width())
    {
        horizontal->setValue(right - viewport()->width());
    }
}

void HexEditorView::resizeEvent(QResizeEvent* event)
{
    QAbstractScrollArea::resizeEvent(event);
    updateScrollBars();
    viewport()->update();
}

void HexEditorView::focusInEvent(QFocusEvent* event)
{
    QAbstractScrollArea::focusInEvent(event);
    viewport()->update(); // cursor switches to the filled style
}

void HexEditorView::focusOutEvent(QFocusEvent* event)
{
    QAbstractScrollArea::focusOutEvent(event);
    viewport()->update(); // cursor switches to the outline style
}

qsizetype HexEditorView::clampOffset(qsizetype offset) const
{
    return std::clamp(offset, qsizetype(0), m_data.size());
}

bool HexEditorView::hasSelection() const
{
    return m_selectionBegin >= 0 && m_selectionEnd > m_selectionBegin;
}

qint64 HexEditorView::cursorOffset() const
{
    return static_cast<qint64>(m_cursor);
}

qint64 HexEditorView::selectionBegin() const
{
    return hasSelection() ? static_cast<qint64>(m_selectionBegin) : -1;
}

qint64 HexEditorView::selectionEnd() const
{
    return hasSelection() ? static_cast<qint64>(m_selectionEnd) : -1;
}

void HexEditorView::clearSelection()
{
    m_selectionBegin = -1;
    m_selectionEnd = -1;
    m_selectionAnchor = -1;
}

void HexEditorView::setCursorOffset(qsizetype offset, int nibble)
{
    const qsizetype clamped = clampOffset(offset);
    const bool changed = clamped != m_cursor;
    m_cursor = clamped;
    m_nibble = clamped < m_data.size() ? std::clamp(nibble, 0, 1) : 0;
    if (m_nibble == 1 && m_pendingNibble < 0)
    {
        // Entering the low nibble without typing a high nibble first (mouse
        // click on the low half): completing the byte must record an Edit
        // whose "removed" side is the byte currently under the cursor.
        m_overwriteRemoved = clamped < m_data.size() ? QByteArray(1, m_data[clamped])
                                                     : QByteArray{};
    }
    if (changed)
    {
        emit cursorOffsetChanged(static_cast<qint64>(m_cursor));
    }
    viewport()->update();
}

void HexEditorView::refreshModifiedFlag()
{
    const bool modified = m_data != m_original;
    if (modified != m_dirty)
    {
        m_dirty = modified;
        emit modifiedChanged(modified);
    }
}

void HexEditorView::applyEdit(const Edit& edit, bool record)
{
    const qsizetype offset = clampOffset(edit.offset);
    const qsizetype removeCount =
        std::min<qsizetype>(edit.removed.size(), m_data.size() - offset);
    if (record)
    {
        // Store the bytes actually present so undo restores them exactly.
        m_undoStack.push_back(Edit{offset, m_data.mid(offset, removeCount), edit.inserted});
        m_redoStack.clear();
    }
    if (removeCount > 0)
    {
        m_data.remove(offset, removeCount);
    }
    if (!edit.inserted.isEmpty())
    {
        m_data.insert(offset, edit.inserted);
    }

    // A mutation invalidates selection and any pending nibble.
    m_pendingNibble = -1;
    m_nibble = 0;
    m_overwriteRemoved.clear();
    clearSelection();
    setCursorOffset(m_cursor, 0); // clamps if the buffer shrank
    refreshModifiedFlag();
    updateScrollBars();
    viewport()->update();
}

void HexEditorView::commitPendingOverwrite()
{
    if (m_pendingNibble >= 0 || m_nibble != 1)
    {
        return;
    }
    if (m_cursor < 0 || m_cursor >= m_data.size())
    {
        m_nibble = 0;
        m_overwriteRemoved.clear();
        return;
    }
    const QByteArray inserted(1, m_data[m_cursor]);
    if (inserted != m_overwriteRemoved)
    {
        m_undoStack.push_back(Edit{m_cursor, m_overwriteRemoved, inserted});
        m_redoStack.clear();
    }
    m_nibble = 0;
    m_overwriteRemoved.clear();
    refreshModifiedFlag();
    viewport()->update();
}

void HexEditorView::cancelPendingNibble()
{
    if (m_pendingNibble < 0)
    {
        return;
    }
    m_pendingNibble = -1;
    m_nibble = 0;
    viewport()->update();
}

void HexEditorView::prepareForCursorMove()
{
    commitPendingOverwrite();
    cancelPendingNibble();
}

void HexEditorView::updateSelectionFromAnchor()
{
    if (m_selectionAnchor < 0)
    {
        return;
    }
    const qsizetype begin = clampOffset(std::min(m_selectionAnchor, m_cursor));
    const qsizetype end = clampOffset(std::max(m_selectionAnchor, m_cursor) + 1);
    if (begin >= end)
    {
        m_selectionBegin = -1;
        m_selectionEnd = -1;
    }
    else
    {
        m_selectionBegin = begin;
        m_selectionEnd = end;
    }
    viewport()->update();
}

void HexEditorView::deleteRange(qsizetype begin, qsizetype end)
{
    begin = clampOffset(begin);
    end = clampOffset(end);
    if (begin >= end)
    {
        return;
    }
    applyEdit(Edit{begin, m_data.mid(begin, end - begin), {}}, true);
    setCursorOffset(begin, 0);
    ensureCursorVisible();
}

void HexEditorView::typeHexDigit(int value)
{
    if (m_readOnly || value < 0 || value > 15)
    {
        return;
    }

    // Typing with a selection replaces it with the typed byte (one Edit).
    if (hasSelection())
    {
        if (m_pendingNibble < 0)
        {
            m_pendingNibble = value;
            m_nibble = 1;
            setCursorOffset(m_selectionBegin, 1);
            m_nibble = 1; // pending display uses the low-nibble cell
            viewport()->update();
            return;
        }
        const auto byte = static_cast<unsigned char>((m_pendingNibble << 4) | value);
        const Edit edit{m_selectionBegin,
                        m_data.mid(m_selectionBegin, m_selectionEnd - m_selectionBegin),
                        QByteArray(1, static_cast<char>(byte))};
        m_pendingNibble = -1;
        m_nibble = 0;
        applyEdit(edit, true); // clears the selection
        setCursorOffset(edit.offset + edit.inserted.size(), 0);
        ensureCursorVisible();
        return;
    }

    // Insert mode: first nibble is pending (shown, not yet in the buffer),
    // the second commits a byte inserted at the cursor.
    if (m_insertMode)
    {
        if (m_pendingNibble < 0)
        {
            m_pendingNibble = value;
            m_nibble = 1;
            viewport()->update();
            return;
        }
        const auto byte = static_cast<unsigned char>((m_pendingNibble << 4) | value);
        const Edit edit{m_cursor, {}, QByteArray(1, static_cast<char>(byte))};
        m_pendingNibble = -1;
        m_nibble = 0;
        applyEdit(edit, true);
        setCursorOffset(edit.offset + 1, 0);
        ensureCursorVisible();
        return;
    }

    // Overwrite mode: the high nibble is applied immediately (and shown);
    // completing the byte records the single undo Edit for the whole byte.
    if (m_nibble == 0)
    {
        if (m_cursor < m_data.size())
        {
            m_overwriteRemoved = QByteArray(1, m_data[m_cursor]);
            const auto current = static_cast<unsigned char>(m_data[m_cursor]);
            m_data[m_cursor] = static_cast<char>((value << 4) | (current & 0xF));
        }
        else
        {
            // Cursor at EOF: append a placeholder byte for the high nibble.
            m_overwriteRemoved.clear();
            m_data.append(static_cast<char>(value << 4));
        }
        m_nibble = 1;
        refreshModifiedFlag();
        updateScrollBars();
        viewport()->update();
        return;
    }

    if (m_cursor >= m_data.size())
    {
        m_nibble = 0;
        m_overwriteRemoved.clear();
        return;
    }
    const auto completed = static_cast<unsigned char>(
        (static_cast<unsigned char>(m_data[m_cursor]) & 0xF0) | value);
    m_data[m_cursor] = static_cast<char>(completed);
    const QByteArray inserted(1, static_cast<char>(completed));
    if (inserted != m_overwriteRemoved)
    {
        m_undoStack.push_back(Edit{m_cursor, m_overwriteRemoved, inserted});
        m_redoStack.clear();
    }
    m_nibble = 0;
    m_overwriteRemoved.clear();
    refreshModifiedFlag();
    setCursorOffset(m_cursor + 1, 0);
    ensureCursorVisible();
}

void HexEditorView::moveCursorTo(qsizetype offset, bool extendSelection)
{
    prepareForCursorMove();
    if (extendSelection)
    {
        if (m_selectionAnchor < 0)
        {
            m_selectionAnchor = m_cursor;
        }
        setCursorOffset(offset, 0);
        updateSelectionFromAnchor();
    }
    else
    {
        clearSelection();
        setCursorOffset(offset, 0);
    }
    ensureCursorVisible();
    viewport()->update();
}

void HexEditorView::keyPressEvent(QKeyEvent* event)
{
    const int key = event->key();
    const Qt::KeyboardModifiers modifiers = event->modifiers();

    if (modifiers.testFlag(Qt::ControlModifier))
    {
        if (key == Qt::Key_Z)
        {
            if (modifiers.testFlag(Qt::ShiftModifier))
            {
                redo();
            }
            else
            {
                undo();
            }
            event->accept();
            return;
        }
        if (key == Qt::Key_Y)
        {
            redo();
            event->accept();
            return;
        }
        if (key == Qt::Key_S)
        {
            emit saveRequested();
            event->accept();
            return;
        }
        // Other Ctrl+key combinations fall through to navigation keys
        // (Ctrl+Home/End); Ctrl+hex letters must not type below.
    }

    if (key == Qt::Key_Insert)
    {
        prepareForCursorMove();
        m_insertMode = !m_insertMode;
        viewport()->update();
        event->accept();
        return;
    }

    const bool extendSelection = modifiers.testFlag(Qt::ShiftModifier);
    const qsizetype pageBytes = static_cast<qsizetype>(
        (m_rowHeight > 0 ? std::max(1, viewport()->height() / m_rowHeight) : 1) * m_bytesPerRow);

    switch (key)
    {
    case Qt::Key_Left:
        moveCursorTo(m_cursor > 0 ? m_cursor - 1 : 0, extendSelection);
        event->accept();
        return;
    case Qt::Key_Right:
        moveCursorTo(m_cursor < m_data.size() ? m_cursor + 1 : m_data.size(), extendSelection);
        event->accept();
        return;
    case Qt::Key_Up:
        moveCursorTo(m_cursor >= m_bytesPerRow ? m_cursor - m_bytesPerRow : m_cursor,
                     extendSelection);
        event->accept();
        return;
    case Qt::Key_Down: {
        const qsizetype lastRow =
            m_data.isEmpty() ? 0 : (m_data.size() - 1) / static_cast<qsizetype>(m_bytesPerRow);
        const qsizetype target = m_cursor / static_cast<qsizetype>(m_bytesPerRow) < lastRow
                                     ? std::min(m_cursor + m_bytesPerRow, m_data.size())
                                     : m_cursor;
        moveCursorTo(target, extendSelection);
        event->accept();
        return;
    }
    case Qt::Key_Home:
        moveCursorTo(modifiers.testFlag(Qt::ControlModifier)
                         ? 0
                         : (m_cursor / m_bytesPerRow) * m_bytesPerRow,
                     extendSelection);
        event->accept();
        return;
    case Qt::Key_End: {
        qsizetype target = m_data.size();
        if (!modifiers.testFlag(Qt::ControlModifier))
        {
            const qsizetype rowStart = (m_cursor / m_bytesPerRow) * m_bytesPerRow;
            if (rowStart < m_data.size())
            {
                target = std::min(rowStart + m_bytesPerRow - 1, m_data.size() - 1);
            }
        }
        moveCursorTo(target, extendSelection);
        event->accept();
        return;
    }
    case Qt::Key_PageUp:
        moveCursorTo(m_cursor >= pageBytes ? m_cursor - pageBytes : 0, extendSelection);
        event->accept();
        return;
    case Qt::Key_PageDown:
        moveCursorTo(std::min(m_cursor + pageBytes, m_data.size()), extendSelection);
        event->accept();
        return;
    case Qt::Key_Backspace:
        if (!m_readOnly)
        {
            prepareForCursorMove();
            if (hasSelection())
            {
                deleteRange(m_selectionBegin, m_selectionEnd);
            }
            else if (m_cursor > 0)
            {
                deleteRange(m_cursor - 1, m_cursor);
            }
            event->accept();
        }
        return;
    case Qt::Key_Delete:
        if (!m_readOnly)
        {
            prepareForCursorMove();
            if (hasSelection())
            {
                deleteRange(m_selectionBegin, m_selectionEnd);
            }
            else if (m_cursor < m_data.size())
            {
                deleteRange(m_cursor, m_cursor + 1);
            }
            event->accept();
        }
        return;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        event->accept(); // no-op by design
        return;
    case Qt::Key_Escape:
        prepareForCursorMove();
        clearSelection();
        viewport()->update();
        event->accept();
        return;
    default:
        break;
    }

    if (modifiers.testFlag(Qt::ControlModifier) || modifiers.testFlag(Qt::AltModifier))
    {
        QAbstractScrollArea::keyPressEvent(event);
        return;
    }

    int value = -1;
    if (key >= Qt::Key_0 && key <= Qt::Key_9)
    {
        value = key - Qt::Key_0;
    }
    else if (key >= Qt::Key_A && key <= Qt::Key_F)
    {
        value = key - Qt::Key_A + 10;
    }
    if (value >= 0)
    {
        if (!m_readOnly)
        {
            typeHexDigit(value);
            event->accept();
        }
        return;
    }

    QAbstractScrollArea::keyPressEvent(event);
}

void HexEditorView::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
    {
        QAbstractScrollArea::mousePressEvent(event);
        return;
    }
    setFocus(Qt::MouseFocusReason);
    prepareForCursorMove();
    int nibble = 0;
    const qsizetype offset = offsetAtPoint(event->position().toPoint(), &nibble);
    clearSelection();
    m_selectionAnchor = offset;
    setCursorOffset(offset, nibble);
    event->accept();
}

void HexEditorView::mouseMoveEvent(QMouseEvent* event)
{
    if (!(event->buttons() & Qt::LeftButton))
    {
        QAbstractScrollArea::mouseMoveEvent(event);
        return;
    }
    if (m_selectionAnchor < 0)
    {
        m_selectionAnchor = m_cursor;
    }
    int nibble = 0;
    const qsizetype offset = offsetAtPoint(event->position().toPoint(), &nibble);
    setCursorOffset(offset, nibble);
    updateSelectionFromAnchor();
    event->accept();
}

int HexEditorView::hexAreaWidth() const
{
    // 16 bytes * ("XX" + space), plus the extra gap after the 8th byte.
    return m_bytesPerRow * 3 * m_hexCharWidth + m_hexCharWidth;
}

int HexEditorView::hexColumnX(int column) const
{
    int x = m_addressWidth + column * 3 * m_hexCharWidth;
    if (column >= 8)
    {
        x += m_hexCharWidth; // gap between the two 8-byte groups
    }
    return x;
}

int HexEditorView::asciiX() const
{
    return m_addressWidth + hexAreaWidth() + 12;
}

QRect HexEditorView::hexByteRect(qsizetype offset) const
{
    const int row = static_cast<int>(offset / m_bytesPerRow);
    const int column = static_cast<int>(offset % m_bytesPerRow);
    const int y = (row - verticalScrollBar()->value()) * m_rowHeight;
    return QRect(hexColumnX(column), y, 2 * m_hexCharWidth, m_rowHeight);
}

QRect HexEditorView::asciiByteRect(qsizetype offset) const
{
    const int row = static_cast<int>(offset / m_bytesPerRow);
    const int column = static_cast<int>(offset % m_bytesPerRow);
    const int y = (row - verticalScrollBar()->value()) * m_rowHeight;
    return QRect(asciiX() + column * m_hexCharWidth, y, m_hexCharWidth, m_rowHeight);
}

bool HexEditorView::byteDiffersFromOriginal(qsizetype offset) const
{
    return offset >= m_original.size() || m_data[offset] != m_original[offset];
}

qsizetype HexEditorView::offsetAtPoint(const QPoint& pos, int* nibble) const
{
    if (nibble != nullptr)
    {
        *nibble = 0;
    }
    if (m_rowHeight <= 0 || m_bytesPerRow <= 0)
    {
        return clampOffset(m_cursor);
    }

    // Rows that may be clicked: the data rows, plus the EOF row when the
    // cursor sits one past a multiple-of-16 sized buffer.
    qsizetype rowCount = (m_data.size() + m_bytesPerRow - 1) / m_bytesPerRow;
    if (rowCount == 0)
    {
        rowCount = 1;
    }
    if (m_cursor == m_data.size() && !m_data.isEmpty() && m_data.size() % m_bytesPerRow == 0)
    {
        rowCount += 1;
    }
    const qsizetype firstRow = static_cast<qsizetype>(verticalScrollBar()->value());
    qint64 row = static_cast<qint64>(firstRow) + pos.y() / m_rowHeight;
    row = std::clamp<qint64>(row, 0, static_cast<qint64>(rowCount) - 1);

    int column = 0;
    int nib = 0;
    if (m_hexCharWidth > 0)
    {
        const int x = pos.x() + horizontalScrollBar()->value();
        if (x >= asciiX())
        {
            column = (x - asciiX()) / m_hexCharWidth;
        }
        else if (x >= m_addressWidth)
        {
            column = m_bytesPerRow - 1; // clicks in the gap clamp to the last byte
            for (int col = 0; col < m_bytesPerRow; ++col)
            {
                const int cellX = hexColumnX(col);
                if (x >= cellX && x < cellX + 3 * m_hexCharWidth)
                {
                    // Cell spans both nibbles plus the trailing space.
                    column = col;
                    nib = x >= cellX + m_hexCharWidth ? 1 : 0;
                    break;
                }
                if (x < cellX)
                {
                    column = col;
                    break;
                }
            }
        }
        column = std::clamp(column, 0, m_bytesPerRow - 1);
    }

    qsizetype offset = static_cast<qsizetype>(row * m_bytesPerRow + column);
    if (offset > m_data.size())
    {
        offset = m_data.size();
    }
    if (nibble != nullptr)
    {
        *nibble = offset < m_data.size() ? nib : 0;
    }
    return offset;
}

void HexEditorView::paintEvent(QPaintEvent* /*event*/)
{
    QPainter painter(viewport());
    painter.fillRect(viewport()->rect(), palette().base());
    painter.translate(-horizontalScrollBar()->value(), 0);
    painter.setFont(font());
    if (m_rowHeight <= 0 || m_bytesPerRow <= 0)
    {
        return;
    }

    const bool focused = hasFocus() || viewport()->hasFocus();
    const QColor highlight = palette().color(QPalette::Highlight);
    const QColor highlightedText = palette().color(QPalette::HighlightedText);
    const QColor textColor = palette().color(QPalette::Text);
    const QColor placeholderColor = palette().color(QPalette::PlaceholderText);
    const int charWidth = m_hexCharWidth;
    const int firstRow = verticalScrollBar()->value();
    const int visibleRows = viewport()->height() / m_rowHeight + 1;

    const qsizetype dataRows = (m_data.size() + m_bytesPerRow - 1) / m_bytesPerRow;
    const qsizetype cursorRow = m_cursor / static_cast<qsizetype>(m_bytesPerRow);
    const qsizetype paintRows = std::max<qsizetype>(std::max<qsizetype>(1, dataRows), cursorRow + 1);

    for (int visible = 0; visible < visibleRows; ++visible)
    {
        const int row = firstRow + visible;
        if (row < 0 || static_cast<qsizetype>(row) >= paintRows)
        {
            break;
        }
        const qsizetype rowOffset = static_cast<qsizetype>(row) * m_bytesPerRow;
        const int y = visible * m_rowHeight;

        painter.setPen(placeholderColor);
        painter.drawText(4,
                         y,
                         m_addressWidth - 8,
                         m_rowHeight,
                         Qt::AlignLeft | Qt::AlignVCenter,
                         QString::number(static_cast<qint64>(rowOffset), 16)
                             .rightJustified(8, u'0')
                             .toUpper()
                             + QChar(u':'));

        for (int column = 0; column < m_bytesPerRow; ++column)
        {
            const qsizetype pos = rowOffset + column;
            const bool exists = pos < m_data.size();
            const bool showPending = m_pendingNibble >= 0 && pos == m_cursor;
            const bool isCursor = pos == m_cursor;
            if (!exists && !showPending && !isCursor)
            {
                continue;
            }

            const bool selected =
                hasSelection() && pos >= m_selectionBegin && pos < m_selectionEnd;
            unsigned char byte = 0;
            if (exists)
            {
                byte = static_cast<unsigned char>(m_data[pos]);
            }
            const bool tinted =
                showPending || (exists && byteDiffersFromOriginal(pos));

            const QRect hexRect = hexByteRect(pos);
            const QRect asciiRect = asciiByteRect(pos);
            if (selected)
            {
                QRect hexCell = hexRect;
                hexCell.setWidth(3 * charWidth);
                painter.fillRect(hexCell, highlight);
                painter.fillRect(asciiRect, highlight);
            }

            // Hex area.
            QChar hexChars[2] = {QChar(u' '), QChar(u' ')};
            QChar asciiChar = QChar(u' ');
            if (showPending)
            {
                hexChars[0] = QLatin1Char(hexDigits[m_pendingNibble & 0xF]);
                hexChars[1] = QChar(u'_');
                asciiChar = QChar(u'_');
            }
            else if (exists)
            {
                hexChars[0] = QLatin1Char(hexDigits[byte >> 4]);
                hexChars[1] = QLatin1Char(hexDigits[byte & 0xF]);
                asciiChar = (byte >= 32 && byte < 127) ? QChar(static_cast<uchar>(byte))
                                                       : QChar(u'.');
            }
            painter.setPen(selected ? highlightedText : (tinted ? modifiedColor : textColor));
            // Use the same rounded cell boundaries as the cursor and hit testing.
            for (int nibble = 0; nibble < 2; ++nibble)
            {
                const QRect cell(hexRect.x() + nibble * charWidth, y, charWidth, m_rowHeight);
                painter.drawText(cell, Qt::AlignCenter, QString(hexChars[nibble]));
            }

            // ASCII sidebar.
            if (exists || showPending)
            {
                painter.setPen(selected ? highlightedText
                                        : (tinted ? modifiedColor : placeholderColor));
                painter.drawText(asciiRect, Qt::AlignCenter, QString(&asciiChar, 1));
            }

            // Cursor: filled block over the current nibble when focused,
            // otherwise just an outline around it.
            if (isCursor)
            {
                QRect nibbleRect = hexRect;
                nibbleRect.setX(hexRect.x() + (m_nibble == 1 ? charWidth : 0));
                nibbleRect.setWidth(charWidth);

                QChar cursorChar = QChar(u'_'); // EOF / pending low nibble
                if (showPending)
                {
                    cursorChar = m_nibble == 1
                                     ? QChar(u'_')
                                     : QLatin1Char(hexDigits[m_pendingNibble & 0xF]);
                }
                else if (exists)
                {
                    const int digit = m_nibble == 1 ? (byte & 0xF) : (byte >> 4);
                    cursorChar = QLatin1Char(hexDigits[digit & 0xF]);
                }

                if (focused)
                {
                    painter.fillRect(nibbleRect, highlight);
                    painter.setPen(highlightedText);
                    painter.drawText(nibbleRect, Qt::AlignCenter, QString(&cursorChar, 1));
                }
                else
                {
                    painter.setPen(selected ? highlightedText : textColor);
                    painter.drawRect(nibbleRect.adjusted(0, 0, -1, -1));
                }
            }
        }
    }
}

} // namespace fc
