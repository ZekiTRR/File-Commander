#pragma once

#include <QStyledItemDelegate>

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
    // IconService outlives the delegate: it is owned by MainWindow and created
    // before the panels/views that own delegates.
    IconService* m_icons = nullptr;
};

} // namespace fc
