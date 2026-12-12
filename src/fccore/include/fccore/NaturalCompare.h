#pragma once

#include <QStringView>

#include <string>
#include <string_view>

namespace fc {

// Natural ordering: "file2" < "file10". Deterministic total order:
//  - letters are case-folded with Unicode simple mapping for BMP code
//    points (astral-plane letters compare by code point as-is),
//  - a run of digits compares as one token: numeric value first, then
//    the number of digits (so "1" < "01"),
//  - a number token ranks like the digit '0' against ordinary characters,
//    so "2" < "a" and "!" < "2".
// Never calls locale-aware APIs, so it is fast and stable across machines.
[[nodiscard]] int naturalCompare(QStringView lhs, QStringView rhs) noexcept;

// Precomputed sort key. appendNaturalKey() encodes the same order as
// naturalCompare() into a byte string (code points big-endian), so sorting
// N names costs O(N * length) once and each comparison becomes a memcmp.
void appendNaturalKey(QStringView text, std::string& key);

// Compares two keys produced by appendNaturalKey(); same result sign as
// naturalCompare() on the original strings.
[[nodiscard]] int compareNaturalKeys(std::string_view lhs, std::string_view rhs) noexcept;

} // namespace fc
