#include "fcui/IconService.h"
#include "fcui/PanelWidget.h"

#include <QApplication>
#include <QHeaderView>
#include <QMouseEvent>
#include <QSignalSpy>
#include <QTableView>
#include <QTest>

namespace {

// Sends a mouse event with explicit button state: QTest::mouseMove cannot
// hold the left button down, but a real drag needs MouseMove events with
// buttons == LeftButton.
void sendMouseEvent(QWidget* target, QEvent::Type type, const QPoint& position, Qt::MouseButton button,
                    Qt::MouseButtons buttons)
{
    QMouseEvent event(type, QPointF(position), QPointF(target->mapToGlobal(position)), button, buttons,
                      Qt::NoModifier);
    QApplication::sendEvent(target, &event);
}

// One complete drag of the Name column's right border by deltaX pixels
// (negative shrinks Name). The border is re-grabbed on every call because
// each drag moves it.
void dragNameBorder(QHeaderView* header, int deltaX)
{
    const int y = header->height() / 2;
    const int borderX = header->sectionViewportPosition(0) + header->sectionSize(0) - 2;
    sendMouseEvent(header->viewport(), QEvent::MouseButtonPress, QPoint(borderX, y), Qt::LeftButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseMove, QPoint(borderX + deltaX, y), Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseButtonRelease, QPoint(borderX + deltaX, y),
                   Qt::LeftButton, Qt::NoButton);
}

} // namespace

class PanelWidgetTest final : public QObject
{
    Q_OBJECT

private slots:
    void nameColumnDragResizesNormally();
    void nameColumnDragKeepsPaneFilled();
    void nameColumnCanBeMadeVeryNarrow();
};

void PanelWidgetTest::nameColumnDragResizesNormally()
{
    fc::IconService icons;
    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    QHeaderView* header = table->horizontalHeader();
    QVERIFY(header != nullptr);

    const int nameColumn = 0;
    const int initialName = header->sectionSize(nameColumn);
    QVERIFY(initialName > 200);

    QSignalSpy spy(header, &QHeaderView::sectionResized);

    // Grab the right border of Name (inside its right half, so the header
    // resizes Name) and drag 80 px to the right: Name must grow.
    const int y = header->height() / 2;
    const int borderX = header->sectionViewportPosition(nameColumn) + initialName - 2;
    sendMouseEvent(header->viewport(), QEvent::MouseButtonPress, QPoint(borderX, y), Qt::LeftButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseMove, QPoint(borderX + 80, y), Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseButtonRelease, QPoint(borderX + 80, y), Qt::LeftButton,
                   Qt::NoButton);
    const int grownName = header->sectionSize(nameColumn);
    QStringList spyDump;
    for (const QList<QVariant>& args : spy)
    {
        spyDump.append(QStringLiteral("(%1,%2,%3)")
                           .arg(args.at(0).toInt())
                           .arg(args.at(1).toInt())
                           .arg(args.at(2).toInt()));
    }
    QVERIFY2(grownName > initialName + 40,
             qPrintable(QStringLiteral("expected Name to grow, %1 -> %2; sectionResized: %3")
                            .arg(initialName)
                            .arg(grownName)
                            .arg(spyDump.join(u' '))));

    // Drag the border 80 px to the left: Name must shrink back.
    const int borderX2 = header->sectionViewportPosition(nameColumn) + grownName - 2;
    sendMouseEvent(header->viewport(), QEvent::MouseButtonPress, QPoint(borderX2, y), Qt::LeftButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseMove, QPoint(borderX2 - 80, y), Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseButtonRelease, QPoint(borderX2 - 80, y), Qt::LeftButton,
                   Qt::NoButton);
    const int shrunkName = header->sectionSize(nameColumn);
    QVERIFY2(shrunkName < grownName - 20,
             qPrintable(QStringLiteral("expected Name to shrink, %1 -> %2").arg(grownName).arg(shrunkName)));
}

void PanelWidgetTest::nameColumnDragKeepsPaneFilled()
{
    fc::IconService icons;
    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    QHeaderView* header = table->horizontalHeader();

    const auto visibleTotal = [header] {
        int total = 0;
        for (int logical = 0; logical < header->count(); ++logical)
        {
            if (!header->isSectionHidden(logical))
            {
                total += header->sectionSize(logical);
            }
        }
        return total;
    };

    const int initialTotal = visibleTotal();
    const int y = header->height() / 2;
    const int borderX = header->sectionViewportPosition(0) + header->sectionSize(0) - 2;
    sendMouseEvent(header->viewport(), QEvent::MouseButtonPress, QPoint(borderX, y), Qt::LeftButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseMove, QPoint(borderX + 60, y), Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseMove, QPoint(borderX + 120, y), Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(header->viewport(), QEvent::MouseButtonRelease, QPoint(borderX + 120, y), Qt::LeftButton,
                   Qt::NoButton);

    // The Name/neighbor pair trade keeps the sum constant: no dead space and
    // no scrollbar appears from the drag itself.
    QCOMPARE(visibleTotal(), initialTotal);
}

void PanelWidgetTest::nameColumnCanBeMadeVeryNarrow()
{
    fc::IconService icons;
    fc::PanelWidget panel(&icons);
    panel.resize(900, 500);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    auto* table = panel.findChild<QTableView*>();
    QVERIFY(table != nullptr);
    QHeaderView* header = table->horizontalHeader();
    QVERIFY(header != nullptr);

    // There must be no special Name minimum: repeated leftward drags keep
    // shrinking Name well below the old 140 px floor (and below 44 px).
    int previous = header->sectionSize(0);
    QVERIFY(previous > 200);
    for (int step = 0; step < 10 && previous > 60; ++step)
    {
        dragNameBorder(header, -70);
        const int current = header->sectionSize(0);
        QVERIFY2(current < previous,
                 qPrintable(QStringLiteral("expected Name to keep shrinking, %1 -> %2").arg(previous).arg(current)));
        previous = current;
    }
    QVERIFY2(previous < 44,
             qPrintable(QStringLiteral("expected Name below the old limits, got %1").arg(previous)));
}

QTEST_MAIN(PanelWidgetTest)
#include "tst_panelwidget.moc"
