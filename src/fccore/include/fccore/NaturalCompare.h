#pragma once

#include <QStringView>

#include <string>
#include <string_view>

namespace fc {

// Natural ordering: "file2" < "file10". Deterministic total order:
//  - letters are case-folded with a simple (1:1) Unicode mapping, no locale
//    and no ICU: ASCII, Latin-1 and Latin Extended-A diacritic letters,
//    Cyrillic and Greek (including final sigma ς -> σ) are spelled out, and
//    the remaining BMP scripts fall back to Qt's simple case-folded mapping.
//    Multi-character folds (ß -> ss) are not expanded, and astral letters
//    compare by code point except for Deseret/Adlam capitals,
//  - a run of decimal digits (Unicode category Nd, in any script: ASCII,
//    Arabic-Indic, Extended Arabic-Indic, Devanagari, Thai, fullwidth,
//    mathematical, ...) compares as one token: numeric value first, then
//    the number of digits (so "1" < "01"). Scripts may be mixed in one run,
//  - a number token ranks like the digit '0' against ordinary characters,
//    so "2" < "a" and "!" < "2".
// Never calls locale-aware APIs, so it is fast and stable across machines.
[[nodiscard]] int naturalCompare(QStringView lhs, QStringView rhs) noexcept;

// Precomputed sort key. appendNaturalKey() encodes the same order as
// naturalCompare() into a byte string (code points big-endian), so sorting
// N names costs O(N * length) once and each comparison becomes a memcmp.
// Both functions share one tokenizer (digit recognition + case folding),
// so their orders cannot drift apart. Key bytes are an in-memory format
// only: they are not meant to be persisted across builds.
void appendNaturalKey(QStringView text, std::string& key);

// Compares two keys produced by appendNaturalKey(); same result sign as
// naturalCompare() on the original strings.
[[nodiscard]] int compareNaturalKeys(std::string_view lhs, std::string_view rhs) noexcept;

} // namespace fc
