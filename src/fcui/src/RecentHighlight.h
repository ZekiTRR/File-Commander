#pragma once

#include "AppearanceRuntime.h"
#include "fccore/TimeUtils.h"

namespace fc::recent {

enum class Age { Normal, Hour, Day };

[[nodiscard]] inline Age classify(quint64 modified, quint64 now, int maxAgeHours)
{
    if (modified == 0 || modified > now || maxAgeHours <= 0)
    {
        return Age::Normal;
    }

    constexpr quint64 ticksPerHour = 3600ULL * 10000000ULL;
    const quint64 hours = (now - modified) / ticksPerHour;
    if (hours >= static_cast<quint64>(maxAgeHours))
    {
        return Age::Normal;
    }
    return hours == 0 ? Age::Hour : Age::Day;
}

[[nodiscard]] inline QColor color(Age age)
{
    if (age == Age::Hour)
    {
        return fcappearance::customColor(QStringLiteral("panels"), QStringLiteral("NewFile"),
                                         QColor(QStringLiteral("#FF9A95")));
    }
    if (age == Age::Day)
    {
        return fcappearance::customColor(QStringLiteral("panels"), QStringLiteral("RecentFile"),
                                         QColor(QStringLiteral("#FFD2D2")));
    }
    return {};
}

[[nodiscard]] inline quint64 nowTicks()
{
    return static_cast<quint64>(dateTimeToFileTime(QDateTime::currentDateTimeUtc()));
}

} // namespace fc::recent
