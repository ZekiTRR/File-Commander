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

// Inverse of fileTimeToDateTime: local/UTC QDateTime to FILETIME ticks.
// Returns 0 for an invalid QDateTime (the FILETIME zero value).
[[nodiscard]] inline std::int64_t dateTimeToFileTime(const QDateTime& dateTime)
{
    if (!dateTime.isValid())
    {
        return 0;
    }
    constexpr std::int64_t epochDifference = 116444736000000000LL;
    return dateTime.toUTC().toMSecsSinceEpoch() * 10000 + epochDifference;
}

} // namespace fc
