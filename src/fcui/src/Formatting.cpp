#include "fcui/Formatting.h"

#include <QApplication>
#include <QPalette>

#include <algorithm>
#include <array>

namespace fc {
namespace {

// TC-style thousands grouping with non-breaking spaces.
QString groupThousands(quint64 value)
{
    const QString digits = QString::number(value);
    QString out;
    int count = 0;
    for (int i = digits.size() - 1; i >= 0; --i)
    {
        if (count > 0 && count % 3 == 0)
        {
            out.prepend(QChar(0x00A0));
        }
        out.prepend(digits.at(i));
        ++count;
    }
    return out;
}

} // namespace

QString formatFileSize(quint64 bytes, bool exactBytes, int decimals)
{
    if (exactBytes)
    {
        return groupThousands(bytes) + QStringLiteral(" B");
    }
    constexpr std::array<const char*, 5> unitNames{"B", "KB", "MB", "GB", "TB"};
    if (bytes < 1024)
    {
        return QString::number(bytes) + QStringLiteral(" B");
    }
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit + 1 < static_cast<int>(unitNames.size()))
    {
        value /= 1024.0;
        ++unit;
    }
    const int precision = std::max(0, decimals);
    return QString::number(value, 'f', precision) + u' '
        + QLatin1String(unitNames[static_cast<std::size_t>(unit)]);
}

QString formatCount(qint64 count, const QString& singular, const QString& plural)
{
    return QString::number(count) + u' ' + (count == 1 ? singular : plural);
}

QString formatRatioCount(qint64 selected, qint64 total, const QString& singular, const QString& plural)
{
    return QString::number(selected) + QStringLiteral(" / ") + formatCount(total, singular, plural);
}

QColor errorTextColor()
{
    const QColor lightBackgroundColor(176, 0, 32);   // #B00020
    const QColor darkBackgroundColor(255, 107, 107); // #FF6B6B
    if (qApp == nullptr)
    {
        return lightBackgroundColor;
    }
    const QColor base = QApplication::palette().color(QPalette::Active, QPalette::Base);
    return base.lightness() < 128 ? darkBackgroundColor : lightBackgroundColor;
}

} // namespace fc
