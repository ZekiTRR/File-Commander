#pragma once

#include <QFont>
#include <QFontMetrics>
#include <QStyledItemDelegate>

#include <optional>

namespace fc {

class IconService;

// Paints rows directly: no per-cell widgets, only text/icons through QPainter.
// The icon is fetched from IconService with the widget's device pixel ratio,
// so it stays sharp on 125%/150%/200% displays.
class FileItemDelegate final : public QStyledItemDelegate
{
public:
    explicit FileItemDelegate(IconService* icons, QObject* parent = nullptr);

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;

private:
    // PERF: the row font is the same for almost every cell, so keeping the
    // QFontMetrics (and the one-point-smaller variant used by Tile mode) of
    // the last painted font avoids building QFontMetricsPrivate per cell.
    // Rebuilt whenever the effective font changes (font zoom, appearance
    // overrides, per-item FontRole).
    struct MetricsCache
    {
        QFont font;
        QFont smallFont;
        std::optional<QFontMetrics> metrics;
        std::optional<QFontMetrics> smallMetrics;
    };
    void ensureMetrics(const QFont& font) const;

    // IconService outlives the delegate: it is owned by MainWindow and created
    // before the panels/views that own delegates.
    IconService* m_icons = nullptr;
    mutable MetricsCache m_metricsCache;
};

} // namespace fc
