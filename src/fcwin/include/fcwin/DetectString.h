#pragma once

#include <QString>

namespace fc::win {

// Evaluates a Total Commander / WLX / WDX detect string against `filePath`.
//
// Supported syntax:
//   EXT                  file extension without the dot (case-insensitive)
//   SIZE                 file size in bytes
//   FORCE                1 when `force` is set or showFlags has lcp_forceshow
//   MULTIMEDIA           always 1 (so "MULTIMEDIA & (EXT=...)" works)
//   [n]                  n-th byte of the file (0..8191, read lazily)
//   number               decimal, optional K/M/G suffix (1024 based)
//   "string"             quoted string with backslash escapes
//   FIND("text")         substring in the first 8192 bytes (case-sensitive)
//   FIND("text") form, also FIND="text", and FINDI("text") (case-insensitive)
//   = != < > <= >=       comparisons (comparisons bind tighter than & and |)
//   & | ! and ( )        boolean operators / grouping
//
// An empty detect string matches every file. A parse error evaluates to
// false; when `error` is given it receives a human-readable reason and is
// cleared on success.
[[nodiscard]] bool detectStringMatches(const QString& detectString, const QString& filePath, int showFlags = 0,
                                       bool force = false, QString* error = nullptr);

// Parses `detectString` without caring about a real file. Returns an empty
// string when the syntax is valid, otherwise the parse error message.
[[nodiscard]] QString parseDetectStringError(const QString& detectString);

} // namespace fc::win
