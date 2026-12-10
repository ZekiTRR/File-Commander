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
// - findDuplicates groups files by size and then compares SHA-256 contents. It
//   is ignored when contentText is set (content matching wins).
// - emptyFilesOnly restricts file matches to zero-length files.
// - emptyDirectoriesOnly reports directories that contain no entries.
// - expectedHash is a hex digest, optionally prefixed with "md5:", "sha1:",
//   "sha256:" or "sha512:" (the default algorithm is SHA-256).
// - signatureHex is a hex byte pattern compared against the file start.
// - searchInsideArchives descends into .zip/.tar files found during the walk;
//   their entries are reported as "archive://<archive path>/<entry path>".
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
    bool findDuplicates = false;
    bool emptyFilesOnly = false;
    bool emptyDirectoriesOnly = false;
    QString expectedHash;
    QString signatureHex;
    bool searchInsideArchives = false;
};

} // namespace fc
