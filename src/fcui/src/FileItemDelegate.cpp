#include "fcui/FileItemDelegate.h"

#include "AppearanceRuntime.h"
#include "fcui/ActionIcons.h"
#include "fcui/FileTableModel.h"
#include "fcui/IconService.h"

#include <QApplication>
#include <QAbstractItemView>
#include <QListView>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmapCache>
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

// Total Commander's own parent-directory glyph (WCMICONS idx015,
// cm_GoToParent) for the synthetic ".." row, via the shared action-icon
// resolution (TC pack by default). Cached: resolving re-reads the user
// icon overrides on every call.
const QIcon& upRowIcon()
{
    static const QIcon icon = actionIcons::resolvedActionIcon(QStringLiteral("up"));
    return icon;
}

// upRowIcon().pixmap() renders the glyph for the requested size/DPR on every
// paint of the ".." row. Cache the rendered pixmap in Qt's global pixmap
// cache: it is bounded, and ThemeManager clears it on theme changes, so the
// glyph still refreshes with the rest of the icon set (same key scheme as
// IconResolver's rendered icons).
QPixmap upRowPixmap(int logicalSize, qreal dpr)
{
    const QString key = QStringLiteral("icon:fcUpRow:%1:%2")
                            .arg(logicalSize)
                            .arg(qRound64(dpr * 1000.0));
    QPixmap pixmap;
    if (QPixmapCache::find(key, &pixmap))
    {
        return pixmap;
    }
    pixmap = upRowIcon().pixmap(QSize(logicalSize, logicalSize), dpr);
    if (!pixmap.isNull())
    {
        QPixmapCache::insert(key, pixmap);
    }
    return pixmap;
}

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

// The foreground brush is already folded into opt.palette by
// initStyleOption() (Qt::ForegroundRole), so this never re-requests the role
// from the model - the delegate used to ask for it twice per cell.
QColor foregroundColor(const QStyleOptionViewItem& opt, bool selected)
{
    return selected ? opt.palette.color(QPalette::HighlightedText) : opt.palette.color(QPalette::Text);
}

} // namespace

FileItemDelegate::FileItemDelegate(IconService* icons, QObject* parent)
    : QStyledItemDelegate(parent)
    , m_icons(icons)
{
}

void FileItemDelegate::ensureMetrics(const QFont& font) const
{
    if (m_metricsCache.metrics.has_value() && m_metricsCache.font == font)
    {
        return;
    }
    m_metricsCache.font = font;
    m_metricsCache.metrics.emplace(font);
    QFont small = font;
    if (small.pointSize() > 7)
    {
        small.setPointSize(small.pointSize() - 1);
    }
    m_metricsCache.smallFont = small;
    m_metricsCache.smallMetrics.emplace(small);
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

    // Inactive panel: mute only the default selection colors
    // (mostly base color blended toward highlight, plain text color), so
    // the eye lands on the active panel first. The panel sets the
    // "fcPanelActive" property on its views (PanelWidget::setPanelActive);
    // an absent property means active (dialogs and other hosts).
    const QVariant activeProperty = widget != nullptr ? widget->property("fcPanelActive") : QVariant();
    const bool panelActive = !activeProperty.isValid() || activeProperty.toBool();
    const bool selected = (opt.state & QStyle::State_Selected) != 0;
    if (selected)
    {
        const QColor background =
            fcappearance::customColor(QStringLiteral("panels"), QStringLiteral("MarkedBackground"), {});
        const QColor foreground =
            fcappearance::customColor(QStringLiteral("panels"), QStringLiteral("MarkedFile"), {});
        if (background.isValid())
        {
            opt.palette.setColor(QPalette::Highlight, background);
        }
        else if (!panelActive)
        {
            const QColor highlight = opt.palette.color(QPalette::Highlight);
            const QColor base = opt.palette.color(QPalette::Base);
            const auto blend = [](int hi, int ba) { return (hi * 35 + ba * 65) / 100; };
            opt.palette.setColor(QPalette::Highlight,
                                 QColor(blend(highlight.red(), base.red()), blend(highlight.green(), base.green()),
                                        blend(highlight.blue(), base.blue())));
        }
        if (foreground.isValid())
        {
            opt.palette.setColor(QPalette::HighlightedText, foreground);
        }
        else if (!panelActive)
        {
            opt.palette.setColor(QPalette::HighlightedText, opt.palette.color(QPalette::Text));
        }
    }

    // Let the style paint background, selection and focus; the icon and text
    // are painted here so nothing is allocated per cell. The text is moved
    // out of the option (swap leaves opt.text empty for the style) instead of
    // copied + cleared.
    QString text;
    text.swap(opt.text);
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
    // Synthetic ".." row: no snapshot entry, but it still gets an icon
    // (Total Commander's parent arrow, see upRowIcon()).
    const bool isUpRow = model != nullptr && index.column() == FileTableModel::NameColumn
        && model->isUpRow(index.row());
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
    const auto fetchIcon = [this, model, entry, isUpRow, &index, widget](int logicalSize) {
        const qreal dpr = widget != nullptr ? widget->devicePixelRatioF() : 1.0;
        if (isUpRow)
        {
            return upRowPixmap(logicalSize, dpr);
        }
        if (m_icons == nullptr || model == nullptr || entry == nullptr)
        {
            return QPixmap{};
        }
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

    const QColor textColor = foregroundColor(opt, selected);

    // Cursor bar on the active panel: the current row stays visible even
    // when unmarked (after a folder opens, the cursor sits on the first
    // file with nothing selected). Painted over the style background,
    // under the icon/text below; skipped in custom list modes and on
    // the inactive panel (TC keeps its cursor invisible there).
    if (panelActive && !selected && !customListMode && widget != nullptr)
    {
        if (const auto* view = qobject_cast<const QAbstractItemView*>(widget))
        {
            const QModelIndex current = view->currentIndex();
            if (current.isValid() && current.model() == index.model() && current.row() == index.row())
            {
                const QColor highlight = opt.palette.color(QPalette::Highlight);
                const QColor base = opt.palette.color(QPalette::Base);
                const auto blend = [](int hi, int ba) { return (hi * 30 + ba * 70) / 100; };
                painter->fillRect(opt.rect,
                                  QColor(blend(highlight.red(), base.red()),
                                         blend(highlight.green(), base.green()),
                                         blend(highlight.blue(), base.blue())));
            }
        }
    }

    if (customListMode && (entry != nullptr || isUpRow))
    {
        const QRect rect = opt.rect;
        const int requestedSize = opt.decorationSize.isValid() && !opt.decorationSize.isEmpty()
                                       ? opt.decorationSize.width()
                                       : style->pixelMetric(QStyle::PM_SmallIconSize, nullptr, widget);
        const QPixmap icon = fetchIcon(requestedSize);
        ensureMetrics(opt.font);
        const QFontMetrics& metrics = *m_metricsCache.metrics;
        // opt.text already carries the Name column's DisplayRole text.
        const QString& nameText = text;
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
            const QFont& smallFont = m_metricsCache.smallFont;
            const QFontMetrics& smallMetrics = *m_metricsCache.smallMetrics;
            const int lineHeight = std::max(metrics.height(), smallMetrics.height());
            const int blockHeight = lineHeight * 3;
            int y = rect.center().y() - blockHeight / 2 + metrics.ascent();
            painter->setFont(opt.font);
            painter->drawText(QPoint(textX, y),
                              metrics.elidedText(nameText, Qt::ElideRight, textRect.width()));
            y += lineHeight;
            painter->setFont(smallFont);
            const QColor secondary = opt.palette.color(QPalette::PlaceholderText);
            painter->setPen(selected ? secondary : fcappearance::customColor(
                QStringLiteral("panels"), QStringLiteral("SecondaryText"), secondary));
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

    if (index.column() == FileTableModel::NameColumn && (entry != nullptr || isUpRow)
        && (m_icons != nullptr || isUpRow))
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

    ensureMetrics(opt.font);
    const QFontMetrics& metrics = *m_metricsCache.metrics;

    // TC date cell: date at the left edge, time right-aligned.
    if (index.column() == FileTableModel::ModifiedColumn)
    {
        // Equivalent to split(u' ') with exactly two parts, without building
        // a QStringList per cell: the text must contain exactly one space.
        const qsizetype space = text.indexOf(u' ');
        if (space >= 0 && space == text.lastIndexOf(u' '))
        {
            painter->drawText(textRect, static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter), text.left(space));
            painter->drawText(textRect, static_cast<int>(Qt::AlignRight | Qt::AlignVCenter), text.mid(space + 1));
            painter->restore();
            return;
        }
    }

    // TC aligned extension inside the Name cell: base name left (elided
    // right), extension without dot at the right edge. Directories, "..",
    // dotfiles and narrow cells fall through to the combined rendering.
    if (index.column() == FileTableModel::NameColumn && entry != nullptr && !entry->isDirectory()
        && model != nullptr)
    {
        const QString baseName = model->nameView(index).toString();
        const int dot = baseName.lastIndexOf(u'.');
        if (dot > 0 && dot + 1 < baseName.size() && baseName.size() <= text.size())
        {
            const QString namePart = baseName.left(dot);
            const QString extPart = baseName.mid(dot + 1);
            const QString suffix = text.mid(baseName.size()); // tag annotations
            const int extWidth = metrics.horizontalAdvance(extPart);
            constexpr int gap = 8;
            if (extWidth > 0 && textRect.width() > extWidth + gap + 24)
            {
                const int nameAvail = textRect.width() - extWidth - gap;
                painter->drawText(QRect(textRect.x(), textRect.y(), nameAvail, textRect.height()),
                                  static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter),
                                  metrics.elidedText(namePart + suffix, Qt::ElideRight, nameAvail));
                painter->drawText(QRect(textRect.right() - extWidth, textRect.y(), extWidth, textRect.height()),
                                  static_cast<int>(Qt::AlignRight | Qt::AlignVCenter), extPart);
                painter->restore();
                return;
            }
        }
    }

    const Qt::TextElideMode elideMode =
        index.column() == FileTableModel::NameColumn ? Qt::ElideMiddle : Qt::ElideRight;
    const QString elided = metrics.elidedText(text, elideMode, textRect.width());
    const auto alignment = static_cast<Qt::Alignment>(index.data(Qt::TextAlignmentRole).toInt());

    painter->drawText(textRect, static_cast<int>(alignment | Qt::AlignVCenter), elided);
    painter->restore();
}

} // namespace fc
