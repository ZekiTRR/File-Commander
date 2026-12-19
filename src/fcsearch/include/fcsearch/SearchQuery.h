#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <cstdint>

namespace fc {

// One metadata comparison inside a search: `key op value`, where key is a
// canonical file-property name such as "exif.make", "exif.width",
// "audio.artist", "version.company" or "file.size". Supported operators:
// "=", "!=", "contains", ">", "<", ">=", "<=", "exists".
struct MetadataPredicate
{
    QString key;
    QString op;
    QString value;
    bool operator==(const MetadataPredicate&) const = default;
};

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
// - searchInsideArchives descends into supported archive files found during
//   the walk up to archiveDepth nested levels; their entries are reported as
//   "archive://<archive path>/<entry path>" (nested archives append further
//   "/<inner archive>/<entry>" segments).
// - modifiedAfter/modifiedBefore (invalid = unlimited) bound the file
//   modification time; attributeRequired/attributeForbidden are
//   FILE_ATTRIBUTE_* masks an entry must / must not carry.
// - excludeDirectories holds wildcard masks matched against directory names
//   and root-relative paths; matching subtrees are pruned from the walk.
//   excludeExtensions lists lowercase extensions without dot, excludeNameMask
//   is a semicolon-separated wildcard list like nameMask.
// - metadataPredicates are evaluated against shell/version file properties.
// - includeFiles/includeDirectories choose what is reported: files only
//   (default), folders only (includeFiles=false, includeDirectories=true) or
//   both. Directories never match size/content/hash filters.
// - skipSystemDirectories prunes directories carrying FILE_ATTRIBUTE_SYSTEM
//   (protected system folders that would trigger UAC prompts when read).
// - contentRegex treats contentText as a QRegularExpression instead of a
//   literal substring; contentUtf8Only restricts content decoding to UTF-8
//   (otherwise UTF-16LE is tried as a fallback); contentWholeMatch requires
//   the whole file text (trimmed) to equal the literal needle.
// - timeAfterSeconds/timeBeforeSeconds (-1 = disabled) bound the local
//   time of day of the modification timestamp, independent of the date.
struct SearchQuery
{
    QString rootPath;
    QString nameMask;
    QString nameRegex;
    std::uint64_t minSize = 0;
    std::uint64_t maxSize = 0;
    QString contentText;
    bool contentIsHex = false;
    bool contentRegex = false;
    bool contentUtf8Only = false;
    bool contentIgnoreDiacritics = false;
    bool contentWholeMatch = false; // literal content must equal the whole file text (trimmed)
    bool caseSensitive = false;
    bool includeSubdirectories = true;
    bool includeFiles = true;
    bool includeDirectories = false;
    bool skipSystemDirectories = false;
    bool findDuplicates = false;
    bool emptyFilesOnly = false;
    bool emptyDirectoriesOnly = false;
    QString expectedHash;
    QString signatureHex;
    bool searchInsideArchives = false;
    int archiveDepth = 1;

    QDateTime modifiedAfter; // invalid = no lower bound
    QDateTime modifiedBefore; // invalid = no upper bound
    int timeAfterSeconds = -1; // local time of day, -1 = disabled
    int timeBeforeSeconds = -1;
    std::uint32_t attributeRequired = 0;
    std::uint32_t attributeForbidden = 0;

    QStringList excludeDirectories; // wildcard masks, ';'-split already applied by caller
    QStringList excludeExtensions; // lowercase, without dot
    QString excludeNameMask; // semicolon-separated wildcards like nameMask
    QList<MetadataPredicate> metadataPredicates;
};

// JSON (de)serialization for persisted saved searches / smart folders.
[[nodiscard]] QJsonObject searchQueryToJson(const SearchQuery& query);
[[nodiscard]] SearchQuery searchQueryFromJson(const QJsonObject& object);

} // namespace fc
