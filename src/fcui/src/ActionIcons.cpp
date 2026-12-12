#include "fcui/ActionIcons.h"

#include "fccore/Settings.h"
#include "fcwin/IconLibrary.h"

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

namespace fc::actionIcons {
namespace {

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
    return QColor(QStringLiteral("#2f7fd0"));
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
    // Folded corner (top-right) and two text lines.
    const QPointF foldTop(rect.right() - 6, rect.top());
    const QPointF foldBottom(rect.right(), rect.top() + 6);
    painter.drawLine(foldTop, foldBottom);
    painter.drawLine(foldTop, QPointF(rect.right() - 6, rect.top() + 6));
    const qreal textX = rect.left() + 4;
    const qreal textRight = rect.right() - 4;
    painter.drawLine(QPointF(textX, rect.top() + rect.height() * 0.45), QPointF(textRight, rect.top() + rect.height() * 0.45));
    painter.drawLine(QPointF(textX, rect.top() + rect.height() * 0.62),
                     QPointF(textRight - 4, rect.top() + rect.height() * 0.62));
}

} // namespace

QIcon iconForActionId(const QString& id)
{
    if (id == QStringLiteral("back"))
    {
        return makeIcon([](QPainter& p) {
            p.drawLine(QPointF(37, 24), QPointF(14, 24));
            drawArrowHead(p, QPointF(13, 24), QPointF(24, 13), QPointF(24, 35));
        });
    }
    if (id == QStringLiteral("forward"))
    {
        return makeIcon([](QPainter& p) {
            p.drawLine(QPointF(11, 24), QPointF(34, 24));
            drawArrowHead(p, QPointF(35, 24), QPointF(24, 13), QPointF(24, 35));
        });
    }
    if (id == QStringLiteral("up"))
    {
        return makeIcon([](QPainter& p) {
            p.drawLine(QPointF(24, 37), QPointF(24, 14));
            drawArrowHead(p, QPointF(24, 13), QPointF(13, 24), QPointF(35, 24));
        });
    }
    if (id == QStringLiteral("refresh"))
    {
        return makeIcon([](QPainter& p) {
            p.drawArc(QRectF(13, 13, 22, 22), 55 * 16, 275 * 16);
            drawArrowHead(p, QPointF(31, 13), QPointF(22, 9), QPointF(27, 22));
        });
    }
    if (id == QStringLiteral("copy"))
    {
        // Copy to the other panel: document, right arrow, second document.
        return makeIcon([](QPainter& p) {
            drawDoc(p, QRectF(7, 13, 17, 24), false);
            drawDoc(p, QRectF(29, 11, 13, 26), true);
            p.save();
            p.setPen(QPen(accentColor(), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(15, 31), QPointF(33, 31));
            drawArrowHead(p, QPointF(34, 31), QPointF(27, 25), QPointF(27, 37));
            p.restore();
        });
    }
    if (id == QStringLiteral("copyMultiple"))
    {
        // One document fanning out to two documents with arrows.
        return makeIcon([](QPainter& p) {
            drawDoc(p, QRectF(5, 15, 15, 22), false);
            drawDoc(p, QRectF(31, 7, 12, 16), true);
            drawDoc(p, QRectF(31, 27, 12, 16), true);
            p.save();
            p.setPen(QPen(accentColor(), 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(21, 22), QPointF(29, 15));
            drawArrowHead(p, QPointF(30, 14), QPointF(25, 14), QPointF(29, 19));
            p.drawLine(QPointF(21, 30), QPointF(29, 34));
            drawArrowHead(p, QPointF(30, 35), QPointF(25, 31), QPointF(29, 39));
            p.restore();
        });
    }
    if (id == QStringLiteral("move"))
    {
        return makeIcon([](QPainter& p) {
            QPainterPath folder;
            folder.moveTo(8, 15);
            folder.lineTo(19, 15);
            folder.lineTo(23, 20);
            folder.lineTo(40, 20);
            folder.lineTo(40, 37);
            folder.lineTo(8, 37);
            folder.closeSubpath();
            p.drawPath(folder);
            p.save();
            p.setPen(QPen(accentColor(), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(15, 29), QPointF(33, 29));
            drawArrowHead(p, QPointF(34, 29), QPointF(27, 23), QPointF(27, 35));
            p.restore();
        });
    }
    if (id == QStringLiteral("delete"))
    {
        return makeIcon([](QPainter& p) {
            p.drawLine(QPointF(11, 16), QPointF(37, 16));
            QPainterPath handle;
            handle.moveTo(20, 16);
            handle.lineTo(20, 11);
            handle.lineTo(28, 11);
            handle.lineTo(28, 16);
            p.drawPath(handle);
            QPainterPath bin;
            bin.moveTo(15, 19);
            bin.lineTo(33, 19);
            bin.lineTo(31, 39);
            bin.lineTo(17, 39);
            bin.closeSubpath();
            p.drawPath(bin);
            p.drawLine(QPointF(21, 24), QPointF(21.5, 34));
            p.drawLine(QPointF(27, 24), QPointF(26.5, 34));
        });
    }
    if (id == QStringLiteral("view"))
    {
        return makeIcon([](QPainter& p) {
            QPainterPath eye;
            eye.moveTo(6, 24);
            eye.quadTo(QPointF(15, 11), QPointF(24, 11));
            eye.quadTo(QPointF(33, 11), QPointF(42, 24));
            eye.quadTo(QPointF(33, 37), QPointF(24, 37));
            eye.quadTo(QPointF(15, 37), QPointF(6, 24));
            p.drawPath(eye);
            p.drawEllipse(QPointF(24, 24), 6.5, 6.5);
            p.save();
            p.setBrush(accentColor());
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPointF(24, 24), 2.6, 2.6);
            p.restore();
        });
    }
    if (id == QStringLiteral("settings"))
    {
        return makeIcon([](QPainter& p) {
            p.drawEllipse(QPointF(24, 24), 11, 11);
            p.drawEllipse(QPointF(24, 24), 4.5, 4.5);
            for (int i = 0; i < 8; ++i)
            {
                const double angle = i * 3.141592653589793 / 4.0;
                const QPointF inner(24 + 11 * std::cos(angle), 24 + 11 * std::sin(angle));
                const QPointF outer(24 + 16.5 * std::cos(angle), 24 + 16.5 * std::sin(angle));
                p.drawLine(inner, outer);
            }
        });
    }
    if (id == QStringLiteral("duplicate"))
    {
        return makeIcon([](QPainter& p) {
            drawDoc(p, QRectF(19, 7, 20, 27), false);
            drawDoc(p, QRectF(8, 14, 20, 27), true);
        });
    }
    if (id == QStringLiteral("copyfiles"))
    {
        return makeIcon([](QPainter& p) {
            p.drawRoundedRect(QRectF(14, 11, 20, 28), 3, 3);
            p.save();
            p.setBrush(inkColor());
            p.drawRoundedRect(QRectF(20, 6, 8, 7), 2, 2);
            p.restore();
            p.drawLine(QPointF(19, 22), QPointF(29, 22));
            p.drawLine(QPointF(19, 28), QPointF(26, 28));
        });
    }
    if (id == QStringLiteral("cutfiles"))
    {
        return makeIcon([](QPainter& p) {
            p.drawEllipse(QPointF(14, 35), 5, 5);
            p.drawEllipse(QPointF(34, 35), 5, 5);
            p.drawLine(QPointF(17.5, 31), QPointF(36, 12));
            p.drawLine(QPointF(30.5, 31), QPointF(12, 12));
            p.save();
            p.setBrush(inkColor());
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPointF(24, 22), 2.2, 2.2);
            p.restore();
        });
    }
    if (id == QStringLiteral("pastefiles"))
    {
        return makeIcon([](QPainter& p) {
            p.drawRoundedRect(QRectF(14, 11, 20, 28), 3, 3);
            p.save();
            p.setBrush(inkColor());
            p.drawRoundedRect(QRectF(20, 6, 8, 7), 2, 2);
            p.setPen(QPen(accentColor(), 2.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawLine(QPointF(24, 17), QPointF(24, 31));
            drawArrowHead(p, QPointF(24, 32), QPointF(19, 26), QPointF(29, 26));
            p.restore();
        });
    }
    if (id == QStringLiteral("attributes"))
    {
        return makeIcon([](QPainter& p) {
            const auto slider = [&p](qreal y, qreal knobX) {
                p.drawLine(QPointF(10, y), QPointF(38, y));
                p.save();
                p.setBrush(baseColor());
                p.drawEllipse(QPointF(knobX, y), 3.8, 3.8);
                p.restore();
            };
            slider(15, 29);
            slider(24, 19);
            slider(33, 31);
        });
    }
    if (id == QStringLiteral("runas"))
    {
        return makeIcon([](QPainter& p) {
            QPainterPath shield;
            shield.moveTo(24, 7);
            shield.lineTo(38, 12);
            shield.lineTo(38, 24);
            shield.quadTo(QPointF(38, 34), QPointF(24, 42));
            shield.quadTo(QPointF(10, 34), QPointF(10, 24));
            shield.lineTo(10, 12);
            shield.closeSubpath();
            p.drawPath(shield);
            p.save();
            p.setPen(QPen(accentColor(), 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            QPainterPath check;
            check.moveTo(17, 24);
            check.lineTo(22, 30);
            check.lineTo(32, 18);
            p.drawPath(check);
            p.restore();
        });
    }
    if (id == QStringLiteral("shortcut"))
    {
        return makeIcon([](QPainter& p) {
            p.save();
            p.translate(24, 24);
            p.rotate(-45);
            p.drawRoundedRect(QRectF(-18, -6.5, 20, 13), 6.5, 6.5);
            p.save();
            p.setBrush(baseColor());
            p.setPen(Qt::NoPen);
            p.drawRoundedRect(QRectF(-2, -6.5, 20, 13), 6.5, 6.5);
            p.restore();
            p.drawRoundedRect(QRectF(-2, -6.5, 20, 13), 6.5, 6.5);
            p.restore();
        });
    }
    return {};
}

IconOverrides loadIconOverrides()
{
    IconOverrides overrides;
    const QString text = Settings::instance().value(QStringLiteral("actions/iconOverridesV1")).toString();
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8());
    if (!document.isObject())
    {
        return overrides;
    }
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
    return overrides;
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
}

QIcon resolvedActionIcon(const QString& id)
{
    const IconOverrides overrides = loadIconOverrides();
    const auto it = overrides.find(id);
    if (it != overrides.cend() && !it.value().path.isEmpty())
    {
        const QIcon icon = win::loadLibraryIcon(it.value().path, it.value().index, 48);
        if (!icon.isNull())
        {
            return icon;
        }
    }
    return iconForActionId(id);
}

} // namespace fc::actionIcons
