#pragma once

#include <QDateTime>

#include <cstdint>

namespace fc {

// Converts Win32 FILETIME ticks (100 ns since 1601-01-01 UTC) to local time.
[[nodiscard]] inline QDateTime fileTimeToDateTime(std::int64_t ticks)
{
    if (ticks <= 0)
    {
        return {};
    }
    constexpr std::int64_t epochDifference = 116444736000000000LL;
    return QDateTime::fromMSecsSinceEpoch((ticks - epochDifference) / 10000);
}

} // namespace fc
