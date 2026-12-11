#include "fcui/FileItemDelegate.h"

#include "fcui/FileTableModel.h"
#include "fcui/IconService.h"

#include <QApplication>
#include <QAbstractItemView>
#include <QPainter>
#include <QStyle>

namespace fc {

FileItemDelegate::FileItemDelegate(IconService* icons, QObject* parent)
    : QStyledItemDelegate(parent)
    , m_icons(icons)
{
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

    if (index.column() == FileTableModel::NameColumn && m_icons != nullptr)
    {
        const auto* model = qobject_cast<const FileTableModel*>(index.model());
        const Entry* entry = model != nullptr ? model->entryAt(index) : nullptr;
        if (model != nullptr && entry != nullptr)
        {
            const QRect iconRect = style->subElementRect(QStyle::SE_ItemViewItemDecoration, &opt, widget);
            const qreal dpr = widget != nullptr ? widget->devicePixelRatioF() : 1.0;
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
            const bool thumbnailMode = widget != nullptr && widget->property("thumbnailMode").toBool();
            const QPixmap icon =
                thumbnailMode
                    ? m_icons->thumbnailFor(model->directory(), model->nameView(index), logicalSize, dpr)
                    : m_icons->iconFor(
                          model->directory(), model->nameView(index), entry->isDirectory(), logicalSize, dpr);
            if (!icon.isNull())
            {
                const QSizeF logical = icon.deviceIndependentSize();
                const QPointF position(iconRect.x() + (iconRect.width() - logical.width()) / 2.0,
                                       iconRect.y() + (iconRect.height() - logical.height()) / 2.0);
                painter->drawPixmap(position, icon);
            }
        }
    }

    if (text.isEmpty())
    {
        return;
    }
    // Inset the text so adjacent columns do not visually merge: right-aligned
    // values (Size) would otherwise end flush at the border where the next
    // column's left-aligned text begins.
    const QRect textRect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, widget).adjusted(6, 0, -6, 0);
    if (textRect.isEmpty())
    {
        return;
    }

    painter->save();
    painter->setFont(opt.font);
    const bool selected = (opt.state & QStyle::State_Selected) != 0;
    painter->setPen(opt.palette.color(selected ? QPalette::HighlightedText : QPalette::Text));

    const QFontMetrics metrics(opt.font);
    const Qt::TextElideMode elideMode =
        index.column() == FileTableModel::NameColumn ? Qt::ElideMiddle : Qt::ElideRight;
    const QString elided = metrics.elidedText(text, elideMode, textRect.width());
    const auto alignment = static_cast<Qt::Alignment>(index.data(Qt::TextAlignmentRole).toInt());

    painter->drawText(textRect, static_cast<int>(alignment | Qt::AlignVCenter), elided);
    painter->restore();
}

} // namespace fc
