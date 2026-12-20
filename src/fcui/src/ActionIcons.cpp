#include "fcui/ActionIcons.h"

#include "fccore/Settings.h"
#include "fcwin/IconLibrary.h"

#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPen>
#include <QPixmap>

#include <cmath>
#include <functional>
#include <mutex>

namespace fc::actionIcons {
namespace {

// All action-icon caches are guarded by one mutex. Callers normally run on
// the GUI thread (drawing icons needs QPixmap/QPainter), but guarding keeps
// the hash lookups safe if an id is resolved from another thread.
std::mutex& actionIconCacheMutex()
{
    static std::mutex mutex;
    return mutex;
}

QHash<QString, QIcon>& resolvedIconCache()
{
    static QHash<QString, QIcon> cache;
    return cache;
}

QHash<QString, QIcon>& packIconCache()
{
    static QHash<QString, QIcon> cache;
    return cache;
}

struct OverridesCache
{
    bool loaded = false;
    QString raw;
    IconOverrides overrides;
};

OverridesCache& overridesCache()
{
    static OverridesCache cache;
    return cache;
}

void ensureOverridesInvalidation()
{
    // Settings edits made outside saveIconOverrides() (e.g. preview rollback)
    // must drop resolved icons too.
    static const bool connected = [] {
        QObject::connect(&Settings::instance(), &Settings::changed, [](const QString& key) {
            if (key == QStringLiteral("actions/iconOverridesV1"))
            {
                invalidateActionIconCaches();
            }
        });
        return true;
    }();
    (void)connected;
}

QColor inkColor()
{
    const QColor text = QGuiApplication::palette().color(QPalette::Text);
    return text.isValid() ? text : QColor(QStringLiteral("#202020"));
}

QColor baseColor()
{
    const QColor base = QGuiApplication::palette().color(QPalette::Base);
    return base.isValid() ? base : QColor(QStringLiteral("#ffffff"));
}

QColor accentColor()
{
    const QColor highlight = QGuiApplication::palette().color(QPalette::Active, QPalette::Highlight);
    return highlight.isValid() ? highlight : QColor(QStringLiteral("#2f7fd0"));
}

// Draws on a 96x96 pixmap with device pixel ratio 2: painter coordinates
// are logical (0..48) and the paint engine scales them by the DPR, so the
// drawing must NOT be scaled again (that would crop it to the top-left
// quadrant).
QIcon makeIcon(const std::function<void(QPainter&)>& draw)
{
    QPixmap pixmap(96, 96);
    pixmap.fill(Qt::transparent);
    pixmap.setDevicePixelRatio(2.0);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(inkColor(), 2.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    draw(painter);
    painter.end();
    return QIcon(pixmap);
}

void drawArrowHead(QPainter& painter, const QPointF& tip, const QPointF& wing1, const QPointF& wing2)
{
    QPainterPath path;
    path.moveTo(tip);
    path.lineTo(wing1);
    path.moveTo(tip);
    path.lineTo(wing2);
    painter.drawPath(path);
}

void drawDoc(QPainter& painter, const QRectF& rect, bool filled)
{
    if (filled)
    {
        painter.save();
        painter.setBrush(baseColor());
        painter.setPen(Qt::NoPen);
        painter.drawRoundedRect(rect, 2.5, 2.5);
        painter.restore();
    }
    painter.drawRoundedRect(rect, 2.5, 2.5);
    // Folded corner (top-right) only: text lines are illegible at 16px.
    const QPointF foldTop(rect.right() - 6, rect.top());
    const QPointF foldBottom(rect.right(), rect.top() + 6);
    painter.drawLine(foldTop, foldBottom);
    painter.drawLine(foldTop, QPointF(rect.right() - 6, rect.top() + 6));
}

void drawFolder(QPainter& painter, const QRectF& rect)
{
    const qreal tabWidth = rect.width() * 0.45;
    const qreal tabHeight = rect.height() * 0.24;
    QPainterPath path;
    path.moveTo(rect.left(), rect.bottom());
    path.lineTo(rect.left(), rect.top());
    path.lineTo(rect.left() + tabWidth, rect.top());
    path.lineTo(rect.left() + tabWidth + tabHeight * 0.7, rect.top() + tabHeight);
    path.lineTo(rect.right(), rect.top() + tabHeight);
    path.lineTo(rect.right(), rect.bottom());
    path.closeSubpath();
    painter.drawPath(path);
}

// Thick accent arrow with a bold head, for the secondary/directional element.
void drawAccentArrow(QPainter& painter, const QPointF& from, const QPointF& tip, const QPointF& wing1,
                     const QPointF& wing2, qreal width = 3.3)
{
    painter.save();
    painter.setPen(QPen(accentColor(), width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawLine(from, tip);
    drawArrowHead(painter, tip, wing1, wing2);
    painter.restore();
}

// Small circled plus overlapping a corner (new/duplicate badge). The base
// fill masks whatever outline runs underneath the badge.
void drawPlusBadge(QPainter& painter, const QPointF& center, qreal radius)
{
    painter.save();
    painter.setBrush(baseColor());
    painter.setPen(QPen(inkColor(), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawEllipse(center, radius, radius);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(accentColor(), 3.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    const qreal arm = radius * 0.55;
    painter.drawLine(center - QPointF(arm, 0), center + QPointF(arm, 0));
    painter.drawLine(center - QPointF(0, arm), center + QPointF(0, arm));
    painter.restore();
}

// Magnifier handle + lens (lens centre 20,20, radius 11); callers draw the
// +/-/0 glyph inside the lens.
void drawMagnifierLens(QPainter& painter)
{
    painter.save();
    painter.setPen(QPen(inkColor(), 5.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawLine(QPointF(27.8, 27.8), QPointF(38, 38));
    painter.restore();
    painter.save();
    painter.setPen(QPen(inkColor(), 3.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawEllipse(QPointF(20, 20), 11, 11);
    painter.restore();
}

// TC icon pack (scripts/build_tc_icon_pack.py): FC action id -> 0-based
// WCMICONS index, loaded once from the embedded tc_icon_map.json. Pack
// bitmaps are palette-independent, so built icons are cached forever.
const QHash<QString, int>& tcIconMap()
{
    static const QHash<QString, int> map = [] {
        QHash<QString, int> result;
        QFile file(QStringLiteral(":/resources/tc_icon_map.json"));
        if (!file.open(QIODevice::ReadOnly))
        {
            return result;
        }
        const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
        if (document.isObject())
        {
            const QJsonObject root = document.object();
            for (auto it = root.begin(); it != root.end(); ++it)
            {
                result.insert(it.key(), it.value().toInt(-1));
            }
        }
        return result;
    }();
    return map;
}

QIcon packIconForAction(const QString& id)
{
    {
        std::lock_guard lock(actionIconCacheMutex());
        if (const auto cached = packIconCache().constFind(id); cached != packIconCache().cend())
        {
            return cached.value();
        }
    }
    QIcon icon;
    const auto it = tcIconMap().constFind(id);
    if (it != tcIconMap().cend() && it.value() >= 0)
    {
        const int index = it.value();
        for (const int size : {16, 24, 32})
        {
            icon.addFile(QStringLiteral(":/tcicons/idx%1_id%2_%3.png")
                             .arg(index, 3, 10, QChar('0'))
                             .arg(index + 1, 3, 10, QChar('0'))
                             .arg(size),
                         QSize(size, size));
        }
        if (icon.isNull())
        {
            icon = QIcon();
        }
    }
    std::lock_guard lock(actionIconCacheMutex());
    packIconCache().insert(id, icon);
    return icon;
}

} // namespace

QIcon iconForActionId(const QString& id)
{
    if (id == QStringLiteral("back"))
    {
        // Bold left arrow leaving an open tray (inbox/door outline).
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            QPainterPath tray;
            tray.moveTo(8, 21);
            tray.lineTo(15, 37);
            tray.lineTo(33, 37);
            tray.lineTo(40, 21);
            p.drawPath(tray);
            p.restore();
            drawAccentArrow(p, QPointF(31, 24), QPointF(10.5, 24), QPointF(19, 13), QPointF(19, 35), 3.4);
        });
    }
    if (id == QStringLiteral("forward"))
    {
        // Bold right arrow entering an open tray (inbox/door outline).
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            QPainterPath tray;
            tray.moveTo(8, 21);
            tray.lineTo(15, 37);
            tray.lineTo(33, 37);
            tray.lineTo(40, 21);
            p.drawPath(tray);
            p.restore();
            drawAccentArrow(p, QPointF(17, 24), QPointF(37.5, 24), QPointF(29, 13), QPointF(29, 35), 3.4);
        });
    }
    if (id == QStringLiteral("up"))
    {
        // Folder with a bold up arrow inside it (go to parent folder).
        return makeIcon([](QPainter& p) {
            drawFolder(p, QRectF(9, 13, 30, 25));
            drawAccentArrow(p, QPointF(24, 34), QPointF(24, 19), QPointF(17, 26), QPointF(31, 26), 3.3);
        });
    }
    if (id == QStringLiteral("refresh"))
    {
        // Circular arrow: thick arc with a bold accent arrowhead at the top.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 3.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawArc(QRectF(10, 10, 28, 28), 55 * 16, 275 * 16);
            p.restore();
            p.save();
            p.setPen(QPen(accentColor(), 3.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            drawArrowHead(p, QPointF(32, 11), QPointF(23, 9), QPointF(28, 20));
            p.restore();
        });
    }
    if (id == QStringLiteral("copy"))
    {
        // Copy to the other panel: document, bold right arrow, second document.
        return makeIcon([](QPainter& p) {
            drawDoc(p, QRectF(6, 13, 16, 27), false);
            drawDoc(p, QRectF(27, 9, 16, 27), true);
            drawAccentArrow(p, QPointF(15, 25), QPointF(37, 25), QPointF(30, 18), QPointF(30, 32), 3.2);
        });
    }
    if (id == QStringLiteral("copyMultiple"))
    {
        // One document fanning out to two documents with arrows.
        return makeIcon([](QPainter& p) {
            drawDoc(p, QRectF(5, 14, 16, 24), false);
            drawDoc(p, QRectF(30, 6, 13, 18), true);
            drawDoc(p, QRectF(30, 26, 13, 18), true);
            p.save();
            p.setPen(QPen(accentColor(), 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(21, 21), QPointF(28, 15));
            drawArrowHead(p, QPointF(29, 14), QPointF(24, 14), QPointF(28, 19));
            p.drawLine(QPointF(21, 32), QPointF(28, 36));
            drawArrowHead(p, QPointF(29, 37), QPointF(24, 33), QPointF(28, 42));
            p.restore();
        });
    }
    if (id == QStringLiteral("move"))
    {
        // Document in front of a folder, bold arrow carrying it into the folder.
        return makeIcon([](QPainter& p) {
            drawFolder(p, QRectF(18, 13, 24, 25));
            drawDoc(p, QRectF(6, 15, 13, 19), true);
            drawAccentArrow(p, QPointF(13, 27), QPointF(34, 27), QPointF(27, 20), QPointF(27, 34), 3.2);
        });
    }
    if (id == QStringLiteral("delete"))
    {
        // Trash can: lid with handle, tapered body, three ribs.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(9, 15), QPointF(39, 15));
            QPainterPath handle;
            handle.moveTo(20, 15);
            handle.lineTo(20, 9.5);
            handle.lineTo(28, 9.5);
            handle.lineTo(28, 15);
            p.drawPath(handle);
            QPainterPath bin;
            bin.moveTo(13.5, 19);
            bin.lineTo(34.5, 19);
            bin.lineTo(32, 38);
            bin.lineTo(16, 38);
            bin.closeSubpath();
            p.drawPath(bin);
            p.drawLine(QPointF(20, 24), QPointF(20.5, 33));
            p.drawLine(QPointF(24, 24), QPointF(24, 33));
            p.drawLine(QPointF(28, 24), QPointF(27.5, 33));
            p.restore();
        });
    }
    if (id == QStringLiteral("view"))
    {
        // Eye with iris ring and a solid accent pupil.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            QPainterPath eye;
            eye.moveTo(5, 24);
            eye.quadTo(QPointF(15, 11), QPointF(24, 11));
            eye.quadTo(QPointF(33, 11), QPointF(43, 24));
            eye.quadTo(QPointF(33, 37), QPointF(24, 37));
            eye.quadTo(QPointF(15, 37), QPointF(5, 24));
            p.drawPath(eye);
            p.drawEllipse(QPointF(24, 24), 6.5, 6.5);
            p.restore();
            p.save();
            p.setBrush(accentColor());
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPointF(24, 24), 3.0, 3.0);
            p.restore();
        });
    }
    if (id == QStringLiteral("settings"))
    {
        // Gear: eight filled teeth (rotated rectangles) around a disc with
        // a centre hole.
        return makeIcon([](QPainter& p) {
            p.save();
            p.translate(24, 24);
            p.setBrush(inkColor());
            p.setPen(Qt::NoPen);
            for (int i = 0; i < 8; ++i)
            {
                p.save();
                p.rotate(i * 45.0);
                p.drawRoundedRect(QRectF(-3.25, -16.5, 6.5, 9.5), 1.5, 1.5);
                p.restore();
            }
            p.restore();
            p.save();
            p.setBrush(baseColor());
            p.setPen(QPen(inkColor(), 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawEllipse(QPointF(24, 24), 11, 11);
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(QPointF(24, 24), 4.5, 4.5);
            p.restore();
        });
    }
    if (id == QStringLiteral("duplicate"))
    {
        // Two overlapping documents plus a circled-plus badge.
        return makeIcon([](QPainter& p) {
            drawDoc(p, QRectF(15, 6, 20, 28), false);
            drawDoc(p, QRectF(8, 12, 20, 28), true);
            drawPlusBadge(p, QPointF(34, 34), 8);
        });
    }
    if (id == QStringLiteral("copyfiles"))
    {
        // Clipboard with a second sheet peeking out behind it and two
        // page lines on the front sheet.
        return makeIcon([](QPainter& p) {
            p.drawRoundedRect(QRectF(16, 13, 22, 29), 3, 3);
            p.save();
            p.setBrush(baseColor());
            p.drawRoundedRect(QRectF(10, 10, 22, 29), 3, 3);
            p.setBrush(inkColor());
            p.setPen(Qt::NoPen);
            p.drawRoundedRect(QRectF(16, 6, 10, 7), 2, 2);
            p.restore();
            p.drawLine(QPointF(15, 21), QPointF(27, 21));
            p.drawLine(QPointF(15, 27), QPointF(24, 27));
        });
    }
    if (id == QStringLiteral("cutfiles"))
    {
        // Scissors over a page: two grip rings, crossing blades, accent pivot.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setBrush(baseColor());
            p.drawRoundedRect(QRectF(15, 7, 19, 32), 2.5, 2.5);
            p.restore();
            p.drawRoundedRect(QRectF(15, 7, 19, 32), 2.5, 2.5);
            p.drawLine(QPointF(28, 7), QPointF(34, 13));
            p.drawLine(QPointF(28, 7), QPointF(28, 13));
            p.save();
            p.setPen(QPen(inkColor(), 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(18.5, 31.5), QPointF(33, 13));
            p.drawLine(QPointF(29.5, 31.5), QPointF(15, 13));
            p.drawEllipse(QPointF(16, 35), 4.5, 4.5);
            p.drawEllipse(QPointF(32, 35), 4.5, 4.5);
            p.restore();
            p.save();
            p.setBrush(accentColor());
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPointF(24, 24.5), 2.4, 2.4);
            p.restore();
        });
    }
    if (id == QStringLiteral("pastefiles"))
    {
        // Clipboard with a bold down arrow onto a target line.
        return makeIcon([](QPainter& p) {
            p.drawRoundedRect(QRectF(13, 11, 22, 29), 3, 3);
            p.save();
            p.setBrush(inkColor());
            p.setPen(Qt::NoPen);
            p.drawRoundedRect(QRectF(19, 6, 10, 7), 2, 2);
            p.restore();
            drawAccentArrow(p, QPointF(24, 17), QPointF(24, 33), QPointF(18, 26), QPointF(30, 26), 3.2);
            p.drawLine(QPointF(18, 37), QPointF(30, 37));
        });
    }
    if (id == QStringLiteral("attributes"))
    {
        // Properties: three slider tracks with solid accent knobs.
        return makeIcon([](QPainter& p) {
            const auto slider = [&p](qreal y, qreal knobX) {
                p.save();
                p.setPen(QPen(inkColor(), 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.drawLine(QPointF(9, y), QPointF(39, y));
                p.restore();
                p.save();
                p.setBrush(accentColor());
                p.setPen(Qt::NoPen);
                p.drawEllipse(QPointF(knobX, y), 4.2, 4.2);
                p.restore();
            };
            slider(14, 28);
            slider(24, 18);
            slider(34, 31);
        });
    }
    if (id == QStringLiteral("runas"))
    {
        // Shield with a bold up arrow (run elevated).
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            QPainterPath shield;
            shield.moveTo(24, 7);
            shield.lineTo(38, 12);
            shield.lineTo(38, 24);
            shield.quadTo(QPointF(38, 34), QPointF(24, 42));
            shield.quadTo(QPointF(10, 34), QPointF(10, 24));
            shield.lineTo(10, 12);
            shield.closeSubpath();
            p.drawPath(shield);
            p.restore();
            drawAccentArrow(p, QPointF(24, 33), QPointF(24, 19), QPointF(17, 26), QPointF(31, 26), 3.2);
        });
    }
    if (id == QStringLiteral("shortcut"))
    {
        // Document with a curved link arrow sweeping to the right.
        return makeIcon([](QPainter& p) {
            drawDoc(p, QRectF(13, 8, 22, 32), false);
            p.save();
            p.setPen(QPen(accentColor(), 3.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            QPainterPath curve;
            curve.moveTo(18, 34);
            curve.quadTo(QPointF(19, 19), QPointF(31, 23));
            p.drawPath(curve);
            drawArrowHead(p, QPointF(33, 24), QPointF(24.5, 27.5), QPointF(28.3, 16.1));
            p.restore();
        });
    }
    // The ids below are registered toolbar actions that previously fell back
    // to generic Qt standard pixmaps in MainWindow (zoomIn/zoomOut even
    // shared the identical fallback); they get proper glyphs here instead.
    if (id == QStringLiteral("newFolder"))
    {
        // Folder plus a circled-plus badge.
        return makeIcon([](QPainter& p) {
            drawFolder(p, QRectF(8, 11, 25, 24));
            drawPlusBadge(p, QPointF(34, 33), 8);
        });
    }
    if (id == QStringLiteral("newFile"))
    {
        // Document plus a circled-plus badge.
        return makeIcon([](QPainter& p) {
            drawDoc(p, QRectF(9, 8, 20, 29), false);
            drawPlusBadge(p, QPointF(33, 33), 8);
        });
    }
    if (id == QStringLiteral("rename") || id == QStringLiteral("edit"))
    {
        // Diagonal pencil (accent body, ink outline, wood tip) writing on
        // a full-width underline.
        return makeIcon([](QPainter& p) {
            p.drawLine(QPointF(9, 37), QPointF(39, 37));
            p.save();
            p.setBrush(accentColor());
            p.setPen(QPen(inkColor(), 2.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            QPainterPath body;
            body.moveTo(20.2, 23.8);
            body.lineTo(32.5, 11.5);
            body.lineTo(37.5, 16.5);
            body.lineTo(25.2, 28.8);
            body.closeSubpath();
            p.drawPath(body);
            p.setBrush(baseColor());
            QPainterPath tip;
            tip.moveTo(17, 32);
            tip.lineTo(20.2, 23.8);
            tip.lineTo(25.2, 28.8);
            tip.closeSubpath();
            p.drawPath(tip);
            p.setBrush(inkColor());
            p.setPen(Qt::NoPen);
            QPainterPath lead;
            lead.moveTo(17, 32);
            lead.lineTo(18.1, 29.1);
            lead.lineTo(19.9, 30.9);
            lead.closeSubpath();
            p.drawPath(lead);
            p.restore();
            p.drawLine(QPointF(29, 15), QPointF(34, 20));
        });
    }
    if (id == QStringLiteral("copyPath"))
    {
        // Document with an accent location pin (copy the path/location).
        return makeIcon([](QPainter& p) {
            drawDoc(p, QRectF(9, 9, 20, 30), false);
            p.save();
            p.setBrush(accentColor());
            p.setPen(Qt::NoPen);
            QPainterPath tip;
            tip.moveTo(26, 32);
            tip.lineTo(36, 32);
            tip.lineTo(31, 40);
            tip.closeSubpath();
            p.drawPath(tip);
            p.drawEllipse(QPointF(31, 27), 7, 7);
            p.setBrush(baseColor());
            p.drawEllipse(QPointF(31, 27), 2.6, 2.6);
            p.restore();
        });
    }
    if (id == QStringLiteral("quit"))
    {
        // Power symbol: open circle with a vertical bar.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 3.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawArc(QRectF(11, 11, 26, 26), 135 * 16, 270 * 16);
            p.drawLine(QPointF(24, 8), QPointF(24, 23));
            p.restore();
        });
    }
    if (id == QStringLiteral("newWindow"))
    {
        // Two overlapping windows, the front one filled with a title bar.
        return makeIcon([](QPainter& p) {
            p.drawRoundedRect(QRectF(16, 9, 23, 21), 2.5, 2.5);
            p.save();
            p.setBrush(baseColor());
            p.drawRoundedRect(QRectF(9, 18, 23, 21), 2.5, 2.5);
            p.restore();
            p.drawLine(QPointF(13, 24), QPointF(28, 24));
        });
    }
    if (id == QStringLiteral("about"))
    {
        // Circled "i": accent dot over an accent stem.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawEllipse(QPointF(24, 24), 14, 14);
            p.restore();
            p.save();
            p.setBrush(accentColor());
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPointF(24, 16.5), 2.8, 2.8);
            p.restore();
            p.save();
            p.setPen(QPen(accentColor(), 3.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(24, 23), QPointF(24, 33));
            p.restore();
        });
    }
    if (id == QStringLiteral("undo"))
    {
        // Curved arrow sweeping left over the top, accent head.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            QPainterPath curve;
            curve.moveTo(36, 29);
            curve.cubicTo(QPointF(35, 12), QPointF(24, 21), QPointF(13, 21));
            p.drawPath(curve);
            p.restore();
            p.save();
            p.setPen(QPen(accentColor(), 3.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            drawArrowHead(p, QPointF(11, 21), QPointF(19, 14), QPointF(19, 28));
            p.restore();
        });
    }
    if (id == QStringLiteral("redo"))
    {
        // Curved arrow sweeping right over the top, accent head.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            QPainterPath curve;
            curve.moveTo(12, 29);
            curve.cubicTo(QPointF(13, 12), QPointF(24, 21), QPointF(35, 21));
            p.drawPath(curve);
            p.restore();
            p.save();
            p.setPen(QPen(accentColor(), 3.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            drawArrowHead(p, QPointF(37, 21), QPointF(29, 14), QPointF(29, 28));
            p.restore();
        });
    }
    if (id == QStringLiteral("zoomIn"))
    {
        // Magnifier with an accent plus inside the lens.
        return makeIcon([](QPainter& p) {
            drawMagnifierLens(p);
            p.save();
            p.setPen(QPen(accentColor(), 3.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(15, 20), QPointF(25, 20));
            p.drawLine(QPointF(20, 15), QPointF(20, 25));
            p.restore();
        });
    }
    if (id == QStringLiteral("zoomOut"))
    {
        // Magnifier with an accent minus inside the lens.
        return makeIcon([](QPainter& p) {
            drawMagnifierLens(p);
            p.save();
            p.setPen(QPen(accentColor(), 3.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(15, 20), QPointF(25, 20));
            p.restore();
        });
    }
    if (id == QStringLiteral("zoomReset"))
    {
        // Magnifier with an accent zero ring inside the lens.
        return makeIcon([](QPainter& p) {
            drawMagnifierLens(p);
            p.save();
            p.setPen(QPen(accentColor(), 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawEllipse(QPointF(20, 20), 4.5, 4.5);
            p.restore();
        });
    }
    // Default main-toolbar and F-key-bar actions (view modes, archive,
    // network, search, sync, copy names, user menu, keyboard shortcuts).
    if (id == QStringLiteral("briefView"))
    {
        // Compact list: four rows with accent bullet markers on the left.
        return makeIcon([](QPainter& p) {
            for (int row = 0; row < 4; ++row)
            {
                const qreal y = 12.0 + row * 8.0;
                p.save();
                p.setBrush(accentColor());
                p.setPen(Qt::NoPen);
                p.drawEllipse(QPointF(11, y), 2.3, 2.3);
                p.restore();
                p.save();
                p.setPen(QPen(inkColor(), 2.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.drawLine(QPointF(17.5, y), QPointF(38, y));
                p.restore();
            }
        });
    }
    if (id == QStringLiteral("detailsView"))
    {
        // Details table: framed grid with a header row and column dividers.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawRoundedRect(QRectF(7, 10, 34, 28), 2.5, 2.5);
            p.drawLine(QPointF(7, 18), QPointF(41, 18));
            p.drawLine(QPointF(19, 18), QPointF(19, 38));
            p.drawLine(QPointF(31, 18), QPointF(31, 38));
            p.restore();
            p.save();
            p.setPen(QPen(accentColor(), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(13, 14), QPointF(35, 14));
            p.restore();
        });
    }
    if (id == QStringLiteral("thumbsView"))
    {
        // Thumbnail grid: 2x2 frames, each with a tiny accent photo peak.
        return makeIcon([](QPainter& p) {
            const qreal origins[2] = {8.0, 25.0};
            for (const qreal x : origins)
            {
                for (const qreal y : origins)
                {
                    p.save();
                    p.setPen(QPen(inkColor(), 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                    p.setBrush(Qt::NoBrush);
                    p.drawRoundedRect(QRectF(x, y, 15, 15), 2.5, 2.5);
                    p.restore();
                    p.save();
                    p.setPen(QPen(accentColor(), 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                    QPainterPath peak;
                    peak.moveTo(x + 3.5, y + 11.8);
                    peak.lineTo(x + 7.2, y + 7.0);
                    peak.lineTo(x + 11.8, y + 11.8);
                    p.drawPath(peak);
                    p.restore();
                }
            }
        });
    }
    if (id == QStringLiteral("separateTree"))
    {
        // Directory tree: a folder root linked to two indented child nodes.
        return makeIcon([](QPainter& p) {
            drawFolder(p, QRectF(11, 7, 17, 13));
            p.save();
            p.setPen(QPen(inkColor(), 2.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            QPainterPath branches;
            branches.moveTo(15, 20);
            branches.lineTo(15, 36);
            branches.moveTo(15, 25.5);
            branches.lineTo(24, 25.5);
            branches.moveTo(15, 34.5);
            branches.lineTo(24, 34.5);
            p.drawPath(branches);
            p.restore();
            p.save();
            p.setBrush(accentColor());
            p.setPen(Qt::NoPen);
            p.drawRoundedRect(QRectF(24, 21.5, 13, 8), 2, 2);
            p.drawRoundedRect(QRectF(24, 30.5, 13, 8), 2, 2);
            p.restore();
        });
    }
    if (id == QStringLiteral("flatView"))
    {
        // Flat list: stacked rounded bars without hierarchy, middle one accent.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 2.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawRoundedRect(QRectF(8, 9.5, 32, 7.5), 3.0, 3.0);
            p.drawRoundedRect(QRectF(8, 31, 32, 7.5), 3.0, 3.0);
            p.restore();
            p.save();
            p.setBrush(accentColor());
            p.setPen(Qt::NoPen);
            p.drawRoundedRect(QRectF(8, 20.25, 32, 7.5), 3.0, 3.0);
            p.restore();
        });
    }
    if (id == QStringLiteral("invertSelection"))
    {
        // Invert selection: circle split into an empty and an accent-filled half.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(Qt::NoPen);
            p.setBrush(accentColor());
            QPainterPath half;
            half.moveTo(24, 11);
            half.arcTo(QRectF(11, 11, 26, 26), 90, -180);
            half.closeSubpath();
            p.drawPath(half);
            p.restore();
            p.save();
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(inkColor(), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawEllipse(QPointF(24, 24), 13, 13);
            p.drawLine(QPointF(24, 11), QPointF(24, 37));
            p.restore();
        });
    }
    if (id == QStringLiteral("createArchive"))
    {
        // Archive box with a lid seam and an accent zipper pull and teeth.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawRoundedRect(QRectF(9, 9, 30, 30), 3, 3);
            p.drawLine(QPointF(9, 17.5), QPointF(39, 17.5));
            p.restore();
            p.save();
            p.setPen(QPen(accentColor(), 2.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(24, 17.5), QPointF(24, 39));
            p.drawLine(QPointF(21, 31.5), QPointF(27, 31.5));
            p.drawLine(QPointF(21, 35.5), QPointF(27, 35.5));
            p.restore();
            p.save();
            p.setBrush(accentColor());
            p.setPen(Qt::NoPen);
            p.drawRoundedRect(QRectF(20.8, 18.5, 6.4, 9), 1.6, 1.6);
            p.restore();
        });
    }
    if (id == QStringLiteral("unpackArchive"))
    {
        // Archive box with a bold accent arrow lifting the contents out.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawRoundedRect(QRectF(10, 22, 28, 17), 2.5, 2.5);
            p.drawLine(QPointF(10, 28), QPointF(38, 28));
            p.restore();
            drawAccentArrow(p, QPointF(24, 34), QPointF(24, 7.5), QPointF(17, 14.5), QPointF(31, 14.5), 3.4);
        });
    }
    if (id == QStringLiteral("networkConnect"))
    {
        // Globe (meridians and equator) with a bold accent arrow joining it.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawEllipse(QPointF(21, 21), 11.5, 11.5);
            p.drawEllipse(QPointF(21, 21), 5, 11.5);
            p.drawLine(QPointF(9.5, 21), QPointF(32.5, 21));
            p.restore();
            drawAccentArrow(p, QPointF(41, 41), QPointF(31, 31), QPointF(33.12, 39.48),
                            QPointF(39.48, 33.12), 3.4);
        });
    }
    if (id == QStringLiteral("networkConnectNew"))
    {
        // Globe with a circled-plus badge in the lower-right corner.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 2.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawEllipse(QPointF(20, 20), 11.5, 11.5);
            p.drawEllipse(QPointF(20, 20), 5, 11.5);
            p.drawLine(QPointF(8.5, 20), QPointF(31.5, 20));
            p.restore();
            drawPlusBadge(p, QPointF(34, 34), 8);
        });
    }
    if (id == QStringLiteral("find"))
    {
        // Standalone magnifying glass (lens and handle, no zoom glyph).
        return makeIcon([](QPainter& p) { drawMagnifierLens(p); });
    }
    if (id == QStringLiteral("multiRename"))
    {
        // Old-name text lines, accent replace arrow down to the new name line.
        return makeIcon([](QPainter& p) {
            p.drawLine(QPointF(9, 11), QPointF(39, 11));
            p.drawLine(QPointF(9, 18), QPointF(27, 18));
            drawAccentArrow(p, QPointF(24, 22), QPointF(24, 30.5), QPointF(18, 25), QPointF(30, 25), 3.0);
            p.save();
            p.setPen(QPen(accentColor(), 3.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(9, 36), QPointF(39, 36));
            p.restore();
        });
    }
    if (id == QStringLiteral("sync"))
    {
        // Two circular arrows chasing each other around the circle.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 3.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawArc(QRectF(11, 11, 26, 26), 160 * 16, -140 * 16);
            p.drawArc(QRectF(11, 11, 26, 26), 340 * 16, -140 * 16);
            p.restore();
            p.save();
            p.setPen(QPen(accentColor(), 3.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            drawArrowHead(p, QPointF(36.22, 19.55), QPointF(29.42, 14.04), QPointF(37.88, 10.96));
            drawArrowHead(p, QPointF(11.78, 28.45), QPointF(18.58, 33.96), QPointF(10.12, 37.04));
            p.restore();
        });
    }
    if (id == QStringLiteral("copyFullNames"))
    {
        // Document with path lines and an accent chain-link badge.
        return makeIcon([](QPainter& p) {
            drawDoc(p, QRectF(8, 6, 22, 30), false);
            p.drawLine(QPointF(13, 17), QPointF(25, 17));
            p.drawLine(QPointF(13, 23), QPointF(21, 23));
            p.drawLine(QPointF(13, 29), QPointF(25, 29));
            p.save();
            p.translate(35, 35);
            p.rotate(-45);
            p.setPen(QPen(accentColor(), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(QRectF(-8, -3.2, 9, 6.4), 3.2, 3.2);
            p.setBrush(baseColor());
            p.drawRoundedRect(QRectF(-1, -3.2, 9, 6.4), 3.2, 3.2);
            p.restore();
        });
    }
    if (id == QStringLiteral("userMenu"))
    {
        // Menu lines with an accent star badge (custom user menu).
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(8, 11), QPointF(38, 11));
            p.drawLine(QPointF(8, 20), QPointF(38, 20));
            p.drawLine(QPointF(8, 29), QPointF(38, 29));
            p.restore();
            const QPointF center(36, 35);
            p.save();
            p.setBrush(baseColor());
            p.setPen(Qt::NoPen);
            p.drawEllipse(center, 8.8, 8.8);
            p.setBrush(accentColor());
            p.setPen(QPen(accentColor(), 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            QPainterPath star;
            const qreal pi = 3.14159265358979323846;
            for (int i = 0; i < 10; ++i)
            {
                const qreal radius = (i % 2 == 0) ? 7.2 : 3.1;
                const qreal angle = -pi / 2.0 + i * pi / 5.0;
                const QPointF point(center.x() + radius * std::cos(angle),
                                    center.y() + radius * std::sin(angle));
                if (i == 0)
                {
                    star.moveTo(point);
                }
                else
                {
                    star.lineTo(point);
                }
            }
            star.closeSubpath();
            p.drawPath(star);
            p.restore();
        });
    }
    if (id == QStringLiteral("keyboardShortcuts"))
    {
        // Keyboard: rounded body with rows of keys and an accent space bar.
        return makeIcon([](QPainter& p) {
            p.save();
            p.setPen(QPen(inkColor(), 2.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawRoundedRect(QRectF(5, 10, 38, 28), 4, 4);
            const qreal keyXs[] = {11, 19.5, 28, 36.5};
            for (const qreal x : keyXs)
            {
                p.drawLine(QPointF(x, 17.5), QPointF(x + 3.5, 17.5));
                p.drawLine(QPointF(x, 24.5), QPointF(x + 3.5, 24.5));
            }
            p.restore();
            p.save();
            p.setPen(QPen(accentColor(), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(16, 31.5), QPointF(32, 31.5));
            p.restore();
        });
    }
    return {};
}

IconOverrides loadIconOverrides()
{
    ensureOverridesInvalidation();
    const QString text = Settings::instance().value(QStringLiteral("actions/iconOverridesV1")).toString();
    {
        std::lock_guard lock(actionIconCacheMutex());
        OverridesCache& cache = overridesCache();
        if (cache.loaded && cache.raw == text)
        {
            return cache.overrides;
        }
    }

    IconOverrides overrides;
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8());
    if (document.isObject())
    {
        const QJsonObject root = document.object();
        for (auto it = root.begin(); it != root.end(); ++it)
        {
            const QJsonObject value = it.value().toObject();
            IconOverride override;
            override.path = value.value(QStringLiteral("icon")).toString();
            override.index = value.value(QStringLiteral("iconIndex")).toInt(0);
            if (!override.path.isEmpty())
            {
                overrides.insert(it.key(), override);
            }
        }
    }

    std::lock_guard lock(actionIconCacheMutex());
    OverridesCache& cache = overridesCache();
    cache.loaded = true;
    cache.raw = text;
    cache.overrides = overrides;
    return cache.overrides;
}

void saveIconOverrides(const IconOverrides& overrides)
{
    QJsonObject root;
    for (auto it = overrides.cbegin(); it != overrides.cend(); ++it)
    {
        if (it.value().path.isEmpty())
        {
            continue;
        }
        QJsonObject value;
        value.insert(QStringLiteral("icon"), it.value().path);
        value.insert(QStringLiteral("iconIndex"), it.value().index);
        root.insert(it.key(), value);
    }
    const QString text = QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact));
    Settings::instance().setValue(QStringLiteral("actions/iconOverridesV1"), text);
    invalidateActionIconCaches();
}

QIcon resolvedActionIcon(const QString& id)
{
    ensureOverridesInvalidation();
    {
        std::lock_guard lock(actionIconCacheMutex());
        const auto& cache = resolvedIconCache();
        if (const auto cached = cache.constFind(id); cached != cache.cend())
        {
            return cached.value();
        }
    }

    QIcon icon;
    const IconOverrides overrides = loadIconOverrides();
    const auto it = overrides.find(id);
    if (it != overrides.cend() && !it.value().path.isEmpty())
    {
        icon = win::loadLibraryIcon(it.value().path, it.value().index, 48);
    }
    // TC icon pack by default (release builds embed it via tcicons.qrc);
    // unmapped ids keep the drawn glyphs below.
    if (icon.isNull())
    {
        icon = packIconForAction(id);
    }
    if (icon.isNull())
    {
        icon = iconForActionId(id);
    }

    std::lock_guard lock(actionIconCacheMutex());
    resolvedIconCache().insert(id, icon);
    return icon;
}

void invalidateActionIconCaches()
{
    std::lock_guard lock(actionIconCacheMutex());
    resolvedIconCache().clear();
    packIconCache().clear();
    OverridesCache& cache = overridesCache();
    cache.loaded = false;
    cache.raw.clear();
    cache.overrides.clear();
}

} // namespace fc::actionIcons
