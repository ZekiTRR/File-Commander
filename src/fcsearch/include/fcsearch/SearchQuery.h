#pragma once

#include <QString>

#include <cstdint>

namespace fc {

// Parameters for one file search.
//
// - nameMask is semicolon-separated (for example "*.txt;*.md"); empty matches
//   every name. nameRegex takes precedence over nameMask when non-empty.
// - maxSize 0 means unlimited.
// - contentText empty disables content matching. contentIsHex parses it as
//   hexadecimal byte pairs (for example "50 4B 03").
struct SearchQuery
{
    QString rootPath;
    QString nameMask;
    QString nameRegex;
    std::uint64_t minSize = 0;
    std::uint64_t maxSize = 0;
    QString contentText;
    bool contentIsHex = false;
    bool caseSensitive = false;
    bool includeSubdirectories = true;
};

} // namespace fc
