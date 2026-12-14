#pragma once

#include <QColor>
#include <QFont>
#include <QPalette>
#include <QString>
#include <QStringList>

class QWidget;

namespace fcappearance {

void applyOverrides();
QString elementRegion(QWidget* widget, const QString& fallback);
QString widgetId(QWidget* widget);
QString widgetBaseRegion(QWidget* widget);
QStringList widgetIds();
QString widgetLabel(const QString& id);
QPalette effectivePalette(const QString& region);
QFont effectiveFont(const QString& region);
QColor customColor(const QString& region, const QString& role, const QColor& fallback);

} // namespace fcappearance
