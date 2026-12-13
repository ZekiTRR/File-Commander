#include "fcsearch/SearchEngine.h"

#include "fccore/DirectorySnapshot.h"
#include "fccore/Entry.h"
#include "fccore/NameUtils.h"
#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fcwin/DirectoryReader.h"
#include "fcwin/FileMetadata.h"
#include "fcwin/Hash.h"
#include "fcwin/ShellProperties.h"

// fcsearch does not link fpfs in its own CMake target, so the archive provider
// header is reached relative to this file; the final executable links fpfs
// through fcui.
#include "fpfs/ArchiveProvider.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMetaObject>
#include <QPointer>
#include <QRegularExpression>
#include <QStringConverter>
#include <QStringList>
#include <QStringView>
#include <QUuid>
#include <QThreadPool>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fc {
namespace {

// Cap for the paths that still load a whole file/entry into memory: hex
// needle search on plain files and any content check on archive entries
// (ArchiveProvider hands back whole entries). Plain-file text needle
// search streams in chunks (see containsText) and is not capped.
constexpr qint64 kMaxContentFileSize = 64LL * 1024 * 1024;
constexpr qsizetype kReadChunkSize = 1024 * 1024;
constexpr qint64 kProgressIntervalMs = 100;
// matchesFound() batching: flush at this many pending records, or once
// roughly this much time passed since the previous flush.
constexpr qsizetype kBatchMaxRecords = 256;
constexpr qint64 kBatchIntervalMs = 50;
// Bounded MetadataMatcher LRU (per search): at most this many paths keep
// their shell/version properties in memory.
constexpr qsizetype kMetadataCacheMaxEntries = 512;

// Mirrors FILE_ATTRIBUTE_REPARSE_POINT without pulling windows.h into this
// file. Junctions are reported as directories by the reader, so this attribute
// (not the entry kind alone) is what keeps the recursion from cycling.
constexpr std::uint32_t kReparsePointAttribute = 0x00000400;

bool isCancelled(const std::atomic<bool>& flag) noexcept
{
    return flag.load(std::memory_order_relaxed);
}

// "50 4B 03" -> {0x50, 0x4B, 0x03}. Whitespace is ignored; anything that is not
// an even run of hex digits yields an empty (never matching) pattern.
QByteArray parseHexPattern(const QString& text)
{
    QString compact;
    compact.reserve(text.size());
    for (const QChar ch : text)
    {
        if (!ch.isSpace())
        {
            compact.append(ch);
        }
    }
    if (compact.isEmpty() || compact.size() % 2 != 0)
    {
        return {};
    }

    QByteArray bytes;
    bytes.reserve(compact.size() / 2);
    for (qsizetype i = 0; i < compact.size(); i += 2)
    {
        bool ok = false;
        const int value = QStringView(compact).sliced(i, 2).toInt(&ok, 16);
        if (!ok || value < 0 || value > 0xFF)
        {
            return {};
        }
        bytes.append(static_cast<char>(value));
    }
    return bytes;
}

bool containsBytes(QFile& file, const QByteArray& needle, const std::atomic<bool>& cancelled)
{
    if (needle.isEmpty())
    {
        return false;
    }

    QByteArray carry;
    while (!file.atEnd())
    {
        if (isCancelled(cancelled))
        {
            return false;
        }
        const QByteArray chunk = file.read(kReadChunkSize);
        if (chunk.isEmpty())
        {
            break;
        }
        const QByteArray window = carry + chunk;
        if (window.indexOf(needle) >= 0)
        {
            return true;
        }
        carry = window.right(std::min(window.size(), needle.size() - 1));
    }
    return false;
}

// Decodes the file with `encoding` and looks for `needle` in the decoded text.
// Both sides are lowercased when the search is case-insensitive.
bool containsText(QFile& file,
                  const QString& needle,
                  bool caseSensitive,
                  QStringConverter::Encoding encoding,
                  const std::atomic<bool>& cancelled)
{
    if (needle.isEmpty())
    {
        return false;
    }

    const QString target = caseSensitive ? needle : needle.toLower();
    const qsizetype overlap = std::max<qsizetype>(target.size() - 1, 0);
    QString carry;
    QStringDecoder decoder(encoding);

    file.seek(0);
    while (!file.atEnd())
    {
        if (isCancelled(cancelled))
        {
            return false;
        }
        const QByteArray chunk = file.read(kReadChunkSize);
        if (chunk.isEmpty())
        {
            break;
        }
        const QString chunkText = decoder.decode(chunk);
        QString text = carry + chunkText;
        if (!caseSensitive)
        {
            text = text.toLower();
        }
        if (text.contains(target))
        {
            return true;
        }
        carry = text.right(std::min(text.size(), overlap));
    }

    // Flush pending decoder state (an incomplete trailing sequence).
    const QString tailText = decoder.decode(QByteArrayView());
    QString tail = carry + tailText;
    if (!caseSensitive)
    {
        tail = tail.toLower();
    }
    return tail.contains(target);
}

bool contentMatches(const QString& path,
                    const SearchQuery& query,
                    const QByteArray& contentHex,
                    const std::atomic<bool>& cancelled)
{
    QFile file(toWin32Path(path));
    if (!file.open(QIODevice::ReadOnly))
    {
        return false;
    }

    if (query.contentIsHex)
    {
        // Hex search keeps the old size cap (the enumeration size can be
        // stale or a symlink's, so bound the real file); the scan itself
        // streams in chunks and checks cancellation per chunk.
        if (file.size() > kMaxContentFileSize)
        {
            return false;
        }
        return containsBytes(file, contentHex, cancelled);
    }
    // Text needle search streams the file in chunks with a needle-sized
    // overlap (containsText): no whole-file load and no size cap, so a
    // match past 64 MB is still found. Cancellation is checked per chunk.
    if (containsText(file, query.contentText, query.caseSensitive, QStringConverter::Utf8, cancelled))
    {
        return true;
    }
    return containsText(file, query.contentText, query.caseSensitive, QStringConverter::Utf16LE, cancelled);
}

// Signature filter: inactive accepts everything; active without parsed bytes
// (malformed input) accepts nothing.
struct SignatureFilter
{
    bool active = false;
    QByteArray bytes;
};

SignatureFilter makeSignatureFilter(const QString& text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
    {
        return {};
    }
    return SignatureFilter{true, parseHexPattern(trimmed)};
}

bool signatureMatches(const QString& path, const SignatureFilter& signature)
{
    if (!signature.active)
    {
        return true;
    }
    if (signature.bytes.isEmpty())
    {
        return false;
    }

    QFile file(toWin32Path(path));
    if (!file.open(QIODevice::ReadOnly))
    {
        return false;
    }
    return file.read(signature.bytes.size()) == signature.bytes;
}

// Expected-hash filter, resolved once per search.
struct ExpectedHash
{
    bool active = false;
    bool valid = false;
    QString algorithmName;  // "MD5", "SHA1", "SHA256" or "SHA512"
    QCryptographicHash::Algorithm qtAlgorithm = QCryptographicHash::Sha256;
    QString digest;  // lowercase hex
};

ExpectedHash makeExpectedHash(const QString& text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
    {
        return {};
    }

    ExpectedHash expected;
    expected.active = true;

    QString prefix;
    QString digest = trimmed;
    const qsizetype colon = trimmed.indexOf(u':');
    if (colon >= 0)
    {
        prefix = trimmed.left(colon).trimmed().toLower();
        digest = trimmed.mid(colon + 1).trimmed();
    }
    if (digest.isEmpty())
    {
        return expected;
    }

    if (prefix.isEmpty() || prefix == QStringLiteral("sha256"))
    {
        expected.algorithmName = QStringLiteral("SHA256");
        expected.qtAlgorithm = QCryptographicHash::Sha256;
    }
    else if (prefix == QStringLiteral("md5"))
    {
        expected.algorithmName = QStringLiteral("MD5");
        expected.qtAlgorithm = QCryptographicHash::Md5;
    }
    else if (prefix == QStringLiteral("sha1"))
    {
        expected.algorithmName = QStringLiteral("SHA1");
        expected.qtAlgorithm = QCryptographicHash::Sha1;
    }
    else if (prefix == QStringLiteral("sha512"))
    {
        expected.algorithmName = QStringLiteral("SHA512");
        expected.qtAlgorithm = QCryptographicHash::Sha512;
    }
    else
    {
        return expected;  // unknown algorithm: never matches
    }

    expected.digest = digest.toLower();
    expected.valid = true;
    return expected;
}

bool fileHashMatches(const QString& path, const ExpectedHash& expected)
{
    if (!expected.active)
    {
        return true;
    }
    if (!expected.valid)
    {
        return false;
    }
    const auto digest = win::hashFile(path, expected.algorithmName);
    return digest.has_value() && QString::compare(*digest, expected.digest, Qt::CaseInsensitive) == 0;
}

// In-memory variants used for archive entries.
bool dataContainsBytes(const QByteArray& data, const QByteArray& needle)
{
    return !needle.isEmpty() && data.indexOf(needle) >= 0;
}

bool dataContainsText(const QByteArray& data,
                      const QString& needle,
                      bool caseSensitive,
                      QStringConverter::Encoding encoding)
{
    if (needle.isEmpty())
    {
        return false;
    }
    const QString target = caseSensitive ? needle : needle.toLower();
    QString text = QStringDecoder(encoding).decode(data);
    if (!caseSensitive)
    {
        text = text.toLower();
    }
    return text.contains(target);
}

bool archiveDataMatches(const QByteArray& data,
                        const SearchQuery& query,
                        const SignatureFilter& signature,
                        const ExpectedHash& expectedHash,
                        const QByteArray& contentHex)
{
    if (signature.active && (signature.bytes.isEmpty() || !data.startsWith(signature.bytes)))
    {
        return false;
    }
    if (!query.contentText.isEmpty())
    {
        if (query.contentIsHex)
        {
            if (!dataContainsBytes(data, contentHex))
            {
                return false;
            }
        }
        else if (!dataContainsText(data, query.contentText, query.caseSensitive, QStringConverter::Utf8)
                 && !dataContainsText(data, query.contentText, query.caseSensitive, QStringConverter::Utf16LE))
        {
            return false;
        }
    }
    if (expectedHash.active)
    {
        if (!expectedHash.valid)
        {
            return false;
        }
        const QByteArray digest = QCryptographicHash::hash(data, expectedHash.qtAlgorithm).toHex();
        if (QString::fromLatin1(digest).compare(expectedHash.digest, Qt::CaseInsensitive) != 0)
        {
            return false;
        }
    }
    return true;
}

class NameMatcher
{
public:
    explicit NameMatcher(const SearchQuery& query)
    {
        const auto options = query.caseSensitive ? QRegularExpression::NoPatternOption
                                                 : QRegularExpression::CaseInsensitiveOption;
        if (!query.nameRegex.isEmpty())
        {
            m_regex = QRegularExpression(query.nameRegex, options);
        }
        else if (!query.nameMask.isEmpty())
        {
            const QStringList masks = query.nameMask.split(u';', Qt::SkipEmptyParts);
            m_masks.reserve(masks.size());
            for (const QString& rawMask : masks)
            {
                const QString mask = rawMask.trimmed();
                if (mask.isEmpty())
                {
                    continue;
                }
                const QString pattern = QRegularExpression::anchoredPattern(
                    QRegularExpression::wildcardToRegularExpression(mask));
                m_masks.append(QRegularExpression(pattern, options));
            }
        }
    }

    [[nodiscard]] bool matches(QStringView name) const
    {
        if (m_regex.has_value())
        {
            return m_regex->matchView(name).hasMatch();
        }
        if (m_masks.isEmpty())
        {
            return true;
        }
        return std::ranges::any_of(m_masks, [name](const QRegularExpression& expression) {
            return expression.matchView(name).hasMatch();
        });
    }

private:
    std::optional<QRegularExpression> m_regex;
    QList<QRegularExpression> m_masks;
};

qint64 ticksFromDateTime(const QDateTime& dateTime)
{
    // FILETIME ticks are 100ns units since 1601-01-01.
    return (dateTime.toMSecsSinceEpoch() + 11644473600000LL) * 10000LL;
}

bool dateMatches(qint64 modifiedTicks, const SearchQuery& query)
{
    if (query.modifiedAfter.isValid() && modifiedTicks < ticksFromDateTime(query.modifiedAfter))
    {
        return false;
    }
    if (query.modifiedBefore.isValid() && modifiedTicks > ticksFromDateTime(query.modifiedBefore))
    {
        return false;
    }
    return true;
}

bool attributesMatch(std::uint32_t attributes, const SearchQuery& query)
{
    return (attributes & query.attributeRequired) == query.attributeRequired
           && (attributes & query.attributeForbidden) == 0;
}

struct CompiledExclusions
{
    QStringList extensions; // lowercase, without dot
    QList<QRegularExpression> namePatterns;
    QList<QRegularExpression> directoryPatterns;
};

QList<QRegularExpression> compileWildcardList(const QStringList& masks)
{
    QList<QRegularExpression> compiled;
    for (const QString& raw : masks)
    {
        const QString mask = raw.trimmed();
        if (mask.isEmpty())
        {
            continue;
        }
        const QString pattern = QRegularExpression::anchoredPattern(
            QRegularExpression::wildcardToRegularExpression(mask));
        compiled.append(QRegularExpression(pattern, QRegularExpression::CaseInsensitiveOption));
    }
    return compiled;
}

CompiledExclusions buildExclusions(const SearchQuery& query)
{
    CompiledExclusions exclusions;
    for (const QString& raw : query.excludeExtensions)
    {
        QString ext = raw.trimmed();
        while (ext.startsWith(u'.'))
        {
            ext.removeFirst();
        }
        ext = ext.toLower();
        if (!ext.isEmpty() && !exclusions.extensions.contains(ext))
        {
            exclusions.extensions.append(ext);
        }
    }
    exclusions.namePatterns =
        compileWildcardList(query.excludeNameMask.split(u';', Qt::SkipEmptyParts));
    exclusions.directoryPatterns = compileWildcardList(query.excludeDirectories);
    return exclusions;
}

bool matchesAnyPattern(const QList<QRegularExpression>& patterns, const QString& text)
{
    return std::ranges::any_of(patterns, [&text](const QRegularExpression& pattern) {
        return pattern.match(text).hasMatch();
    });
}

bool isNameExcluded(const CompiledExclusions& exclusions, QStringView name)
{
    return matchesAnyPattern(exclusions.namePatterns, name.toString());
}

bool isExtensionExcluded(const CompiledExclusions& exclusions, QStringView name)
{
    if (exclusions.extensions.isEmpty())
    {
        return false;
    }
    return exclusions.extensions.contains(extensionOf(name).toString().toLower());
}

bool isExcludedDirectory(const CompiledExclusions& exclusions, const QString& rootPath, const QString& fullPath,
                         const QString& leafName)
{
    if (exclusions.directoryPatterns.isEmpty())
    {
        return false;
    }
    if (matchesAnyPattern(exclusions.directoryPatterns, leafName))
    {
        return true;
    }
    QString relative = fullPath;
    if (relative.startsWith(rootPath, Qt::CaseInsensitive))
    {
        relative = relative.mid(rootPath.size());
    }
    while (relative.startsWith(u'/') || relative.startsWith(u'\\'))
    {
        relative.removeFirst();
    }
    relative.replace(u'\\', u'/');
    return !relative.isEmpty() && relative != leafName
           && matchesAnyPattern(exclusions.directoryPatterns, relative);
}

// Evaluates SearchQuery metadata predicates against shell/version file
// properties, computed lazily per path and cached in a bounded LRU
// (kMetadataCacheMaxEntries) for the duration of the search.
class MetadataMatcher
{
public:
    explicit MetadataMatcher(const SearchQuery& query)
        : m_predicates(query.metadataPredicates)
    {
    }

    [[nodiscard]] bool enabled() const { return !m_predicates.isEmpty(); }

    [[nodiscard]] bool matches(const QString& path)
    {
        if (m_predicates.isEmpty())
        {
            return true;
        }
        const QMap<QString, QString>& props = propertiesFor(path);
        for (const MetadataPredicate& predicate : m_predicates)
        {
            const QString key = predicate.key.trimmed().toLower();
            QString actual;
            bool found = false;
            if (props.contains(key))
            {
                actual = props.value(key);
                found = true;
            }
            else
            {
                for (auto it = props.constBegin(); it != props.constEnd(); ++it)
                {
                    if (it.key().endsWith(u'.' + key))
                    {
                        actual = it.value();
                        found = true;
                        break;
                    }
                }
            }
            const QString op = predicate.op.trimmed().toLower();
            if (op == QStringLiteral("exists"))
            {
                if (!found || actual.isEmpty())
                {
                    return false;
                }
                continue;
            }
            if (!evaluate(actual, op, predicate.value))
            {
                return false;
            }
        }
        return true;
    }

private:
    static bool evaluate(const QString& actual, const QString& op, const QString& expected)
    {
        if (op == QStringLiteral("=") || op == QStringLiteral("=="))
        {
            return actual.compare(expected, Qt::CaseInsensitive) == 0;
        }
        if (op == QStringLiteral("!=") || op == QStringLiteral("<>"))
        {
            return actual.compare(expected, Qt::CaseInsensitive) != 0;
        }
        if (op == QStringLiteral("contains"))
        {
            return actual.contains(expected, Qt::CaseInsensitive);
        }
        bool actualNumericOk = false;
        bool expectedNumericOk = false;
        const double actualNumber = actual.toDouble(&actualNumericOk);
        const double expectedNumber = expected.toDouble(&expectedNumericOk);
        const int comparison = (actualNumericOk && expectedNumericOk)
                                   ? (actualNumber < expectedNumber ? -1 : (actualNumber > expectedNumber ? 1 : 0))
                                   : actual.compare(expected, Qt::CaseInsensitive);
        if (op == QStringLiteral(">"))
        {
            return comparison > 0;
        }
        if (op == QStringLiteral("<"))
        {
            return comparison < 0;
        }
        if (op == QStringLiteral(">="))
        {
            return comparison >= 0;
        }
        if (op == QStringLiteral("<="))
        {
            return comparison <= 0;
        }
        return false;
    }

    // Bounded LRU: m_order holds cached paths MRU-first; a hit splices its
    // node to the front, an insert evicts from the back once the cache
    // exceeds kMetadataCacheMaxEntries. The returned reference stays valid
    // until the next propertiesFor() call (matches() only reads through it
    // in between, and eviction cannot remove the just-used front entry).
    [[nodiscard]] const QMap<QString, QString>& propertiesFor(const QString& path)
    {
        auto it = m_cache.find(path);
        if (it != m_cache.end())
        {
            if (it.value().orderIt != m_order.begin())
            {
                m_order.splice(m_order.begin(), m_order, it.value().orderIt);
            }
            return it.value().properties;
        }
        QMap<QString, QString> props = win::shellFileProperties(path);
        if (const auto version = win::fileVersion(path))
        {
            props.insert(QStringLiteral("version.company"), version->company);
            props.insert(QStringLiteral("version.product"), version->product);
            props.insert(QStringLiteral("version.description"), version->description);
            props.insert(QStringLiteral("version.version"), version->version);
            props.insert(QStringLiteral("version.original"), version->originalFilename);
        }
        const QFileInfo info(path);
        props.insert(QStringLiteral("file.size"), QString::number(info.size()));
        props.insert(QStringLiteral("file.ext"), info.suffix().toLower());
        props.insert(QStringLiteral("file.name"), info.fileName());

        m_order.push_front(path);
        CachedProperties cached{std::move(props), m_order.begin()};
        m_cache.insert(path, std::move(cached));
        while (m_cache.size() > kMetadataCacheMaxEntries)
        {
            const QString evicted = m_order.back();
            m_order.pop_back();
            m_cache.remove(evicted);
        }
        // Re-find: the evictions above may have invalidated earlier
        // iterators. The just-inserted entry is MRU, so it survived.
        return m_cache.find(path).value().properties;
    }

    QList<MetadataPredicate> m_predicates;
    struct CachedProperties
    {
        QMap<QString, QString> properties;
        std::list<QString>::iterator orderIt;
    };
    QHash<QString, CachedProperties> m_cache;
    std::list<QString> m_order; // MRU first
};

// Shared directory traversal: onDirectory runs once per readable directory
// before its entries, onFile once per file-like entry (regular files and
// symlinks; reparse-point directories are never descended into). Returning
// false from a callback stops the walk. Returns false when it was stopped,
// either by cancellation or by a callback.
bool walkTree(const SearchQuery& query,
              const std::atomic<bool>& cancelled,
              const std::function<bool(const QString&, const DirectorySnapshot&)>& onDirectory,
              const std::function<bool(const QString&, QStringView, const Entry&)>& onFile)
{
    const CompiledExclusions exclusions = buildExclusions(query);

    QStringList pending;
    pending.append(query.rootPath);

    while (!pending.isEmpty())
    {
        if (isCancelled(cancelled))
        {
            return false;
        }

        const QString directory = pending.takeLast();
        const auto snapshot = win::readDirectory(directory);
        if (!snapshot)
        {
            continue; // unreadable directory: skip it and keep going
        }
        const DirectorySnapshotPtr& directorySnapshot = *snapshot;

        if (!onDirectory(directory, *directorySnapshot))
        {
            return false;
        }

        for (const Entry& entry : directorySnapshot->entries())
        {
            if (isCancelled(cancelled))
            {
                return false;
            }

            const QString name = directorySnapshot->name(entry).toString();
            const QString path = joinPath(directory, name);

            if (entry.kind == EntryKind::Directory)
            {
                const bool isReparsePoint = (entry.attributes & kReparsePointAttribute) != 0;
                if (query.includeSubdirectories && !isReparsePoint
                    && !isExcludedDirectory(exclusions, query.rootPath, path, name))
                {
                    pending.append(path);
                }
                continue;
            }
            if (entry.kind == EntryKind::Other)
            {
                continue;
            }
            // EntryKind::Symlink is visited like a file but never recursed into.

            if (!onFile(path, QStringView(name), entry))
            {
                return false;
            }
        }
    }
    return true;
}

void searchArchiveContents(const QString& archivePath,
                           const QString& displayPath,
                           int depth,
                           const SearchQuery& query,
                           const NameMatcher& nameMatcher,
                           const CompiledExclusions& exclusions,
                           const SignatureFilter& signature,
                           const ExpectedHash& expectedHash,
                           const QByteArray& contentHex,
                           const std::atomic<bool>& cancelled,
                           int& scannedFiles,
                           const std::function<void(const QString&, qint64, qint64)>& emitMatch);

void searchArchiveDirectory(ArchiveProvider& provider,
                            const QString& innerDirectory,
                            const QString& displayPrefix,
                            int depth,
                            const SearchQuery& query,
                            const NameMatcher& nameMatcher,
                            const CompiledExclusions& exclusions,
                            const SignatureFilter& signature,
                            const ExpectedHash& expectedHash,
                            const QByteArray& contentHex,
                            const std::atomic<bool>& cancelled,
                            int& scannedFiles,
                            const std::function<void(const QString&, qint64, qint64)>& emitMatch)
{
    const std::vector<ArchiveEntry> entries = provider.list(innerDirectory);
    for (const ArchiveEntry& entry : entries)
    {
        if (isCancelled(cancelled))
        {
            return;
        }

        if (entry.isDirectory)
        {
            searchArchiveDirectory(provider, entry.path, displayPrefix, depth, query, nameMatcher, exclusions,
                                   signature, expectedHash, contentHex, cancelled, scannedFiles, emitMatch);
            continue;
        }

        ++scannedFiles;

        const qsizetype slash = entry.path.lastIndexOf(u'/');
        const QString name = slash >= 0 ? entry.path.mid(slash + 1) : entry.path;
        if (!nameMatcher.matches(name))
        {
            continue;
        }
        if (isNameExcluded(exclusions, name) || isExtensionExcluded(exclusions, name))
        {
            continue;
        }
        if (!dateMatches(entry.modifiedTicks, query))
        {
            continue;
        }
        if (entry.size < query.minSize)
        {
            continue;
        }
        if (query.maxSize != 0 && entry.size > query.maxSize)
        {
            continue;
        }
        if (query.emptyFilesOnly && entry.size != 0)
        {
            continue;
        }
        // Archive entries carry no Windows attributes or shell metadata in
        // this pass; required-attribute/metadata searches skip them.
        if (query.attributeRequired != 0 || !query.metadataPredicates.isEmpty())
        {
            continue;
        }

        // Nested archives: materialize the inner archive to a temp file and
        // search it recursively (depth-limited). The entry itself may still
        // match below as a regular file.
        if (depth > 1 && ArchiveProvider::isSupportedArchive(entry.path)
            && entry.size <= static_cast<std::uint64_t>(256) * 1024 * 1024)
        {
            if (const auto data = provider.readFile(entry.path); data && !data->isEmpty())
            {
                // Portable layout: a materialized nested archive is app data,
                // so it lives under <exe>/temp (Settings::dataDirectory() is
                // the executable folder) -- never in the system temp, and
                // there is no fallback to it. Removed right after
                // the recursive search, on every path through this block.
                const QString tempRoot = QDir(Settings::dataDirectory()).filePath(QStringLiteral("temp"));
                if (QDir().mkpath(tempRoot))
                {
                    const QString tempPath = tempRoot + QStringLiteral("/fc-search-archive-")
                                             + QUuid::createUuid().toString(QUuid::WithoutBraces)
                                             + QStringLiteral(".tmp");
                    QFile tempFile(tempPath);
                    bool written = false;
                    if (tempFile.open(QIODevice::WriteOnly | QIODevice::Truncate))
                    {
                        written = tempFile.write(*data) == data->size();
                        tempFile.close();
                    }
                    if (written)
                    {
                        searchArchiveContents(tempPath, displayPrefix + u'/' + entry.path, depth - 1, query,
                                              nameMatcher, exclusions, signature, expectedHash, contentHex,
                                              cancelled, scannedFiles, emitMatch);
                    }
                    QFile::remove(tempPath);
                }
            }
            if (isCancelled(cancelled))
            {
                return;
            }
        }

        const bool needsData = !query.contentText.isEmpty() || signature.active || expectedHash.active;
        if (needsData)
        {
            if (entry.size > static_cast<std::uint64_t>(kMaxContentFileSize))
            {
                continue;
            }
            const auto data = provider.readFile(entry.path);
            if (!data)
            {
                continue;
            }
            if (!archiveDataMatches(*data, query, signature, expectedHash, contentHex))
            {
                continue;
            }
        }

        const QString virtualPath = displayPrefix + u'/' + entry.path;
        emitMatch(virtualPath, static_cast<qint64>(entry.size), entry.modifiedTicks);
    }
}

void searchArchiveContents(const QString& archivePath,
                           const QString& displayPath,
                           int depth,
                           const SearchQuery& query,
                           const NameMatcher& nameMatcher,
                           const CompiledExclusions& exclusions,
                           const SignatureFilter& signature,
                           const ExpectedHash& expectedHash,
                           const QByteArray& contentHex,
                           const std::atomic<bool>& cancelled,
                           int& scannedFiles,
                           const std::function<void(const QString&, qint64, qint64)>& emitMatch)
{
    const auto provider = ArchiveProvider::open(archivePath);
    if (!provider)
    {
        return;
    }
    searchArchiveDirectory(**provider, QString(), QStringLiteral("archive://") + displayPath, depth, query,
                           nameMatcher, exclusions, signature, expectedHash, contentHex, cancelled, scannedFiles,
                           emitMatch);
}

struct MatchRecord
{
    QString path;
    qint64 size = 0;
    qint64 modified = 0;
};

} // namespace

struct SearchEngine::TaskState
{
    SearchQuery query;
    std::atomic<bool> cancelled{false};
    quint64 generation = 0;
};

SearchEngine::SearchEngine(QObject* parent)
    : QObject(parent)
{
}

SearchEngine::~SearchEngine()
{
    cancel();
    if (!m_future.isFinished())
    {
        m_future.waitForFinished();
    }
    for (QFuture<void>& superseded : m_supersededFutures)
    {
        if (!superseded.isFinished())
        {
            superseded.waitForFinished();
        }
    }
}

void SearchEngine::start(const SearchQuery& query)
{
    cancel();
    if (!m_future.isFinished())
    {
        // Do not block the GUI thread waiting for the superseded worker:
        // its results are generation-guarded in postToGui and it is joined
        // in the destructor. Keep the future alive in the superseded list.
        m_supersededFutures.append(m_future);
    }
    m_supersededFutures.erase(
        std::remove_if(m_supersededFutures.begin(), m_supersededFutures.end(),
                       [](const QFuture<void>& future) { return future.isFinished(); }),
        m_supersededFutures.end());

    auto state = std::make_shared<TaskState>();
    state->query = query;
    state->generation = ++m_generation;
    m_task = state;
    m_future = QtConcurrent::run(QThreadPool::globalInstance(), [this, state] {
        runSearch(state);
    });
}

void SearchEngine::cancel()
{
    if (m_task != nullptr)
    {
        m_task->cancelled.store(true, std::memory_order_relaxed);
    }
}

bool SearchEngine::isRunning() const
{
    return !m_future.isFinished();
}

void SearchEngine::postToGui(const std::shared_ptr<TaskState>& state, std::function<void()> action)
{
    QPointer<SearchEngine> guard(this);
    QMetaObject::invokeMethod(
        this,
        [guard, state, action = std::move(action)] {
            if (!guard)
            {
                return;
            }
            // Results from a superseded search are dropped.
            if (state->generation == guard->m_generation)
            {
                action();
            }
        },
        Qt::QueuedConnection);
}

void SearchEngine::runSearch(const std::shared_ptr<TaskState>& state)
{
    const SearchQuery& query = state->query;
    const NameMatcher nameMatcher(query);
    const CompiledExclusions exclusions = buildExclusions(query);
    MetadataMatcher metadataMatcher(query);
    const int archiveDepth = query.searchInsideArchives ? std::max(1, query.archiveDepth) : 0;
    const SignatureFilter signature = makeSignatureFilter(query.signatureHex);
    const ExpectedHash expectedHash = makeExpectedHash(query.expectedHash);
    const QByteArray contentHex = query.contentIsHex ? parseHexPattern(query.contentText) : QByteArray();

    int scannedFiles = 0;
    int matches = 0;
    bool cancelled = false;

    QElapsedTimer progressTimer;
    progressTimer.start();

    postToGui(state, [this, root = query.rootPath] {
        emit progressChanged(root, 0, 0);
    });

    // Coalesced delivery: matches accumulate here and are flushed as one
    // matchesFound batch when the batch fills up (kBatchMaxRecords), when
    // about kBatchIntervalMs passed since the previous flush (checked on
    // each new match and on progress ticks, so a trailing trickle is not
    // held hostage until the next match), and once at the end. The legacy
    // per-match matchFound signal is replayed from the same batch on the
    // GUI thread for older listeners.
    QList<SearchMatchRecord> pendingMatches;
    pendingMatches.reserve(static_cast<int>(kBatchMaxRecords));
    QElapsedTimer matchTimer;
    matchTimer.start();
    const auto flushMatches = [&] {
        if (pendingMatches.isEmpty())
        {
            return;
        }
        QList<SearchMatchRecord> batch = std::move(pendingMatches);
        pendingMatches.clear();
        matchTimer.restart();
        postToGui(state, [this, batch] {
            for (const SearchMatchRecord& record : batch)
            {
                emit matchFound(record.path, record.size, record.modifiedTicks);
            }
            emit matchesFound(batch);
        });
    };
    const auto flushMatchesIfDue = [&] {
        if (matchTimer.elapsed() >= kBatchIntervalMs)
        {
            flushMatches();
        }
    };
    const auto emitMatch = [&](const QString& path, qint64 size, qint64 modified) {
        ++matches;
        pendingMatches.append(SearchMatchRecord{path, size, modified});
        if (pendingMatches.size() >= kBatchMaxRecords)
        {
            flushMatches();
        }
        else
        {
            flushMatchesIfDue();
        }
    };

    const auto reportProgress = [&](const QString& directory) {
        flushMatchesIfDue();
        if (progressTimer.elapsed() < kProgressIntervalMs)
        {
            return;
        }
        progressTimer.restart();
        postToGui(state, [this, directory, scannedFiles, matches] {
            emit progressChanged(directory, scannedFiles, matches);
        });
    };

    // Duplicates need two passes (size counts, then hashes of the size
    // collisions) and do not combine with content search.
    const bool searchDuplicates = query.findDuplicates && query.contentText.isEmpty();

    if (searchDuplicates)
    {
        std::unordered_map<std::uint64_t, int> sizeCounts;

        const bool firstPassCompleted = walkTree(
            query,
            state->cancelled,
            [&](const QString& directory, const DirectorySnapshot&) {
                reportProgress(directory);
                return true;
            },
            [&](const QString&, QStringView name, const Entry& entry) {
                ++scannedFiles;
                if (!nameMatcher.matches(name))
                {
                    return true;
                }
                if (isNameExcluded(exclusions, name) || isExtensionExcluded(exclusions, name)
                    || !dateMatches(entry.times.modified, query) || !attributesMatch(entry.attributes, query))
                {
                    return true;
                }
                if (entry.size < query.minSize)
                {
                    return true;
                }
                if (query.maxSize != 0 && entry.size > query.maxSize)
                {
                    return true;
                }
                if (query.emptyFilesOnly && entry.size != 0)
                {
                    return true;
                }
                ++sizeCounts[entry.size];
                return true;
            });

        if (!firstPassCompleted)
        {
            cancelled = true;
        }
        else
        {
            std::map<QString, std::vector<MatchRecord>> groups;
            const bool secondPassCompleted = walkTree(
                query,
                state->cancelled,
                [&](const QString& directory, const DirectorySnapshot&) {
                    reportProgress(directory);
                    return true;
                },
                [&](const QString& path, QStringView name, const Entry& entry) {
                    if (!nameMatcher.matches(name))
                    {
                        return true;
                    }
                    if (isNameExcluded(exclusions, name) || isExtensionExcluded(exclusions, name)
                        || !dateMatches(entry.times.modified, query) || !attributesMatch(entry.attributes, query))
                    {
                        return true;
                    }
                    if (entry.size < query.minSize)
                    {
                        return true;
                    }
                    if (query.maxSize != 0 && entry.size > query.maxSize)
                    {
                        return true;
                    }
                    if (query.emptyFilesOnly && entry.size != 0)
                    {
                        return true;
                    }
                    const auto count = sizeCounts.find(entry.size);
                    if (count == sizeCounts.end() || count->second < 2)
                    {
                        return true;
                    }
                    if (!metadataMatcher.matches(path))
                    {
                        return true;
                    }
                    const auto digest = win::hashFile(path, QStringLiteral("SHA256"));
                    if (!digest)
                    {
                        return true;
                    }
                    groups[*digest].push_back(
                        MatchRecord{path, static_cast<qint64>(entry.size), entry.times.modified});
                    return true;
                });

            if (!secondPassCompleted)
            {
                cancelled = true;
            }
            else
            {
                for (const auto& group : groups)
                {
                    if (group.second.size() < 2)
                    {
                        continue;
                    }
                    for (const MatchRecord& record : group.second)
                    {
                        emitMatch(record.path, record.size, record.modified);
                    }
                }
            }
        }
    }
    else
    {
        const bool filesWanted = !query.emptyDirectoriesOnly || query.emptyFilesOnly;
        const bool searchArchives = archiveDepth > 0 && !query.emptyDirectoriesOnly;

        const bool completed = walkTree(
            query,
            state->cancelled,
            [&](const QString& directory, const DirectorySnapshot& snapshot) {
                if (query.emptyDirectoriesOnly && snapshot.entries().empty())
                {
                    emitMatch(directory, 0, 0);
                }
                reportProgress(directory);
                return true;
            },
            [&](const QString& path, QStringView name, const Entry& entry) {
                ++scannedFiles;

                if (searchArchives && ArchiveProvider::isSupportedArchive(path)
                    && (entry.attributes & kReparsePointAttribute) == 0)
                {
                    searchArchiveContents(path, path, archiveDepth, query, nameMatcher, exclusions, signature,
                                          expectedHash, contentHex, state->cancelled, scannedFiles, emitMatch);
                    if (isCancelled(state->cancelled))
                    {
                        return false;
                    }
                }

                if (!filesWanted || !nameMatcher.matches(name))
                {
                    return true;
                }
                if (isNameExcluded(exclusions, name) || isExtensionExcluded(exclusions, name)
                    || !dateMatches(entry.times.modified, query) || !attributesMatch(entry.attributes, query))
                {
                    return true;
                }
                if (entry.size < query.minSize)
                {
                    return true;
                }
                if (query.maxSize != 0 && entry.size > query.maxSize)
                {
                    return true;
                }
                if (query.emptyFilesOnly && entry.size != 0)
                {
                    return true;
                }
                if (!signatureMatches(path, signature))
                {
                    return true;
                }
                if (!metadataMatcher.matches(path))
                {
                    return true;
                }
                if (!query.contentText.isEmpty() && !contentMatches(path, query, contentHex, state->cancelled))
                {
                    return true;
                }
                if (!fileHashMatches(path, expectedHash))
                {
                    return true;
                }
                emitMatch(path, static_cast<qint64>(entry.size), entry.times.modified);
                return true;
            });

        if (!completed)
        {
            cancelled = true;
        }
    }

    flushMatches();
    postToGui(state, [this, scannedFiles, matches, cancelled] {
        emit finished(scannedFiles, matches, cancelled);
    });
}

QList<SearchMatchRecord> SearchEngine::runSearchSync(const SearchQuery& query, const std::atomic<bool>* cancelled)
{
    QList<SearchMatchRecord> results;
    SearchEngine engine;
    bool done = false;
    connect(&engine, &SearchEngine::matchesFound, &engine,
            [&results](const QList<SearchMatchRecord>& batch) { results.append(batch); });
    connect(&engine, &SearchEngine::finished, &engine, [&done](int, int, bool) { done = true; });

    QTimer cancelPoll;
    cancelPoll.setInterval(100);
    QObject::connect(&cancelPoll, &QTimer::timeout, &engine, [&engine, cancelled] {
        if (cancelled != nullptr && cancelled->load(std::memory_order_relaxed))
        {
            engine.cancel();
        }
    });

    engine.start(query);
    cancelPoll.start();
    QEventLoop loop;
    QTimer safetyTimer;
    safetyTimer.setSingleShot(true);
    QObject::connect(&safetyTimer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(&engine, &SearchEngine::finished, &loop, &QEventLoop::quit);
    safetyTimer.start(30 * 60 * 1000); // pathological-hang guard; cancellation still applies
    loop.exec();
    cancelPoll.stop();
    (void)done;
    return results;
}

QJsonObject searchQueryToJson(const SearchQuery& query)
{
    QJsonArray predicates;
    for (const MetadataPredicate& predicate : query.metadataPredicates)
    {
        predicates.append(QJsonObject{{QStringLiteral("key"), predicate.key},
                                       {QStringLiteral("op"), predicate.op},
                                       {QStringLiteral("value"), predicate.value}});
    }
    const auto dateText = [](const QDateTime& dateTime) {
        return dateTime.isValid() ? dateTime.toString(Qt::ISODateWithMs) : QString{};
    };
    return {
        {QStringLiteral("rootPath"), query.rootPath},
        {QStringLiteral("nameMask"), query.nameMask},
        {QStringLiteral("nameRegex"), query.nameRegex},
        {QStringLiteral("minSize"), static_cast<qint64>(query.minSize)},
        {QStringLiteral("maxSize"), static_cast<qint64>(query.maxSize)},
        {QStringLiteral("contentText"), query.contentText},
        {QStringLiteral("contentIsHex"), query.contentIsHex},
        {QStringLiteral("caseSensitive"), query.caseSensitive},
        {QStringLiteral("includeSubdirectories"), query.includeSubdirectories},
        {QStringLiteral("findDuplicates"), query.findDuplicates},
        {QStringLiteral("emptyFilesOnly"), query.emptyFilesOnly},
        {QStringLiteral("emptyDirectoriesOnly"), query.emptyDirectoriesOnly},
        {QStringLiteral("expectedHash"), query.expectedHash},
        {QStringLiteral("signatureHex"), query.signatureHex},
        {QStringLiteral("searchInsideArchives"), query.searchInsideArchives},
        {QStringLiteral("archiveDepth"), query.archiveDepth},
        {QStringLiteral("modifiedAfter"), dateText(query.modifiedAfter)},
        {QStringLiteral("modifiedBefore"), dateText(query.modifiedBefore)},
        {QStringLiteral("attributeRequired"), static_cast<qint64>(query.attributeRequired)},
        {QStringLiteral("attributeForbidden"), static_cast<qint64>(query.attributeForbidden)},
        {QStringLiteral("excludeDirectories"), QJsonArray::fromStringList(query.excludeDirectories)},
        {QStringLiteral("excludeExtensions"), QJsonArray::fromStringList(query.excludeExtensions)},
        {QStringLiteral("excludeNameMask"), query.excludeNameMask},
        {QStringLiteral("metadataPredicates"), predicates},
    };
}

SearchQuery searchQueryFromJson(const QJsonObject& object)
{
    const auto stringValue = [&object](const char* key) { return object.value(QLatin1String(key)).toString(); };
    const auto boolValue = [&object](const char* key, bool fallback) {
        return object.value(QLatin1String(key)).toBool(fallback);
    };
    const auto intValue = [&object](const char* key, int fallback) {
        return object.value(QLatin1String(key)).toInt(fallback);
    };
    const auto longValue = [&object](const char* key, qint64 fallback) {
        const QJsonValue value = object.value(QLatin1String(key));
        return value.isUndefined() ? fallback : value.toVariant().toLongLong();
    };
    const auto dateValue = [&object](const char* key) {
        const QString text = object.value(QLatin1String(key)).toString();
        return text.isEmpty() ? QDateTime{} : QDateTime::fromString(text, Qt::ISODateWithMs);
    };

    SearchQuery query;
    query.rootPath = stringValue("rootPath");
    query.nameMask = stringValue("nameMask");
    query.nameRegex = stringValue("nameRegex");
    query.minSize = static_cast<std::uint64_t>(std::max<qint64>(0, longValue("minSize", 0)));
    query.maxSize = static_cast<std::uint64_t>(std::max<qint64>(0, longValue("maxSize", 0)));
    query.contentText = stringValue("contentText");
    query.contentIsHex = boolValue("contentIsHex", false);
    query.caseSensitive = boolValue("caseSensitive", false);
    query.includeSubdirectories = boolValue("includeSubdirectories", true);
    query.findDuplicates = boolValue("findDuplicates", false);
    query.emptyFilesOnly = boolValue("emptyFilesOnly", false);
    query.emptyDirectoriesOnly = boolValue("emptyDirectoriesOnly", false);
    query.expectedHash = stringValue("expectedHash");
    query.signatureHex = stringValue("signatureHex");
    query.searchInsideArchives = boolValue("searchInsideArchives", false);
    query.archiveDepth = std::clamp(intValue("archiveDepth", 1), 0, 8);
    query.modifiedAfter = dateValue("modifiedAfter");
    query.modifiedBefore = dateValue("modifiedBefore");
    query.attributeRequired = static_cast<std::uint32_t>(longValue("attributeRequired", 0));
    query.attributeForbidden = static_cast<std::uint32_t>(longValue("attributeForbidden", 0));
    for (const QJsonValue& value : object.value(QStringLiteral("excludeDirectories")).toArray())
    {
        query.excludeDirectories.append(value.toString());
    }
    for (const QJsonValue& value : object.value(QStringLiteral("excludeExtensions")).toArray())
    {
        query.excludeExtensions.append(value.toString());
    }
    query.excludeNameMask = stringValue("excludeNameMask");
    for (const QJsonValue& value : object.value(QStringLiteral("metadataPredicates")).toArray())
    {
        if (value.isObject())
        {
            const QJsonObject predicate = value.toObject();
            query.metadataPredicates.append(
                {predicate.value(QStringLiteral("key")).toString(),
                 predicate.value(QStringLiteral("op")).toString(),
                 predicate.value(QStringLiteral("value")).toString()});
        }
    }
    return query;
}

} // namespace fc
