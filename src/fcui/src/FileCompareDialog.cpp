#include "fcui/FileCompareDialog.h"

#include "fccore/CancelToken.h"
#include "fccore/PathUtils.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QList>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QSplitter>
#include <QStackedWidget>
#include <QStringDecoder>
#include <QStringList>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextFormat>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace fc {
namespace {

constexpr qint64 maxFileBytes = 64 * 1024 * 1024;
constexpr int bytesPerRow = 16;
constexpr int maxEditDistance = 2000;
constexpr int maxHighlightedLines = 20000;

constexpr char hexDigits[] = "0123456789ABCDEF";

QString formatSize(qint64 bytes)
{
    constexpr qint64 kilobyte = 1024;
    constexpr qint64 megabyte = kilobyte * 1024;
    constexpr qint64 gigabyte = megabyte * 1024;

    if (bytes >= gigabyte)
    {
        const double value = static_cast<double>(bytes) / static_cast<double>(gigabyte);
        return FileCompareDialog::tr("%1 GB").arg(QString::number(value, 'f', 2));
    }
    if (bytes >= megabyte)
    {
        const double value = static_cast<double>(bytes) / static_cast<double>(megabyte);
        return FileCompareDialog::tr("%1 MB").arg(QString::number(value, 'f', 1));
    }
    if (bytes >= kilobyte)
    {
        const double value = static_cast<double>(bytes) / static_cast<double>(kilobyte);
        return FileCompareDialog::tr("%1 KB").arg(QString::number(value, 'f', 1));
    }
    return FileCompareDialog::tr("%1 B").arg(bytes);
}

void normalizeNewlines(QString& text)
{
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(u'\r', u'\n');
}

// Strict UTF-8 validation without allocating a decoded copy.
bool isValidUtf8(const QByteArray& data)
{
    const auto* bytes = reinterpret_cast<const unsigned char*>(data.constData());
    const qsizetype size = data.size();
    qsizetype index = 0;
    while (index < size)
    {
        const unsigned char lead = bytes[index];
        if (lead < 0x80)
        {
            ++index;
            continue;
        }
        int length = 0;
        unsigned int codePoint = 0;
        if ((lead & 0xE0) == 0xC0)
        {
            length = 2;
            codePoint = lead & 0x1F;
        }
        else if ((lead & 0xF0) == 0xE0)
        {
            length = 3;
            codePoint = lead & 0x0F;
        }
        else if ((lead & 0xF8) == 0xF0)
        {
            length = 4;
            codePoint = lead & 0x07;
        }
        else
        {
            return false;
        }
        if (index + length > size)
        {
            return false;
        }
        for (int offset = 1; offset < length; ++offset)
        {
            const unsigned char continuation = bytes[index + offset];
            if ((continuation & 0xC0) != 0x80)
            {
                return false;
            }
            codePoint = (codePoint << 6) | (continuation & 0x3F);
        }
        // Reject overlong encodings, UTF-16 surrogates and out-of-range values.
        if ((length == 2 && codePoint < 0x80) || (length == 3 && codePoint < 0x800)
            || (length == 4 && codePoint < 0x10000) || codePoint > 0x10FFFF
            || (codePoint >= 0xD800 && codePoint <= 0xDFFF))
        {
            return false;
        }
        index += length;
    }
    return true;
}

// Start offset of every line; a trailing newline produces a final empty line,
// matching QPlainTextEdit's block count.
std::vector<int> lineStarts(const QString& text)
{
    std::vector<int> starts;
    starts.push_back(0);
    for (qsizetype index = 0; index < text.size(); ++index)
    {
        if (text[index] == u'\n')
        {
            starts.push_back(static_cast<int>(index) + 1);
        }
    }
    return starts;
}

QStringView lineAt(const QString& text, const std::vector<int>& starts, int line)
{
    const int begin = starts[static_cast<std::size_t>(line)];
    const int end = line + 1 < static_cast<int>(starts.size())
                        ? starts[static_cast<std::size_t>(line) + 1] - 1
                        : static_cast<int>(text.size());
    return QStringView(text).mid(begin, end - begin);
}

struct DiffHunk
{
    int leftStart = 0;
    int leftCount = 0;
    int rightStart = 0;
    int rightCount = 0;
};

struct TextDiff
{
    std::vector<DiffHunk> hunks;
    int differingLines = 0;
    bool capped = false;
};

// Myers' O(ND) line diff with a bounded edit distance. Beyond the bound the
// middle section is reported as one coarse hunk so huge files stay usable.
TextDiff computeLineDiff(const QString& leftText,
                         const std::vector<int>& leftStarts,
                         const QString& rightText,
                         const std::vector<int>& rightStarts,
                         const CancelToken& token)
{
    TextDiff diff;
    const int leftCount = static_cast<int>(leftStarts.size());
    const int rightCount = static_cast<int>(rightStarts.size());

    int prefix = 0;
    while (prefix < leftCount && prefix < rightCount
           && lineAt(leftText, leftStarts, prefix) == lineAt(rightText, rightStarts, prefix))
    {
        ++prefix;
        if ((prefix & 0xFFF) == 0 && token.isCancelled())
        {
            return diff;
        }
    }
    int suffix = 0;
    while (suffix < leftCount - prefix && suffix < rightCount - prefix
           && lineAt(leftText, leftStarts, leftCount - 1 - suffix)
                  == lineAt(rightText, rightStarts, rightCount - 1 - suffix))
    {
        ++suffix;
        if ((suffix & 0xFFF) == 0 && token.isCancelled())
        {
            return diff;
        }
    }

    const int middleLeft = leftCount - prefix - suffix;
    const int middleRight = rightCount - prefix - suffix;
    if (middleLeft == 0 && middleRight == 0)
    {
        return diff;
    }

    const auto addHunk = [&diff](int aStart, int aCount, int bStart, int bCount) {
        DiffHunk hunk;
        hunk.leftStart = aStart;
        hunk.leftCount = aCount;
        hunk.rightStart = bStart;
        hunk.rightCount = bCount;
        diff.hunks.push_back(hunk);
        diff.differingLines += std::max(aCount, bCount);
    };

    if (middleLeft == 0 || middleRight == 0)
    {
        addHunk(prefix, middleLeft, prefix, middleRight);
        return diff;
    }

    const auto leftLine = [&](int line) { return lineAt(leftText, leftStarts, prefix + line); };
    const auto rightLine = [&](int line) { return lineAt(rightText, rightStarts, prefix + line); };

    constexpr qint64 maxDiffWork = 50LL * 1000 * 1000;
    qint64 work = 0;
    const int limit = std::min(middleLeft + middleRight, maxEditDistance);
    const int offset = limit + 1;
    std::vector<int> furthest(static_cast<std::size_t>(2 * limit) + 3, 0);
    std::vector<std::vector<int>> trace;
    trace.reserve(static_cast<std::size_t>(limit) + 1);
    int foundDistance = -1;

    for (int distance = 0; distance <= limit; ++distance)
    {
        if (token.isCancelled())
        {
            return diff;
        }
        std::vector<int> slice(static_cast<std::size_t>(2 * distance) + 3, 0);
        for (int diagonal = -distance - 1; diagonal <= distance + 1; ++diagonal)
        {
            slice[static_cast<std::size_t>(diagonal + distance + 1)] =
                furthest[static_cast<std::size_t>(offset + diagonal)];
        }
        trace.push_back(std::move(slice));

        for (int diagonal = -distance; diagonal <= distance; diagonal += 2)
        {
            int x = 0;
            if (diagonal == -distance
                || (diagonal != distance
                    && furthest[static_cast<std::size_t>(offset + diagonal - 1)]
                           < furthest[static_cast<std::size_t>(offset + diagonal + 1)]))
            {
                x = furthest[static_cast<std::size_t>(offset + diagonal + 1)];
            }
            else
            {
                x = furthest[static_cast<std::size_t>(offset + diagonal - 1)] + 1;
            }
            int y = x - diagonal;
            int snake = 0;
            while (x < middleLeft && y < middleRight && y >= 0 && leftLine(x) == rightLine(y))
            {
                ++x;
                ++y;
                ++snake;
                ++work;
                if ((snake & 0xFFF) == 0 && token.isCancelled())
                {
                    return diff;
                }
                if (work > maxDiffWork)
                {
                    addHunk(prefix, middleLeft, prefix, middleRight);
                    diff.capped = true;
                    return diff;
                }
            }
            furthest[static_cast<std::size_t>(offset + diagonal)] = x;
            if (x >= middleLeft && y >= middleRight)
            {
                foundDistance = distance;
                break;
            }
        }
        if (foundDistance >= 0)
        {
            break;
        }
    }

    if (foundDistance < 0)
    {
        addHunk(prefix, middleLeft, prefix, middleRight);
        diff.capped = true;
        return diff;
    }

    struct Segment
    {
        bool equal = false;
        int leftStart = 0;
        int leftCount = 0;
        int rightStart = 0;
        int rightCount = 0;
    };

    std::vector<Segment> reversed;
    int x = middleLeft;
    int y = middleRight;
    for (int distance = foundDistance; distance > 0; --distance)
    {
        const std::vector<int>& slice = trace[static_cast<std::size_t>(distance)];
        const auto valueAt = [&slice, distance](int diagonal) {
            return slice[static_cast<std::size_t>(diagonal + distance + 1)];
        };
        const int diagonal = x - y;
        const int previousDiagonal =
            (diagonal == -distance || (diagonal != distance && valueAt(diagonal - 1) < valueAt(diagonal + 1)))
                ? diagonal + 1
                : diagonal - 1;
        const int previousX = valueAt(previousDiagonal);
        const int previousY = previousX - previousDiagonal;
        const int snakeX = previousDiagonal == diagonal + 1 ? previousX : previousX + 1;
        const int snakeY = previousDiagonal == diagonal + 1 ? previousY + 1 : previousY;
        if (x > snakeX)
        {
            reversed.push_back({true, snakeX, x - snakeX, snakeY, y - snakeY});
        }
        reversed.push_back({false,
                            previousX,
                            previousDiagonal == diagonal + 1 ? 0 : 1,
                            previousY,
                            previousDiagonal == diagonal + 1 ? 1 : 0});
        x = previousX;
        y = previousY;
    }
    if (x > 0)
    {
        reversed.push_back({true, 0, x, 0, y});
    }

    const std::vector<Segment> segments(reversed.rbegin(), reversed.rend());
    std::size_t index = 0;
    while (index < segments.size())
    {
        if (segments[index].equal)
        {
            ++index;
            continue;
        }
        const Segment& first = segments[index];
        int leftStart = first.leftStart;
        int leftLength = first.leftCount;
        int rightStart = first.rightStart;
        int rightLength = first.rightCount;
        std::size_t next = index + 1;
        while (next < segments.size() && !segments[next].equal)
        {
            leftLength += segments[next].leftCount;
            rightLength += segments[next].rightCount;
            ++next;
        }
        addHunk(prefix + leftStart, leftLength, prefix + rightStart, rightLength);
        index = next;
    }
    return diff;
}

struct BinaryDiff
{
    qint64 differingBytes = 0;
    std::vector<int> differingRows;
};

BinaryDiff computeBinaryDiff(const QByteArray& left, const QByteArray& right, const CancelToken& token)
{
    BinaryDiff diff;
    const qsizetype common = std::min(left.size(), right.size());
    int lastRow = -1;
    for (qsizetype index = 0; index < common; ++index)
    {
        if (left[index] != right[index])
        {
            ++diff.differingBytes;
            const int row = static_cast<int>(index) / bytesPerRow;
            if (row != lastRow)
            {
                diff.differingRows.push_back(row);
                lastRow = row;
            }
        }
        if ((index & 0xFFFFF) == 0 && index > 0 && token.isCancelled())
        {
            return diff;
        }
    }

    const qsizetype longest = std::max(left.size(), right.size());
    if (longest > common)
    {
        diff.differingBytes += static_cast<qint64>(longest - common);
        const int startRow = static_cast<int>(common) / bytesPerRow;
        const int endRow = static_cast<int>(longest - 1) / bytesPerRow;
        for (int row = startRow; row <= endRow; ++row)
        {
            if (row != lastRow)
            {
                diff.differingRows.push_back(row);
                lastRow = row;
            }
        }
    }
    return diff;
}

struct LoadedFile
{
    QByteArray bytes;
    qint64 size = 0;
    bool truncated = false;
};

struct LoadOutcome
{
    bool cancelled = false;
    std::expected<LoadedFile, QString> left;
    std::expected<LoadedFile, QString> right;
    bool bothText = false;
    QString leftText;
    QString rightText;
    std::vector<DiffHunk> hunks;
    int differingLines = 0;
    bool textCapped = false;
    qint64 differingBytes = 0;
    std::vector<int> differingRows;
    // Image mode: each image is set only when its bytes decode as an
    // image; diffImage marks differing pixels (native size) in red on
    // the right image and is set only when pixelDiffAvailable is true.
    bool bothImages = false;
    bool pixelDiffAvailable = false;
    QImage leftImage;
    QImage rightImage;
    QImage diffImage;
    qint64 differingPixels = 0;
};

struct TextOutcome
{
    bool cancelled = false;
    QString leftText;
    QString rightText;
    std::vector<DiffHunk> hunks;
    int differingLines = 0;
    bool capped = false;
};

std::expected<LoadedFile, QString> loadFile(const QString& path, const CancelToken& token)
{
    QFile file(toWin32Path(path));
    if (!file.open(QIODevice::ReadOnly))
    {
        return std::unexpected(FileCompareDialog::tr("Cannot open %1: %2")
                                   .arg(QDir::toNativeSeparators(path), file.errorString()));
    }

    LoadedFile loaded;
    loaded.size = file.size();
    QByteArray bytes;
    bytes.reserve(static_cast<qsizetype>(std::min<qint64>(loaded.size > 0 ? loaded.size : maxFileBytes, maxFileBytes)));
    while (bytes.size() < maxFileBytes)
    {
        if (token.isCancelled())
        {
            break;
        }
        const qint64 want = std::min<qint64>(1024 * 1024, maxFileBytes - bytes.size());
        const QByteArray chunk = file.read(want);
        if (chunk.isEmpty())
        {
            break;
        }
        bytes.append(chunk);
    }
    if (file.error() != QFileDevice::NoError)
    {
        return std::unexpected(FileCompareDialog::tr("Cannot read %1: %2")
                                   .arg(QDir::toNativeSeparators(path), file.errorString()));
    }
    loaded.truncated = loaded.size > maxFileBytes || (bytes.size() == maxFileBytes && !file.atEnd());
    loaded.bytes = std::move(bytes);
    return loaded;
}

struct DecodedText
{
    QString text;
    bool isText = false;
};

DecodedText decodeText(const QByteArray& data)
{
    DecodedText decoded;
    if (data.contains('\0') || !isValidUtf8(data))
    {
        return decoded;
    }
    decoded.text = QString::fromUtf8(data);
    if (!decoded.text.isEmpty() && decoded.text.front() == QChar::ByteOrderMark)
    {
        decoded.text.remove(0, 1);
    }
    normalizeNewlines(decoded.text);
    decoded.isText = true;
    return decoded;
}

QString decodeForDisplay(const QByteArray& data)
{
    QStringDecoder decoder(QStringConverter::Utf8);
    QString text = decoder.decode(data);
    if (!text.isEmpty() && text.front() == QChar::ByteOrderMark)
    {
        text.remove(0, 1);
    }
    normalizeNewlines(text);
    return text;
}

LoadOutcome runCompare(const QString& leftPath, const QString& rightPath, const CancelToken& token)
{
    LoadOutcome outcome;
    outcome.left = loadFile(leftPath, token);
    if (token.isCancelled())
    {
        outcome.cancelled = true;
        return outcome;
    }
    outcome.right = loadFile(rightPath, token);
    if (token.isCancelled())
    {
        outcome.cancelled = true;
        return outcome;
    }
    if (!outcome.left || !outcome.right)
    {
        return outcome;
    }

    BinaryDiff binary = computeBinaryDiff(outcome.left->bytes, outcome.right->bytes, token);
    outcome.differingBytes = binary.differingBytes;
    outcome.differingRows = std::move(binary.differingRows);
    if (token.isCancelled())
    {
        outcome.cancelled = true;
        return outcome;
    }

    const DecodedText left = decodeText(outcome.left->bytes);
    const DecodedText right = decodeText(outcome.right->bytes);
    outcome.bothText = left.isText && right.isText;
    if (outcome.bothText)
    {
        outcome.leftText = left.text;
        outcome.rightText = right.text;
        const std::vector<int> leftStarts = lineStarts(outcome.leftText);
        const std::vector<int> rightStarts = lineStarts(outcome.rightText);
        const TextDiff diff =
            computeLineDiff(outcome.leftText, leftStarts, outcome.rightText, rightStarts, token);
        outcome.hunks = diff.hunks;
        outcome.differingLines = diff.differingLines;
        outcome.textCapped = diff.capped;
    }

    // Image detection/decoding runs here so the UI thread only renders.
    const auto decodeImage = [](const QByteArray& bytes) {
        QImage image;
        image.loadFromData(bytes);
        return image;
    };
    outcome.leftImage = decodeImage(outcome.left->bytes);
    if (!token.isCancelled())
    {
        outcome.rightImage = decodeImage(outcome.right->bytes);
    }
    outcome.bothImages = !outcome.leftImage.isNull() && !outcome.rightImage.isNull();
    if (outcome.bothImages && outcome.leftImage.size() == outcome.rightImage.size()
        && !token.isCancelled())
    {
        constexpr qint64 maxDiffPixels = 100LL * 1000 * 1000;
        const qint64 pixelCount =
            static_cast<qint64>(outcome.leftImage.width()) * outcome.leftImage.height();
        if (pixelCount <= maxDiffPixels)
        {
            const QImage leftArgb = outcome.leftImage.convertToFormat(QImage::Format_ARGB32);
            QImage overlay = outcome.rightImage.convertToFormat(QImage::Format_ARGB32);
            qint64 differing = 0;
            bool cancelled = false;
            for (int y = 0; y < leftArgb.height(); ++y)
            {
                if ((y & 0xFF) == 0 && token.isCancelled())
                {
                    cancelled = true;
                    break;
                }
                const QRgb* leftRow = reinterpret_cast<const QRgb*>(leftArgb.constScanLine(y));
                QRgb* overlayRow = reinterpret_cast<QRgb*>(overlay.scanLine(y));
                for (int x = 0; x < leftArgb.width(); ++x)
                {
                    if (leftRow[x] != overlayRow[x])
                    {
                        ++differing;
                        overlayRow[x] = qRgba(255, 0, 0, 255);
                    }
                }
            }
            if (!cancelled)
            {
                outcome.diffImage = std::move(overlay);
                outcome.differingPixels = differing;
                outcome.pixelDiffAvailable = true;
            }
        }
    }
    outcome.cancelled = token.isCancelled();
    return outcome;
}

TextOutcome runForcedTextDiff(const QByteArray& left, const QByteArray& right, const CancelToken& token)
{
    TextOutcome outcome;
    outcome.leftText = decodeForDisplay(left);
    outcome.rightText = decodeForDisplay(right);
    if (token.isCancelled())
    {
        outcome.cancelled = true;
        return outcome;
    }
    const std::vector<int> leftStarts = lineStarts(outcome.leftText);
    const std::vector<int> rightStarts = lineStarts(outcome.rightText);
    const TextDiff diff = computeLineDiff(outcome.leftText, leftStarts, outcome.rightText, rightStarts, token);
    outcome.hunks = diff.hunks;
    outcome.differingLines = diff.differingLines;
    outcome.capped = diff.capped;
    outcome.cancelled = token.isCancelled();
    return outcome;
}

// QLabel that middle-elides its text so very long paths never widen the dialog.
class ElidedLabel final : public QLabel
{
public:
    explicit ElidedLabel(QWidget* parent = nullptr)
        : QLabel(parent)
    {
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    }

    void setFullText(const QString& text)
    {
        m_fullText = text;
        setToolTip(text);
        updateElided();
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QLabel::resizeEvent(event);
        updateElided();
    }

private:
    void updateElided()
    {
        setText(fontMetrics().elidedText(m_fullText, Qt::ElideMiddle, width()));
    }

    QString m_fullText;
};

class DiffTextEdit;

// Gutter next to a DiffTextEdit, following the Qt "Code Editor" pattern.
class LineNumberArea final : public QWidget
{
public:
    LineNumberArea(QWidget* parent, DiffTextEdit* editor)
        : QWidget(parent)
        , m_editor(editor)
    {
    }

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    DiffTextEdit* m_editor = nullptr; // NOLINT: Qt-parented widget
};

// Read-only text pane with a line-number gutter and diff line highlighting.
class DiffTextEdit final : public QPlainTextEdit
{
public:
    explicit DiffTextEdit(QWidget* parent = nullptr)
        : QPlainTextEdit(parent)
        , m_lineNumberArea(new LineNumberArea(this, this)) // NOLINT: Qt-parented widget
    {
        QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        font.setPointSize(10);
        setFont(font);
        setReadOnly(true);
        setLineWrapMode(QPlainTextEdit::NoWrap);
        setUndoRedoEnabled(false);
        setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);

        QObject::connect(this, &QPlainTextEdit::blockCountChanged, this,
                         [this](int) { updateLineNumberAreaWidth(); });
        QObject::connect(this, &QPlainTextEdit::updateRequest, this, [this](const QRect& rect, int dy) {
            updateLineNumberArea(rect, dy);
        });
        updateLineNumberAreaWidth();
    }

    [[nodiscard]] int lineNumberAreaWidth() const
    {
        int digits = 1;
        int maximum = std::max(1, blockCount());
        while (maximum >= 10)
        {
            maximum /= 10;
            ++digits;
        }
        return 8 + fontMetrics().horizontalAdvance(u'9') * digits;
    }

    void lineNumberAreaPaintEvent(QPaintEvent* event)
    {
        QPainter painter(m_lineNumberArea);
        painter.fillRect(event->rect(), palette().color(QPalette::AlternateBase));
        QTextBlock block = firstVisibleBlock();
        int blockNumber = block.blockNumber();
        int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
        int bottom = top + qRound(blockBoundingRect(block).height());
        while (block.isValid() && top <= event->rect().bottom())
        {
            if (block.isVisible() && bottom >= event->rect().top())
            {
                painter.setPen(palette().color(QPalette::PlaceholderText));
                painter.drawText(0, top, m_lineNumberArea->width() - 4, fontMetrics().height(),
                                 Qt::AlignRight, QString::number(blockNumber + 1));
            }
            block = block.next();
            top = bottom;
            bottom = top + qRound(blockBoundingRect(block).height());
            ++blockNumber;
        }
    }

    // Returns true when the line count exceeded the highlight budget.
    bool setDiffHighlights(const std::vector<std::pair<int, int>>& ranges, const QColor& color)
    {
        QList<QTextEdit::ExtraSelection> selections;
        int remaining = maxHighlightedLines;
        bool truncated = false;
        for (const auto& [start, count] : ranges)
        {
            for (int line = start; line < start + count; ++line)
            {
                if (remaining <= 0)
                {
                    truncated = true;
                    break;
                }
                const QTextBlock block = document()->findBlockByNumber(line);
                if (!block.isValid())
                {
                    continue;
                }
                QTextEdit::ExtraSelection selection;
                selection.format.setBackground(color);
                selection.format.setProperty(QTextFormat::FullWidthSelection, true);
                selection.cursor = QTextCursor(block);
                selections.append(selection);
                --remaining;
            }
            if (truncated)
            {
                break;
            }
        }
        setExtraSelections(selections);
        return truncated;
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QPlainTextEdit::resizeEvent(event);
        const QRect rect = contentsRect();
        m_lineNumberArea->setGeometry(
            QRect(rect.left(), rect.top(), lineNumberAreaWidth(), rect.height()));
    }

private:
    void updateLineNumberAreaWidth()
    {
        setViewportMargins(lineNumberAreaWidth(), 0, 0, 0);
    }

    void updateLineNumberArea(const QRect& rect, int dy)
    {
        if (dy != 0)
        {
            m_lineNumberArea->scroll(0, dy);
        }
        else
        {
            m_lineNumberArea->update(0, rect.y(), m_lineNumberArea->width(), rect.height());
        }
        if (rect.contains(viewport()->rect()))
        {
            updateLineNumberAreaWidth();
        }
    }

    LineNumberArea* m_lineNumberArea = nullptr; // NOLINT: Qt-parented widget
};

QSize LineNumberArea::sizeHint() const
{
    return QSize(m_editor->lineNumberAreaWidth(), 0);
}

void LineNumberArea::paintEvent(QPaintEvent* event)
{
    m_editor->lineNumberAreaPaintEvent(event);
}

// Hex diff of two byte arrays: 16 bytes per row, left and right side by side,
// sharing one scrollbar. Only the visible rows are painted.
class BinaryDiffView final : public QAbstractScrollArea
{
public:
    explicit BinaryDiffView(QWidget* parent = nullptr)
        : QAbstractScrollArea(parent)
    {
        QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        font.setPointSize(10);
        setFont(font);
        viewport()->setFont(font);
        const QFontMetrics metrics(font);
        m_rowHeight = metrics.height() + 2;
        m_charWidth = metrics.horizontalAdvance(u'0');
        m_offsetWidth = metrics.horizontalAdvance(QStringLiteral("00000000")) + 12;
        m_hexWidth = bytesPerRow * 3 * m_charWidth;
        m_asciiWidth = bytesPerRow * m_charWidth;
        m_sideWidth = m_hexWidth + 10 + m_asciiWidth;
        m_gap = 24;

        verticalScrollBar()->setSingleStep(1);
        QObject::connect(verticalScrollBar(), &QScrollBar::valueChanged, viewport(),
                         qOverload<>(&QWidget::update));
        QObject::connect(horizontalScrollBar(), &QScrollBar::valueChanged, viewport(),
                         qOverload<>(&QWidget::update));
    }

    void setData(QByteArray left, QByteArray right, std::vector<int> differingRows)
    {
        m_left = std::move(left);
        m_right = std::move(right);
        m_differingRows = std::move(differingRows);
        verticalScrollBar()->setValue(0);
        horizontalScrollBar()->setValue(0);
        updateScrollBars();
        viewport()->update();
    }

    [[nodiscard]] bool hasDifferences() const
    {
        return !m_differingRows.empty();
    }

    [[nodiscard]] int currentRow() const
    {
        return verticalScrollBar()->value();
    }

    void goToRow(int row)
    {
        const int pageRows = std::max(1, viewport()->height() / m_rowHeight);
        verticalScrollBar()->setValue(
            std::clamp(row - pageRows / 3, 0, verticalScrollBar()->maximum()));
    }

    [[nodiscard]] int nextDifferenceRow(int afterRow) const
    {
        const auto it = std::upper_bound(m_differingRows.begin(), m_differingRows.end(), afterRow);
        return it == m_differingRows.end() ? -1 : *it;
    }

    [[nodiscard]] int previousDifferenceRow(int beforeRow) const
    {
        const auto it = std::lower_bound(m_differingRows.begin(), m_differingRows.end(), beforeRow);
        if (it == m_differingRows.begin())
        {
            return -1;
        }
        return *(it - 1);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(viewport());
        painter.fillRect(viewport()->rect(), palette().base());
        painter.setFont(font());

        if (m_left.isEmpty() && m_right.isEmpty())
        {
            return;
        }

        const int firstRow = verticalScrollBar()->value();
        const int visibleRows = viewport()->height() / m_rowHeight + 1;
        painter.translate(-horizontalScrollBar()->value(), 0);

        const QColor differenceColor(220, 60, 60, 70);
        const qsizetype rowCount =
            (std::max(m_left.size(), m_right.size()) + bytesPerRow - 1) / bytesPerRow;
        for (int visible = 0; visible < visibleRows; ++visible)
        {
            const int row = firstRow + visible;
            if (row >= static_cast<int>(rowCount))
            {
                break;
            }
            const int y = visible * m_rowHeight;
            const int offset = row * bytesPerRow;

            painter.setPen(palette().color(QPalette::PlaceholderText));
            painter.drawText(4, y, m_offsetWidth - 8, m_rowHeight, Qt::AlignLeft | Qt::AlignVCenter,
                             QString::number(offset, 16).rightJustified(8, u'0').toUpper());

            drawSide(painter, m_left, m_right, m_offsetWidth, row, y, differenceColor);
            drawSide(painter, m_right, m_left, m_offsetWidth + m_sideWidth + m_gap, row, y,
                     differenceColor);
        }
    }

    void resizeEvent(QResizeEvent* event) override
    {
        QAbstractScrollArea::resizeEvent(event);
        updateScrollBars();
    }

private:
    void drawSide(QPainter& painter,
                  const QByteArray& bytes,
                  const QByteArray& otherBytes,
                  int x,
                  int row,
                  int y,
                  const QColor& differenceColor)
    {
        const qsizetype start = static_cast<qsizetype>(row) * bytesPerRow;
        char hex[bytesPerRow * 3]{};
        char ascii[bytesPerRow]{};
        std::array<bool, bytesPerRow> differs{};
        for (int byteIndex = 0; byteIndex < bytesPerRow; ++byteIndex)
        {
            const qsizetype position = start + byteIndex;
            if (position < bytes.size())
            {
                const auto byte = static_cast<unsigned char>(bytes[position]);
                hex[byteIndex * 3] = hexDigits[byte >> 4];
                hex[byteIndex * 3 + 1] = hexDigits[byte & 0xF];
                hex[byteIndex * 3 + 2] = ' ';
                ascii[byteIndex] = byte >= 32 && byte < 127 ? static_cast<char>(byte) : '.';
                differs[static_cast<std::size_t>(byteIndex)] =
                    position >= otherBytes.size() || bytes[position] != otherBytes[position];
            }
            else
            {
                hex[byteIndex * 3] = ' ';
                hex[byteIndex * 3 + 1] = ' ';
                hex[byteIndex * 3 + 2] = ' ';
                ascii[byteIndex] = ' ';
            }
        }

        for (int byteIndex = 0; byteIndex < bytesPerRow; ++byteIndex)
        {
            if (!differs[static_cast<std::size_t>(byteIndex)])
            {
                continue;
            }
            painter.fillRect(x + byteIndex * 3 * m_charWidth, y, 3 * m_charWidth, m_rowHeight,
                             differenceColor);
            painter.fillRect(x + m_hexWidth + 10 + byteIndex * m_charWidth, y, m_charWidth,
                             m_rowHeight, differenceColor);
        }

        painter.setPen(palette().color(QPalette::Text));
        painter.drawText(x, y, m_hexWidth, m_rowHeight, Qt::AlignLeft | Qt::AlignVCenter,
                         QLatin1StringView(hex, bytesPerRow * 3));
        painter.setPen(palette().color(QPalette::PlaceholderText));
        painter.drawText(x + m_hexWidth + 10, y, m_asciiWidth, m_rowHeight,
                         Qt::AlignLeft | Qt::AlignVCenter, QLatin1StringView(ascii, bytesPerRow));
    }

    void updateScrollBars()
    {
        const qsizetype bytes = std::max(m_left.size(), m_right.size());
        const qint64 rows = (static_cast<qint64>(bytes) + bytesPerRow - 1) / bytesPerRow;
        const int pageRows = std::max(1, viewport()->height() / m_rowHeight);
        verticalScrollBar()->setRange(0, static_cast<int>(std::max<qint64>(0, rows - pageRows)));
        verticalScrollBar()->setPageStep(pageRows);
        const int contentWidth = m_offsetWidth + m_sideWidth * 2 + m_gap;
        horizontalScrollBar()->setRange(0, std::max(0, contentWidth - viewport()->width()));
        horizontalScrollBar()->setPageStep(viewport()->width());
        horizontalScrollBar()->setSingleStep(m_charWidth * 2);
    }

    QByteArray m_left;
    QByteArray m_right;
    std::vector<int> m_differingRows;
    int m_rowHeight = 0;
    int m_charWidth = 0;
    int m_offsetWidth = 0;
    int m_hexWidth = 0;
    int m_asciiWidth = 0;
    int m_sideWidth = 0;
    int m_gap = 0;
};

// Scroll area for one image pane; reports resizes so fitted images can
// be re-scaled to the new viewport size.
class ImageScrollArea final : public QScrollArea
{
public:
    explicit ImageScrollArea(QWidget* parent = nullptr)
        : QScrollArea(parent)
    {
        setWidgetResizable(false);
    }

    void setResizeCallback(std::function<void()> callback)
    {
        m_resizeCallback = std::move(callback);
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QScrollArea::resizeEvent(event);
        if (m_resizeCallback)
        {
            m_resizeCallback();
        }
    }

private:
    std::function<void()> m_resizeCallback;
};

} // namespace

struct FileCompareDialog::Impl
{
    enum class Mode
    {
        Automatic,
        Text,
        Binary,
        Images,
    };

    Impl(FileCompareDialog* dialog, const QString& left, const QString& right)
        : q(dialog)
        , m_leftPath(left)
        , m_rightPath(right)
    {
        buildUi();
        startLoad();
    }

    void buildUi()
    {
        q->setWindowTitle(FileCompareDialog::tr("Compare files"));
        q->setWindowFlag(Qt::WindowContextHelpButtonHint, false);
        q->resize(1200, 800);

        m_leftLabel = new ElidedLabel(q);   // NOLINT: Qt-parented widget
        m_rightLabel = new ElidedLabel(q);  // NOLINT: Qt-parented widget
        m_summaryLabel = new QLabel(q);     // NOLINT: Qt-parented widget
        m_summaryLabel->setTextFormat(Qt::PlainText);
        m_summaryLabel->setWordWrap(true);
        m_summaryLabel->setText(FileCompareDialog::tr("Loading..."));

        m_modeCombo = new QComboBox(q); // NOLINT: Qt-parented widget
        m_modeCombo->addItem(FileCompareDialog::tr("Automatic"), static_cast<int>(Mode::Automatic));
        m_modeCombo->addItem(FileCompareDialog::tr("Text"), static_cast<int>(Mode::Text));
        m_modeCombo->addItem(FileCompareDialog::tr("Binary"), static_cast<int>(Mode::Binary));
        m_modeCombo->addItem(FileCompareDialog::tr("Images"), static_cast<int>(Mode::Images));
        m_modeCombo->setEnabled(false);
        auto* modeLabel = new QLabel(FileCompareDialog::tr("&Mode:"), q); // NOLINT: Qt-parented widget
        modeLabel->setBuddy(m_modeCombo);

        m_previousButton = new QPushButton(FileCompareDialog::tr("&Previous difference"), q); // NOLINT
        m_nextButton = new QPushButton(FileCompareDialog::tr("&Next difference"), q);         // NOLINT
        m_previousButton->setEnabled(false);
        m_nextButton->setEnabled(false);

        m_leftEdit = new DiffTextEdit(q);   // NOLINT: Qt-parented widget
        m_rightEdit = new DiffTextEdit(q);  // NOLINT: Qt-parented widget

        m_textSplitter = new QSplitter(Qt::Horizontal, q); // NOLINT: Qt-parented widget
        m_textSplitter->addWidget(m_leftEdit);
        m_textSplitter->addWidget(m_rightEdit);
        m_textSplitter->setChildrenCollapsible(false);
        m_textSplitter->setStretchFactor(0, 1);
        m_textSplitter->setStretchFactor(1, 1);

        m_binaryView = new BinaryDiffView(q); // NOLINT: Qt-parented widget

        m_imageLeftLabel = new QLabel(q);  // NOLINT: Qt-parented widget
        m_imageRightLabel = new QLabel(q); // NOLINT: Qt-parented widget
        m_imageLeftLabel->setAlignment(Qt::AlignCenter);
        m_imageRightLabel->setAlignment(Qt::AlignCenter);
        m_imageLeftScroll = new ImageScrollArea(q);  // NOLINT: Qt-parented widget
        m_imageRightScroll = new ImageScrollArea(q); // NOLINT: Qt-parented widget
        m_imageLeftScroll->setWidget(m_imageLeftLabel);
        m_imageRightScroll->setWidget(m_imageRightLabel);
        m_imageLeftInfoLabel = new QLabel(q);  // NOLINT: Qt-parented widget
        m_imageRightInfoLabel = new QLabel(q); // NOLINT: Qt-parented widget
        m_imageLeftInfoLabel->setAlignment(Qt::AlignCenter);
        m_imageRightInfoLabel->setAlignment(Qt::AlignCenter);
        m_imageNoteLabel = new QLabel(q); // NOLINT: Qt-parented widget
        m_imageNoteLabel->setWordWrap(true);
        m_imageNoteLabel->setTextFormat(Qt::PlainText);

        const auto makeImagePane = [this](ImageScrollArea* scroll, QLabel* info) {
            auto* pane = new QWidget(q); // NOLINT: Qt-parented widget
            auto* paneLayout = new QVBoxLayout(pane);
            paneLayout->setContentsMargins(0, 0, 0, 0);
            paneLayout->addWidget(scroll, 1);
            paneLayout->addWidget(info);
            return pane;
        };
        QWidget* imageLeftPane = makeImagePane(m_imageLeftScroll, m_imageLeftInfoLabel);
        QWidget* imageRightPane = makeImagePane(m_imageRightScroll, m_imageRightInfoLabel);

        m_imagePane = new QWidget(q); // NOLINT: Qt-parented widget
        auto* imagePaneLayout = new QVBoxLayout(m_imagePane);
        imagePaneLayout->setContentsMargins(0, 0, 0, 0);
        auto* imageColumns = new QHBoxLayout;
        imageColumns->addWidget(imageLeftPane, 1);
        imageColumns->addWidget(imageRightPane, 1);
        imagePaneLayout->addLayout(imageColumns, 1);
        imagePaneLayout->addWidget(m_imageNoteLabel);

        m_imageControls = new QWidget(q); // NOLINT: Qt-parented widget
        auto* zoomLabel = new QLabel(FileCompareDialog::tr("&Zoom:"), q); // NOLINT: Qt-parented widget
        m_zoomSlider = new QSlider(Qt::Horizontal, q);                    // NOLINT: Qt-parented widget
        m_zoomSlider->setRange(50, 400);
        m_zoomSlider->setSingleStep(5);
        m_zoomSlider->setPageStep(25);
        m_zoomSlider->setValue(100);
        m_zoomSlider->setToolTip(FileCompareDialog::tr("Zoom both images together"));
        zoomLabel->setBuddy(m_zoomSlider);
        m_zoomValueLabel = new QLabel(q); // NOLINT: Qt-parented widget
        m_zoomValueLabel->setMinimumWidth(48);
        m_fitButton = new QPushButton(FileCompareDialog::tr("&Fit"), q); // NOLINT: Qt-parented widget
        m_fitButton->setToolTip(FileCompareDialog::tr("Fit both images to the window"));
        m_highlightCheck = new QCheckBox(FileCompareDialog::tr("&Highlight differences"), q); // NOLINT
        m_highlightCheck->setToolTip(
            FileCompareDialog::tr("Mark differing pixels in red on the right image "
                                  "(available at 100% zoom only)"));

        auto* imageControlsRow = new QHBoxLayout(m_imageControls);
        imageControlsRow->setContentsMargins(0, 0, 0, 0);
        imageControlsRow->addWidget(zoomLabel);
        imageControlsRow->addWidget(m_zoomSlider, 1);
        imageControlsRow->addWidget(m_zoomValueLabel);
        imageControlsRow->addWidget(m_fitButton);
        imageControlsRow->addSpacing(12);
        imageControlsRow->addWidget(m_highlightCheck);
        m_imageControls->setVisible(false);

        m_stack = new QStackedWidget(q); // NOLINT: Qt-parented widget
        m_stack->addWidget(m_textSplitter);
        m_stack->addWidget(m_binaryView);
        m_stack->addWidget(m_imagePane);

        auto* closeButton = new QPushButton(FileCompareDialog::tr("Close"), q); // NOLINT: Qt-parented widget
        closeButton->setDefault(true);

        auto* labelsRow = new QHBoxLayout;
        labelsRow->addWidget(m_leftLabel, 1);
        labelsRow->addWidget(m_rightLabel, 1);

        auto* controlsRow = new QHBoxLayout;
        controlsRow->addWidget(modeLabel);
        controlsRow->addWidget(m_modeCombo);
        controlsRow->addSpacing(12);
        controlsRow->addWidget(m_previousButton);
        controlsRow->addWidget(m_nextButton);
        controlsRow->addStretch(1);

        auto* bottomRow = new QHBoxLayout;
        bottomRow->addStretch(1);
        bottomRow->addWidget(closeButton);

        auto* mainLayout = new QVBoxLayout(q);
        mainLayout->addLayout(labelsRow);
        mainLayout->addWidget(m_summaryLabel);
        mainLayout->addLayout(controlsRow);
        mainLayout->addWidget(m_imageControls);
        mainLayout->addWidget(m_stack, 1);
        mainLayout->addLayout(bottomRow);

        QObject::connect(m_modeCombo, &QComboBox::currentIndexChanged, q, [this](int index) {
            m_mode = static_cast<Mode>(m_modeCombo->itemData(index).toInt());
            applyMode();
        });
        QObject::connect(m_previousButton, &QPushButton::clicked, q, [this] { navigate(-1); });
        QObject::connect(m_nextButton, &QPushButton::clicked, q, [this] { navigate(1); });
        QObject::connect(m_zoomSlider, &QSlider::valueChanged, q, [this](int value) {
            if (m_updatingImages)
            {
                return;
            }
            m_fitImages = false;
            m_zoomPercent = value;
            updateImageViews();
        });
        // Pressing the slider leaves Fit mode even when it already sits
        // at 100 (no valueChanged would fire in that case).
        QObject::connect(m_zoomSlider, &QSlider::sliderPressed, q, [this] {
            if (m_updatingImages)
            {
                return;
            }
            m_fitImages = false;
            m_zoomPercent = m_zoomSlider->value();
            updateImageViews();
        });
        QObject::connect(m_fitButton, &QPushButton::clicked, q, [this] {
            m_fitImages = true;
            m_zoomPercent = 100;
            const QSignalBlocker blocker(m_zoomSlider);
            m_zoomSlider->setValue(100);
            updateImageViews();
        });
        QObject::connect(m_highlightCheck, &QCheckBox::toggled, q,
                         [this](bool) { updateImageViews(); });
        const auto onImagePaneResized = [this] {
            if (!m_updatingImages && m_fitImages && m_hasData
                && effectiveMode() == Mode::Images)
            {
                updateImageViews();
            }
        };
        m_imageLeftScroll->setResizeCallback(onImagePaneResized);
        m_imageRightScroll->setResizeCallback(onImagePaneResized);
        QObject::connect(closeButton, &QPushButton::clicked, q, [this] { q->reject(); });

        QObject::connect(m_leftEdit->verticalScrollBar(), &QScrollBar::valueChanged, q, [this](int value) {
            if (m_syncingScroll || !m_textPanesFilled)
            {
                return;
            }
            m_syncingScroll = true;
            m_rightEdit->verticalScrollBar()->setValue(mapLeftToRight(value));
            m_syncingScroll = false;
        });
        QObject::connect(m_rightEdit->verticalScrollBar(), &QScrollBar::valueChanged, q, [this](int value) {
            if (m_syncingScroll || !m_textPanesFilled)
            {
                return;
            }
            m_syncingScroll = true;
            m_leftEdit->verticalScrollBar()->setValue(mapRightToLeft(value));
            m_syncingScroll = false;
        });
    }

    void startLoad()
    {
        ++m_loadGeneration;
        const quint64 generation = m_loadGeneration;
        m_loadCancel = std::make_shared<CancelSource>();
        const CancelToken token = m_loadCancel->token();

        auto* watcher = new QFutureWatcher<LoadOutcome>(q); // NOLINT: Qt-parented object
        QObject::connect(watcher, &QFutureWatcher<LoadOutcome>::finished, q, [this, watcher, generation] {
            LoadOutcome outcome = watcher->result();
            watcher->deleteLater();
            handleLoadFinished(std::move(outcome), generation);
        });
        watcher->setFuture(QtConcurrent::run([left = m_leftPath, right = m_rightPath, token] {
            return runCompare(left, right, token);
        }));
    }

    void handleLoadFinished(LoadOutcome outcome, quint64 generation)
    {
        if (generation != m_loadGeneration)
        {
            return;
        }
        m_loadCancel.reset();
        if (outcome.cancelled)
        {
            return;
        }

        if (outcome.left)
        {
            m_leftSize = outcome.left->size;
            m_leftTruncated = outcome.left->truncated;
        }
        if (outcome.right)
        {
            m_rightSize = outcome.right->size;
            m_rightTruncated = outcome.right->truncated;
        }
        updateFileLabels();

        if (!outcome.left || !outcome.right)
        {
            QStringList errors;
            if (!outcome.left)
            {
                errors.append(outcome.left.error());
            }
            if (!outcome.right)
            {
                errors.append(outcome.right.error());
            }
            m_statusMessage = FileCompareDialog::tr("The files could not be compared: %1")
                                  .arg(errors.join(QStringLiteral("; ")));
            m_summaryLabel->setText(m_statusMessage);
            m_stack->setCurrentWidget(m_textSplitter);
            m_leftEdit->setPlainText(outcome.left ? QString() : m_statusMessage);
            m_rightEdit->setPlainText(outcome.right ? QString() : m_statusMessage);
            return;
        }

        m_leftBytes = std::move(outcome.left->bytes);
        m_rightBytes = std::move(outcome.right->bytes);
        m_bothText = outcome.bothText;
        m_differingBytes = outcome.differingBytes;
        m_binaryView->setData(m_leftBytes, m_rightBytes, std::move(outcome.differingRows));
        if (m_bothText)
        {
            m_leftText = std::move(outcome.leftText);
            m_rightText = std::move(outcome.rightText);
            m_hunks = std::move(outcome.hunks);
            m_differingLines = outcome.differingLines;
            m_textCapped = outcome.textCapped;
            m_textReady = true;
        }
        m_bothImages = outcome.bothImages;
        m_pixelDiffAvailable = outcome.pixelDiffAvailable;
        m_differingPixels = outcome.differingPixels;
        m_leftImage = std::move(outcome.leftImage);
        m_rightImage = std::move(outcome.rightImage);
        m_diffImage = std::move(outcome.diffImage);
        m_hasData = true;
        m_modeCombo->setEnabled(true);
        if (m_bothImages)
        {
            // Auto-select Images; the signal handler applies the mode.
            const int imageIndex = m_modeCombo->findData(static_cast<int>(Mode::Images));
            if (imageIndex >= 0)
            {
                m_modeCombo->setCurrentIndex(imageIndex);
            }
        }
        applyMode();
    }

    void startTextDiff()
    {
        if (m_textDiffPending || m_textReady)
        {
            return;
        }
        ++m_textGeneration;
        const quint64 generation = m_textGeneration;
        m_textCancel = std::make_shared<CancelSource>();
        const CancelToken token = m_textCancel->token();
        m_textDiffPending = true;

        QByteArray left = m_leftBytes;
        QByteArray right = m_rightBytes;
        auto* watcher = new QFutureWatcher<TextOutcome>(q); // NOLINT: Qt-parented object
        QObject::connect(watcher, &QFutureWatcher<TextOutcome>::finished, q, [this, watcher, generation] {
            TextOutcome outcome = watcher->result();
            watcher->deleteLater();
            handleTextDiffFinished(std::move(outcome), generation);
        });
        watcher->setFuture(QtConcurrent::run([left = std::move(left), right = std::move(right), token] {
            return runForcedTextDiff(left, right, token);
        }));
    }

    void handleTextDiffFinished(TextOutcome outcome, quint64 generation)
    {
        if (generation != m_textGeneration)
        {
            return;
        }
        m_textDiffPending = false;
        m_textCancel.reset();
        if (outcome.cancelled)
        {
            return;
        }
        m_leftText = std::move(outcome.leftText);
        m_rightText = std::move(outcome.rightText);
        m_hunks = std::move(outcome.hunks);
        m_differingLines = outcome.differingLines;
        m_textCapped = outcome.capped;
        m_textReady = true;
        m_currentHunk = -1;
        prepareTextPanes();
        applyMode();
    }

    void cancelWork()
    {
        ++m_loadGeneration;
        ++m_textGeneration;
        if (m_loadCancel)
        {
            m_loadCancel->cancel();
            m_loadCancel.reset();
        }
        if (m_textCancel)
        {
            m_textCancel->cancel();
            m_textCancel.reset();
        }
    }

    [[nodiscard]] Mode effectiveMode() const
    {
        if (m_mode == Mode::Text || m_mode == Mode::Binary || m_mode == Mode::Images)
        {
            return m_mode;
        }
        if (m_bothImages)
        {
            return Mode::Images;
        }
        return m_bothText ? Mode::Text : Mode::Binary;
    }

    void applyMode()
    {
        if (!m_hasData)
        {
            return;
        }
        const Mode mode = effectiveMode();
        m_imageControls->setVisible(mode == Mode::Images);
        if (mode == Mode::Images)
        {
            m_stack->setCurrentWidget(m_imagePane);
            updateImageViews();
        }
        else if (mode == Mode::Text)
        {
            m_stack->setCurrentWidget(m_textSplitter);
            if (m_textReady)
            {
                prepareTextPanes();
            }
            else
            {
                startTextDiff();
                if (!m_textPanesFilled)
                {
                    m_syncingScroll = true;
                    m_leftEdit->setPlainText(FileCompareDialog::tr("Preparing text comparison..."));
                    m_rightEdit->setPlainText(FileCompareDialog::tr("Preparing text comparison..."));
                    m_syncingScroll = false;
                }
            }
        }
        else
        {
            m_stack->setCurrentWidget(m_binaryView);
        }
        updateSummary();
        updateNavButtons();
    }

    void renderImage(QLabel* label, QScrollArea* scroll, const QImage& image)
    {
        if (image.isNull())
        {
            label->setPixmap(QPixmap{});
            label->setText(FileCompareDialog::tr("No image"));
            QSize fallback = scroll->viewport()->size();
            if (fallback.width() <= 0 || fallback.height() <= 0)
            {
                fallback = QSize(320, 200);
            }
            label->resize(fallback);
            return;
        }

        QPixmap pixmap = QPixmap::fromImage(image);
        if (m_fitImages)
        {
            QSize available = scroll->viewport()->size();
            if (available.width() <= 8 || available.height() <= 8)
            {
                available = QSize(800, 600);
            }
            available -= QSize(4, 4);
            pixmap = pixmap.scaled(available, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        else if (m_zoomPercent != 100)
        {
            const QSize scaledSize(
                std::max(1, qRound(image.width() * m_zoomPercent / 100.0)),
                std::max(1, qRound(image.height() * m_zoomPercent / 100.0)));
            pixmap = pixmap.scaled(scaledSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        }

        label->setText(QString{});
        label->setPixmap(pixmap);
        label->resize(pixmap.size());
    }

    [[nodiscard]] QString imageInfoText(const QImage& image) const
    {
        if (image.isNull())
        {
            return FileCompareDialog::tr("No image");
        }
        return FileCompareDialog::tr("%1 x %2").arg(image.width()).arg(image.height());
    }

    void updateImageViews()
    {
        if (m_imageLeftLabel == nullptr || m_imageRightLabel == nullptr || !m_hasData)
        {
            return;
        }
        m_updatingImages = true;

        // The red overlay is precomputed at native (100%) resolution and
        // is therefore only offered at exactly 100% zoom.
        const bool canHighlight = m_pixelDiffAvailable && !m_fitImages && m_zoomPercent == 100;
        m_highlightCheck->setEnabled(canHighlight);
        if (!canHighlight && m_highlightCheck->isChecked())
        {
            const QSignalBlocker blocker(m_highlightCheck);
            m_highlightCheck->setChecked(false);
        }
        const bool highlightActive = canHighlight && m_highlightCheck->isChecked();

        renderImage(m_imageLeftLabel, m_imageLeftScroll, m_leftImage);
        renderImage(m_imageRightLabel, m_imageRightScroll,
                    highlightActive ? m_diffImage : m_rightImage);
        m_imageLeftInfoLabel->setText(imageInfoText(m_leftImage));
        m_imageRightInfoLabel->setText(
            imageInfoText(highlightActive ? m_diffImage : m_rightImage));

        if (m_fitImages)
        {
            m_zoomValueLabel->setText(FileCompareDialog::tr("Fit"));
        }
        else
        {
            m_zoomValueLabel->setText(FileCompareDialog::tr("%1%").arg(m_zoomPercent));
        }

        if (!m_bothImages)
        {
            m_imageNoteLabel->setText(
                FileCompareDialog::tr("At least one file could not be decoded as an image."));
        }
        else if (m_leftImage.size() != m_rightImage.size())
        {
            m_imageNoteLabel->setText(
                FileCompareDialog::tr("The images have different sizes (%1 x %2 and %3 x %4). "
                                      "Difference highlighting is unavailable.")
                    .arg(m_leftImage.width())
                    .arg(m_leftImage.height())
                    .arg(m_rightImage.width())
                    .arg(m_rightImage.height()));
        }
        else
        {
            m_imageNoteLabel->setText(QString{});
        }

        m_updatingImages = false;
        updateSummary();
    }

    void prepareTextPanes()
    {
        if (m_textPanesFilled || !m_textReady)
        {
            return;
        }
        m_syncingScroll = true;
        m_leftEdit->setPlainText(m_leftText);
        m_rightEdit->setPlainText(m_rightText);
        m_leftEdit->verticalScrollBar()->setValue(0);
        m_rightEdit->verticalScrollBar()->setValue(0);
        m_syncingScroll = false;
        m_leftText.clear();
        m_rightText.clear();

        std::vector<std::pair<int, int>> leftRanges;
        std::vector<std::pair<int, int>> rightRanges;
        for (const DiffHunk& hunk : m_hunks)
        {
            if (hunk.leftCount > 0)
            {
                leftRanges.emplace_back(hunk.leftStart, hunk.leftCount);
            }
            if (hunk.rightCount > 0)
            {
                rightRanges.emplace_back(hunk.rightStart, hunk.rightCount);
            }
        }
        const bool leftTruncated = m_leftEdit->setDiffHighlights(leftRanges, QColor(255, 96, 96, 60));
        const bool rightTruncated = m_rightEdit->setDiffHighlights(rightRanges, QColor(96, 200, 96, 60));
        m_highlightsTruncated = leftTruncated || rightTruncated;
        m_textPanesFilled = true;
    }

    void updateFileLabels()
    {
        const auto describe = [](const QString& path, qint64 size, bool truncated) {
            QString text = QDir::toNativeSeparators(path);
            if (size >= 0)
            {
                text += QStringLiteral("  (") + formatSize(size) + u')';
            }
            if (truncated)
            {
                text += u' ' + FileCompareDialog::tr("[truncated]");
            }
            return text;
        };
        m_leftLabel->setFullText(describe(m_leftPath, m_leftSize, m_leftTruncated));
        m_rightLabel->setFullText(describe(m_rightPath, m_rightSize, m_rightTruncated));
    }

    [[nodiscard]] QString summaryText() const
    {
        const bool textMode = effectiveMode() == Mode::Text;
        const bool imageMode = effectiveMode() == Mode::Images;
        const bool byteIdentical = m_differingBytes == 0 && m_leftBytes.size() == m_rightBytes.size();
        const bool truncated = m_leftTruncated || m_rightTruncated;
        QString text;

        if (byteIdentical && !truncated)
        {
            text = FileCompareDialog::tr("The files are identical.");
        }
        else if (byteIdentical)
        {
            text = FileCompareDialog::tr("No differences in the first %1 MB.").arg(maxFileBytes / (1024 * 1024));
        }
        else if (imageMode)
        {
            if (!m_bothImages)
            {
                text = FileCompareDialog::tr(
                    "At least one file could not be decoded as an image.");
            }
            else if (m_leftImage.size() != m_rightImage.size())
            {
                text = FileCompareDialog::tr(
                           "The images have different sizes (%1 x %2 and %3 x %4).")
                           .arg(m_leftImage.width())
                           .arg(m_leftImage.height())
                           .arg(m_rightImage.width())
                           .arg(m_rightImage.height());
            }
            else if (m_pixelDiffAvailable)
            {
                text = FileCompareDialog::tr("%1 differing pixel(s).").arg(m_differingPixels);
                if (m_differingPixels == 0)
                {
                    text = FileCompareDialog::tr("The images are identical.");
                }
            }
            else
            {
                text = FileCompareDialog::tr("The images could not be compared pixel by pixel.");
            }
        }
        else if (textMode && m_textReady)
        {
            text = m_differingLines == 0
                       ? FileCompareDialog::tr("The files are identical as text.")
                       : FileCompareDialog::tr("%1 differing line(s).").arg(m_differingLines);
            if (m_textCapped)
            {
                text += u' ';
                text += FileCompareDialog::tr("The files are too different for a detailed alignment.");
            }
        }
        else if (textMode)
        {
            text = FileCompareDialog::tr("Preparing text comparison...");
        }
        else
        {
            text = FileCompareDialog::tr("%1 differing byte(s).").arg(m_differingBytes);
        }

        if (m_highlightsTruncated && textMode && m_textReady)
        {
            text += u' ';
            text += FileCompareDialog::tr("Only part of the differing lines are highlighted.");
        }
        if (truncated)
        {
            text += u' ';
            text += FileCompareDialog::tr("Only the first %1 MB of each file were compared.")
                         .arg(maxFileBytes / (1024 * 1024));
        }
        return text;
    }

    void updateSummary()
    {
        if (m_hasData)
        {
            m_summaryLabel->setText(summaryText());
        }
    }

    void updateNavButtons()
    {
        if (!m_hasData)
        {
            m_previousButton->setEnabled(false);
            m_nextButton->setEnabled(false);
            return;
        }
        const Mode mode = effectiveMode();
        const bool hasDifferences =
            mode == Mode::Text ? (m_textReady && !m_hunks.empty())
                               : (mode == Mode::Binary && m_binaryView->hasDifferences());
        m_previousButton->setEnabled(hasDifferences);
        m_nextButton->setEnabled(hasDifferences);
    }

    void navigate(int direction)
    {
        if (!m_hasData)
        {
            return;
        }
        if (m_stack->currentWidget() == m_imagePane)
        {
            return;
        }
        if (m_stack->currentWidget() == m_binaryView)
        {
            navigateBinary(direction);
        }
        else
        {
            navigateText(direction);
        }
    }

    void navigateText(int direction)
    {
        if (!m_textReady || m_hunks.empty())
        {
            return;
        }
        int index = m_currentHunk;
        if (direction > 0)
        {
            index = index < 0 ? 0 : std::min(index + 1, static_cast<int>(m_hunks.size()) - 1);
        }
        else
        {
            index = index < 0 ? static_cast<int>(m_hunks.size()) - 1 : std::max(index - 1, 0);
        }
        m_currentHunk = index;
        const DiffHunk& hunk = m_hunks[static_cast<std::size_t>(index)];
        m_syncingScroll = true;
        goToLine(m_leftEdit, hunk.leftStart);
        goToLine(m_rightEdit, hunk.rightStart);
        m_syncingScroll = false;
    }

    void navigateBinary(int direction)
    {
        const int row = m_binaryView->currentRow();
        const int target = direction > 0 ? m_binaryView->nextDifferenceRow(row)
                                         : m_binaryView->previousDifferenceRow(row);
        if (target >= 0)
        {
            m_binaryView->goToRow(target);
        }
    }

    void goToLine(DiffTextEdit* edit, int line)
    {
        const QTextBlock block = edit->document()->findBlockByNumber(line);
        if (!block.isValid())
        {
            return;
        }
        edit->setTextCursor(QTextCursor(block));
        edit->centerCursor();
    }

    [[nodiscard]] int mapLeftToRight(int line) const
    {
        int offset = 0;
        for (const DiffHunk& hunk : m_hunks)
        {
            if (line < hunk.leftStart)
            {
                break;
            }
            if (line < hunk.leftStart + hunk.leftCount)
            {
                return hunk.rightStart
                       + std::min(line - hunk.leftStart, std::max(0, hunk.rightCount - 1));
            }
            offset = (hunk.rightStart + hunk.rightCount) - (hunk.leftStart + hunk.leftCount);
        }
        return std::max(0, line + offset);
    }

    [[nodiscard]] int mapRightToLeft(int line) const
    {
        int offset = 0;
        for (const DiffHunk& hunk : m_hunks)
        {
            if (line < hunk.rightStart)
            {
                break;
            }
            if (line < hunk.rightStart + hunk.rightCount)
            {
                return hunk.leftStart
                       + std::min(line - hunk.rightStart, std::max(0, hunk.leftCount - 1));
            }
            offset = (hunk.leftStart + hunk.leftCount) - (hunk.rightStart + hunk.rightCount);
        }
        return std::max(0, line + offset);
    }

    FileCompareDialog* q = nullptr;
    QString m_leftPath;
    QString m_rightPath;

    ElidedLabel* m_leftLabel = nullptr;       // NOLINT: Qt-parented widget
    ElidedLabel* m_rightLabel = nullptr;      // NOLINT: Qt-parented widget
    QLabel* m_summaryLabel = nullptr;         // NOLINT: Qt-parented widget
    QComboBox* m_modeCombo = nullptr;         // NOLINT: Qt-parented widget
    QPushButton* m_previousButton = nullptr;  // NOLINT: Qt-parented widget
    QPushButton* m_nextButton = nullptr;      // NOLINT: Qt-parented widget
    DiffTextEdit* m_leftEdit = nullptr;       // NOLINT: Qt-parented widget
    DiffTextEdit* m_rightEdit = nullptr;      // NOLINT: Qt-parented widget
    QSplitter* m_textSplitter = nullptr;      // NOLINT: Qt-parented widget
    BinaryDiffView* m_binaryView = nullptr;   // NOLINT: Qt-parented widget
    QWidget* m_imagePane = nullptr;           // NOLINT: Qt-parented widget
    QWidget* m_imageControls = nullptr;       // NOLINT: Qt-parented widget
    QLabel* m_imageLeftLabel = nullptr;       // NOLINT: Qt-parented widget
    QLabel* m_imageRightLabel = nullptr;      // NOLINT: Qt-parented widget
    ImageScrollArea* m_imageLeftScroll = nullptr;  // NOLINT: Qt-parented widget
    ImageScrollArea* m_imageRightScroll = nullptr; // NOLINT: Qt-parented widget
    QLabel* m_imageLeftInfoLabel = nullptr;   // NOLINT: Qt-parented widget
    QLabel* m_imageRightInfoLabel = nullptr;  // NOLINT: Qt-parented widget
    QLabel* m_imageNoteLabel = nullptr;       // NOLINT: Qt-parented widget
    QSlider* m_zoomSlider = nullptr;          // NOLINT: Qt-parented widget
    QLabel* m_zoomValueLabel = nullptr;       // NOLINT: Qt-parented widget
    QPushButton* m_fitButton = nullptr;       // NOLINT: Qt-parented widget
    QCheckBox* m_highlightCheck = nullptr;    // NOLINT: Qt-parented widget
    QStackedWidget* m_stack = nullptr;        // NOLINT: Qt-parented widget

    QByteArray m_leftBytes;
    QByteArray m_rightBytes;
    QString m_leftText;
    QString m_rightText;
    std::vector<DiffHunk> m_hunks;
    QImage m_leftImage;
    QImage m_rightImage;
    QImage m_diffImage;

    std::shared_ptr<CancelSource> m_loadCancel;
    std::shared_ptr<CancelSource> m_textCancel;

    quint64 m_loadGeneration = 0;
    quint64 m_textGeneration = 0;

    qint64 m_leftSize = -1;
    qint64 m_rightSize = -1;
    qint64 m_differingBytes = 0;
    qint64 m_differingPixels = 0;
    int m_differingLines = 0;
    int m_currentHunk = -1;
    int m_zoomPercent = 100;

    Mode m_mode = Mode::Automatic;
    bool m_hasData = false;
    bool m_bothText = false;
    bool m_bothImages = false;
    bool m_pixelDiffAvailable = false;
    bool m_fitImages = true;
    bool m_updatingImages = false;
    bool m_textReady = false;
    bool m_textDiffPending = false;
    bool m_textPanesFilled = false;
    bool m_textCapped = false;
    bool m_highlightsTruncated = false;
    bool m_syncingScroll = false;
    bool m_leftTruncated = false;
    bool m_rightTruncated = false;
    QString m_statusMessage;
};

FileCompareDialog::FileCompareDialog(const QString& leftPath, const QString& rightPath, QWidget* parent)
    : QDialog(parent)
    , m_impl(std::make_unique<Impl>(this, leftPath, rightPath))
{
}

FileCompareDialog::~FileCompareDialog()
{
    m_impl->cancelWork();
}

void FileCompareDialog::done(int result)
{
    m_impl->cancelWork();
    QDialog::done(result);
}

} // namespace fc
