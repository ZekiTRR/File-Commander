#include "fcui/HexView.h"

#include <QFontDatabase>
#include <QPainter>
#include <QScrollBar>

#include <algorithm>

namespace fc {

HexView::HexView(QWidget* parent)
    : QAbstractScrollArea(parent)
{
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPointSize(10);
    setFont(font);
    viewport()->setFont(font);
    m_rowHeight = fontMetrics().height() + 2;
    m_addressWidth = fontMetrics().horizontalAdvance(QStringLiteral("00000000")) + 16;

    verticalScrollBar()->setSingleStep(1);
    connect(verticalScrollBar(), &QScrollBar::valueChanged, viewport(), qOverload<>(&QWidget::update));
}

void HexView::setData(const QByteArray& bytes)
{
    m_data = bytes;
    verticalScrollBar()->setValue(0);
    updateScrollBars();
    viewport()->update();
}

void HexView::updateScrollBars()
{
    const qint64 rows = (m_data.size() + m_bytesPerRow - 1) / m_bytesPerRow;
    const int pageRows = std::max(1, viewport()->height() / m_rowHeight);
    verticalScrollBar()->setRange(0, std::max<qint64>(0, rows - pageRows));
    verticalScrollBar()->setPageStep(pageRows);
}

void HexView::resizeEvent(QResizeEvent* event)
{
    QAbstractScrollArea::resizeEvent(event);
    updateScrollBars();
}

void HexView::paintEvent(QPaintEvent* /*event*/)
{
    QPainter painter(viewport());
    painter.fillRect(viewport()->rect(), palette().base());
    painter.setFont(font());

    const QFontMetrics metrics(font());
    const int hexWidth = m_bytesPerRow * 3 * metrics.horizontalAdvance(u'0');
    const int hexX = m_addressWidth;
    const int asciiX = hexX + hexWidth + 12;

    const int firstRow = verticalScrollBar()->value();
    const int visibleRows = viewport()->height() / m_rowHeight + 1;

    constexpr char hexDigits[] = "0123456789ABCDEF";
    char hexBuffer[16 * 3]{};
    char asciiBuffer[16]{};

    for (int rowIndex = 0; rowIndex < visibleRows; ++rowIndex)
    {
        const qint64 row = firstRow + rowIndex;
        const qint64 offset = row * m_bytesPerRow;
        if (offset >= m_data.size())
        {
            break;
        }
        const int y = rowIndex * m_rowHeight;

        painter.setPen(palette().color(QPalette::PlaceholderText));
        painter.drawText(4,
                         y,
                         m_addressWidth - 8,
                         m_rowHeight,
                         Qt::AlignLeft | Qt::AlignVCenter,
                         QString::number(offset, 16).rightJustified(8, u'0').toUpper());

        int hexLength = 0;
        for (int byteIndex = 0; byteIndex < m_bytesPerRow; ++byteIndex)
        {
            const qint64 position = offset + byteIndex;
            if (position < m_data.size())
            {
                const auto byte = static_cast<unsigned char>(m_data[position]);
                hexBuffer[hexLength++] = hexDigits[byte >> 4];
                hexBuffer[hexLength++] = hexDigits[byte & 0xF];
                hexBuffer[hexLength++] = ' ';
                asciiBuffer[byteIndex] = (byte >= 32 && byte < 127) ? static_cast<char>(byte) : '.';
            }
            else
            {
                hexBuffer[hexLength++] = ' ';
                hexBuffer[hexLength++] = ' ';
                hexBuffer[hexLength++] = ' ';
                asciiBuffer[byteIndex] = ' ';
            }
        }

        painter.setPen(palette().color(QPalette::Text));
        painter.drawText(hexX,
                         y,
                         hexWidth,
                         m_rowHeight,
                         Qt::AlignLeft | Qt::AlignVCenter,
                         QLatin1StringView(hexBuffer, hexLength));
        painter.setPen(palette().color(QPalette::PlaceholderText));
        painter.drawText(asciiX,
                         y,
                         metrics.horizontalAdvance(u'0') * m_bytesPerRow,
                         m_rowHeight,
                         Qt::AlignLeft | Qt::AlignVCenter,
                         QLatin1StringView(asciiBuffer, m_bytesPerRow));
    }
}

} // namespace fc
