#include "fcui/FileItemDelegate.h"

#include "fcui/FileTableModel.h"
#include "fcui/IconService.h"

#include <QApplication>
#include <QAbstractItemView>
#include <QListView>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QStyle>

#include <algorithm>
#include <cstdint>

namespace fc {
namespace {

// Mirrors PanelWidget::ViewMode values that need custom list painting
// (the list view carries the mode in its "fcViewKind" property).
constexpr int tilesViewKind = 4;
constexpr int galleryViewKind = 5;
constexpr int compactViewKind = 6;

// Cloud placeholder bits (FILE_ATTRIBUTE_*), from Entry::attributes: the
// entry is not fully local and is recalled from the cloud on open/access,
// or is marked offline. Mirrored here so the UI layer needs no windows.h.
constexpr std::uint32_t cloudRecallOnDataAccessAttribute = 0x00400000u; // FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
constexpr std::uint32_t cloudRecallOnOpenAttribute = 0x00040000u;       // FILE_ATTRIBUTE_RECALL_ON_OPEN
constexpr std::uint32_t cloudOfflineAttribute = 0x00001000u;            // FILE_ATTRIBUTE_OFFLINE

// Badge anchored to the top-right corner of the item icon: a small blue
// cloud for on-demand (recall) placeholders, a red circled cross when the
// entry is also offline. Painted with plain shapes -- no image assets.
void drawCloudBadge(QPainter* painter, const QRect& iconRect, std::uint32_t attributes)
{
    const bool offline = (attributes & cloudOfflineAttribute) != 0;
    const bool cloudPlaceholder =
        (attributes & (cloudRecallOnDataAccessAttribute | cloudRecallOnOpenAttribute)) != 0;
    if ((!offline && !cloudPlaceholder) || iconRect.isEmpty())
    {
        return;
    }
    const int badgeSize = std::clamp(iconRect.width() / 3, 10, 18);
    const QRect rect(iconRect.right() - badgeSize + 2, iconRect.y() - 2, badgeSize, badgeSize);
    painter->save();
    if (offline)
    {
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(0xC0, 0x39, 0x2B));
        painter->drawEllipse(rect);
        const int inset = std::max(2, rect.width() / 4);
        const qreal penWidth = std::max(1.0, rect.width() / 8.0);
        painter->setPen(QPen(Qt::white, penWidth));
        painter->drawLine(rect.topLeft() + QPoint(inset, inset), rect.bottomRight() - QPoint(inset, inset));
        painter->drawLine(rect.topRight() + QPoint(-inset, inset), rect.bottomLeft() + QPoint(inset, -inset));
    }
    else
    {
        QPainterPath cloud;
        const qreal x = rect.x();
        const qreal y = rect.y();
        const qreal w = rect.width();
        const qreal h = rect.height();
        cloud.addEllipse(QRectF(x + w * 0.06, y + h * 0.42, w * 0.88, h * 0.48));
        cloud.addEllipse(QRectF(x + w * 0.16, y + h * 0.20, w * 0.44, h * 0.52));
        cloud.addEllipse(QRectF(x + w * 0.46, y + h * 0.10, w * 0.40, h * 0.58));
        painter->setPen(QPen(QColor(0x1B, 0x5F, 0x9E)));
        painter->setBrush(QColor(0x2B, 0x88, 0xD8));
        painter->drawPath(cloud);
    }
    painter->restore();
}

QColor foregroundColor(const QStyleOptionViewItem& opt, const QModelIndex& index, bool selected)
{
    if (selected)
    {
        return opt.palette.color(QPalette::HighlightedText);
    }
    const QVariant foreground = index.data(Qt::ForegroundRole);
    if (foreground.isValid() && foreground.canConvert<QBrush>())
    {
        const QBrush brush = foreground.value<QBrush>();
        if (brush.style() != Qt::NoBrush)
        {
            return brush.color();
        }
    }
    return opt.palette.color(QPalette::Text);
}

} // namespace

FileItemDelegate::FileItemDelegate(IconService* icons, QObject* parent)
    : QStyledItemDelegate(parent)
    , m_icons(icons)
{
}

QSize FileItemDelegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    // In the custom-painted list modes the view must hand us full grid-cell
    // rects; otherwise QListView derives item rects from the default
    // text-based sizeHint and Tiles/Compact text gets truncated.
    if (const QWidget* widget = option.widget)
    {
        const int viewKind = widget->property("fcViewKind").toInt();
        if (viewKind == tilesViewKind || viewKind == galleryViewKind || viewKind == compactViewKind)
        {
            if (const auto* listView = qobject_cast<const QListView*>(widget))
            {
                const QSize grid = listView->gridSize();
                if (grid.isValid() && !grid.isEmpty())
                {
                    return grid;
                }
            }
        }
    }
    return QStyledItemDelegate::sizeHint(option, index);
}

void FileItemDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    QStyleOptionViewItem opt = option;
    initStyleOption(&opt, index);

    const QWidget* widget = opt.widget;
    QStyle* style = widget != nullptr ? widget->style() : QApplication::style();

    // Let the style paint background, selection and focus; the icon and text
    // are painted here so nothing is allocated per cell.
    const QString text = opt.text;
    opt.text.clear();
    opt.icon = QIcon();
    style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, widget);

    const int viewKind = widget != nullptr ? widget->property("fcViewKind").toInt() : 0;
    const bool customListMode =
        index.column() == FileTableModel::NameColumn
        && (viewKind == tilesViewKind || viewKind == galleryViewKind || viewKind == compactViewKind);

    const auto* model = qobject_cast<const FileTableModel*>(index.model());
    const Entry* entry = (model != nullptr && index.column() == FileTableModel::NameColumn)
                             ? model->entryAt(index)
                             : nullptr;
    // Raw FILE_ATTRIBUTE_* bits for the cloud badge: the model role wins,
    // with the snapshot entry (already handed to this delegate for the
    // Name column) as fallback.
    std::uint32_t entryAttributes = 0;
    if (index.column() == FileTableModel::NameColumn)
    {
        const QVariant roleAttributes = index.data(FileTableModel::AttributesRole);
        if (roleAttributes.isValid())
        {
            entryAttributes = roleAttributes.toUInt();
        }
        else if (entry != nullptr)
        {
            entryAttributes = entry->attributes;
        }
    }

    // Fetches the icon/thumbnail pixmap for this cell at the requested
    // logical size, or a null pixmap when unavailable.
    const auto fetchIcon = [this, model, entry, &opt, &index, widget, style](int logicalSize) {
        if (m_icons == nullptr || model == nullptr || entry == nullptr)
        {
            return QPixmap{};
        }
        const qreal dpr = widget != nullptr ? widget->devicePixelRatioF() : 1.0;
        const bool thumbnailMode = widget != nullptr && widget->property("thumbnailMode").toBool();
        if (thumbnailMode)
        {
            const QPixmap thumb =
                m_icons->thumbnailFor(model->directory(), model->nameView(index), logicalSize, dpr);
            if (!thumb.isNull())
            {
                return thumb;
            }
            // No cached thumbnail (yet): show the regular file icon now; the
            // thumbnail replaces it once loaded (iconReady repaints).
        }
        return m_icons->iconFor(model->directory(), model->nameView(index), entry->isDirectory(), logicalSize,
                                dpr);
    };

    const bool selected = (opt.state & QStyle::State_Selected) != 0;
    const QColor textColor = foregroundColor(opt, index, selected);

    if (customListMode && entry != nullptr)
    {
        const QRect rect = opt.rect;
        const int requestedSize = opt.decorationSize.isValid() && !opt.decorationSize.isEmpty()
                                       ? opt.decorationSize.width()
                                       : style->pixelMetric(QStyle::PM_SmallIconSize, nullptr, widget);
        const QPixmap icon = fetchIcon(requestedSize);
        const QFontMetrics metrics(opt.font);
        const QString nameText = index.data(Qt::DisplayRole).toString();
        const auto siblingText = [&index](int column) {
            return index.sibling(index.row(), column).data(Qt::DisplayRole).toString();
        };

        painter->save();
        painter->setPen(textColor);
        if (viewKind == tilesViewKind)
        {
            const int iconBox = std::min(requestedSize, std::max(16, rect.height() - 12));
            const QRect iconRect(rect.x() + 8, rect.center().y() - iconBox / 2, iconBox, iconBox);
            if (!icon.isNull())
            {
                painter->drawPixmap(iconRect, icon, QRectF(icon.rect()));
            }
            drawCloudBadge(painter, iconRect, entryAttributes);
            const int textX = rect.x() + 8 + iconBox + 8;
            const QRect textRect(textX, rect.y() + 4, std::max(0, rect.right() - textX - 4), rect.height() - 8);
            QFont smallFont = opt.font;
            if (smallFont.pointSize() > 7)
            {
                smallFont.setPointSize(smallFont.pointSize() - 1);
            }
            const QFontMetrics smallMetrics(smallFont);
            const int lineHeight = std::max(metrics.height(), smallMetrics.height());
            const int blockHeight = lineHeight * 3;
            int y = rect.center().y() - blockHeight / 2 + metrics.ascent();
            painter->setFont(opt.font);
            painter->drawText(QPoint(textX, y),
                              metrics.elidedText(nameText, Qt::ElideRight, textRect.width()));
            y += lineHeight;
            painter->setFont(smallFont);
            painter->setPen(opt.palette.color(QPalette::PlaceholderText));
            const QString details =
                siblingText(FileTableModel::SizeColumn) + QStringLiteral("  ·  ")
                + siblingText(FileTableModel::TypeColumn);
            painter->drawText(QPoint(textX, y), smallMetrics.elidedText(details, Qt::ElideRight, textRect.width()));
            y += lineHeight;
            painter->drawText(QPoint(textX, y),
                              smallMetrics.elidedText(siblingText(FileTableModel::ModifiedColumn),
                                                      Qt::ElideRight, textRect.width()));
        }
        else if (viewKind == galleryViewKind)
        {
            const int iconBox = std::min({requestedSize, rect.width() - 12, rect.height() - 44});
            const QRect iconRect(rect.center().x() - iconBox / 2, rect.y() + 6, iconBox, iconBox);
            if (!icon.isNull())
            {
                painter->drawPixmap(iconRect, icon, QRectF(icon.rect()));
            }
            drawCloudBadge(painter, iconRect, entryAttributes);
            const QRect labelRect(rect.x() + 4, rect.bottom() - 40, rect.width() - 8, 36);
            painter->setFont(opt.font);
            // Basic two-line wrap: fill line 1 by words, remainder (elided) on line 2.
            const QStringList words = nameText.split(u' ');
            QString firstLine;
            int consumed = 0;
            for (const QString& word : words)
            {
                const QString candidate = firstLine.isEmpty() ? word : firstLine + u' ' + word;
                if (metrics.horizontalAdvance(candidate) > labelRect.width() && !firstLine.isEmpty())
                {
                    break;
                }
                firstLine = candidate;
                ++consumed;
            }
            const QString rest = words.mid(consumed).join(u' ');
            const QString firstShown = metrics.elidedText(firstLine, Qt::ElideRight, labelRect.width());
            painter->drawText(QRect(labelRect.x(), labelRect.y(), labelRect.width(), metrics.height()),
                              Qt::AlignHCenter | Qt::AlignTop, firstShown);
            if (!rest.isEmpty())
            {
                painter->drawText(
                    QRect(labelRect.x(), labelRect.y() + metrics.height(), labelRect.width(), metrics.height()),
                    Qt::AlignHCenter | Qt::AlignTop, metrics.elidedText(rest, Qt::ElideRight, labelRect.width()));
            }
        }
        else // compactViewKind
        {
            const int iconBox = std::min(requestedSize, std::max(16, rect.height() - 4));
            const QRect iconRect(rect.x() + 4, rect.center().y() - iconBox / 2, iconBox, iconBox);
            if (!icon.isNull())
            {
                painter->drawPixmap(iconRect, icon, QRectF(icon.rect()));
            }
            drawCloudBadge(painter, iconRect, entryAttributes);
            const int textX = rect.x() + 4 + iconBox + 6;
            const QRect textRect(textX, rect.y(), std::max(0, rect.right() - textX - 6), rect.height());
            painter->setFont(opt.font);
            painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter,
                              metrics.elidedText(nameText, Qt::ElideRight, textRect.width()));
        }
        painter->restore();
        return;
    }

    if (index.column() == FileTableModel::NameColumn && m_icons != nullptr && entry != nullptr)
    {
        const QRect iconRect = style->subElementRect(QStyle::SE_ItemViewItemDecoration, &opt, widget);
        const int styleSize = style->pixelMetric(QStyle::PM_SmallIconSize, nullptr, widget);
        int logicalSize = styleSize;
        if (opt.decorationSize.isValid() && !opt.decorationSize.isEmpty())
        {
            logicalSize = opt.decorationSize.width();
        }
        else if (const auto* itemView = qobject_cast<const QAbstractItemView*>(widget))
        {
            if (itemView->iconSize().width() > 0)
            {
                logicalSize = itemView->iconSize().width();
            }
        }
        const QPixmap icon = fetchIcon(logicalSize);
        if (!icon.isNull())
        {
            const QSizeF logical = icon.deviceIndependentSize();
            const QPointF position(iconRect.x() + (iconRect.width() - logical.width()) / 2.0,
                                   iconRect.y() + (iconRect.height() - logical.height()) / 2.0);
            painter->drawPixmap(position, icon);
        }
        drawCloudBadge(painter, iconRect, entryAttributes);
    }

    if (text.isEmpty())
    {
        return;
    }
    // Inset the text so adjacent columns do not visually merge: right-aligned
    // values (Size) would otherwise end flush at the border where the next
    // column's left-aligned text begins.
    const QRect textRect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, widget).adjusted(8, 0, -8, 0);
    if (textRect.isEmpty())
    {
        return;
    }

    painter->save();
    painter->setFont(opt.font);
    painter->setPen(textColor);

    const QFontMetrics metrics(opt.font);
    const Qt::TextElideMode elideMode =
        index.column() == FileTableModel::NameColumn ? Qt::ElideMiddle : Qt::ElideRight;
    const QString elided = metrics.elidedText(text, elideMode, textRect.width());
    const auto alignment = static_cast<Qt::Alignment>(index.data(Qt::TextAlignmentRole).toInt());

    painter->drawText(textRect, static_cast<int>(alignment | Qt::AlignVCenter), elided);
    painter->restore();
}

} // namespace fc
