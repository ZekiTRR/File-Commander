#pragma once

#include <QAbstractScrollArea>
#include <QByteArray>

namespace fc {

// Virtualized hex dump: only visible rows are painted, so multi-megabyte
// files scroll as smoothly as small ones.
class HexView final : public QAbstractScrollArea
{
    Q_OBJECT

public:
    explicit HexView(QWidget* parent = nullptr);

    void setData(const QByteArray& bytes);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    void updateScrollBars();

    QByteArray m_data;
    int m_bytesPerRow = 16;
    int m_rowHeight = 0;
    int m_addressWidth = 0;
};

} // namespace fc
