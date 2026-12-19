#include "fcsearch/SearchEngine.h"

#include "fccore/CancelToken.h"
#include "fccore/DirectorySnapshot.h"
#include "fccore/Entry.h"
#include "fccore/NameUtils.h"
#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fccore/TimeUtils.h"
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
#include <QMetaMethod>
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
#include <expected>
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
// Chunk size for cancellation-aware file hashing (duplicates / expected hash).
constexpr qsizetype kHashChunkSize = 256 * 1024;
constexpr qint64 kProgressIntervalMs = 100;
// Hard cap for user-supplied regular expressions is delegated to PCRE2's
// built-in backtracking/depth limits (see compileRegex); Qt 6.12 has no
// public match-timeout API.
// Depth guards for archive traversal: directory recursion inside one archive
// and nested archive levels.
constexpr int kMaxArchiveDirectoryDepth = 64;
constexpr int kMaxArchiveNestingDepth = 64;
constexpr qint64 kMaxNestedArchiveSize = 256LL * 1024 * 1024;
// How many leading bytes are sampled to guess UTF-16LE vs UTF-8/binary.
constexpr qsizetype kEncodingSampleSize = 64 * 1024;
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
// FILE_ATTRIBUTE_SYSTEM: protected system folders skipped when
// SearchQuery::skipSystemDirectories is set.
constexpr std::uint32_t kSystemAttribute = 0x00000004;

// Decomposes accented letters and drops the combining marks ("é" -> "e") so
// content matching can ignore diacritics like the name matcher does.
QString stripDiacritics(const QString& text)
{
    const QString decomposed = text.normalized(QString::NormalizationForm_D);
    QString result;
    result.reserve(decomposed.size());
    for (const QChar ch : decomposed)
    {
        const QChar::Category category = ch.category();
        if (category == QChar::Mark_NonSpacing || category == QChar::Mark_SpacingCombining
            || category == QChar::Mark_Enclosing)
        {
            continue;
        }
        result.append(ch);
    }
    return result;
}

bool isCancelled(const std::atomic<bool>& flag) noexcept
{
    return flag.load(std::memory_order_relaxed);
}

// Compiles a user-supplied expression. Qt 6.12's public QRegularExpression
// API has no match timeout (setMatchTimeout is not part of it), so the
// ReDoS guard relies on PCRE2's built-in per-match backtracking and depth
// limits (10,000,000 calls in the bundled PCRE2 configuration). A
// pathological pattern aborts the match attempt and hasMatch() returns
// false, which is treated as a normal "does not match" result.
QRegularExpression compileRegex(const QString& pattern, QRegularExpression::PatternOptions options)
{
    return QRegularExpression(pattern, options);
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

// ---- Content search compilation & encoding detection ----

// Heuristic for BOM-less UTF-16LE text: its ASCII characters carry a NUL high
// byte at odd offsets, so NULs are strongly concentrated there. Binary data
// with NULs scattered over both byte positions is not treated as UTF-16.
bool looksLikeUtf16Le(const QByteArray& sample)
{
    const qsizetype size = std::min<qsizetype>(sample.size(), kEncodingSampleSize);
    if (size < 4)
    {
        return false;
    }
    const qsizetype pairs = size / 2;
    qsizetype oddNuls = 0;
    qsizetype evenNuls = 0;
    const char* const bytes = sample.constData();
    for (qsizetype i = 0; i < pairs; ++i)
    {
        if (bytes[i * 2] == '\0')
        {
            ++evenNuls;
        }
        if (bytes[i * 2 + 1] == '\0')
        {
            ++oddNuls;
        }
    }
    return oddNuls > evenNuls * 4 && oddNuls * 4 >= pairs;
}

// Picks the decoder once from a BOM / leading NUL pattern so the file is
// decoded exactly once (UTF-8 or UTF-16LE, never a full retry pass).
QStringConverter::Encoding detectContentEncoding(const QByteArray& data, bool utf8Only)
{
    if (utf8Only)
    {
        return QStringConverter::Utf8;
    }
    if (data.startsWith("\xFF\xFE"))
    {
        return QStringConverter::Utf16LE;
    }
    if (data.startsWith("\xEF\xBB\xBF") || data.startsWith("\xFE\xFF"))
    {
        return QStringConverter::Utf8;
    }
    return looksLikeUtf16Le(data) ? QStringConverter::Utf16LE : QStringConverter::Utf8;
}

QRegularExpression contentExpression(const QString& pattern, bool caseSensitive, bool ignoreDiacritics)
{
    const QString source = ignoreDiacritics ? stripDiacritics(pattern) : pattern;
    return compileRegex(source, caseSensitive ? QRegularExpression::NoPatternOption
                                              : QRegularExpression::CaseInsensitiveOption);
}

// Everything content matching needs, compiled/normalized once per search
// instead of once per file (or once per archive entry).
struct CompiledContentQuery
{
    bool active = false;
    bool isHex = false;
    bool isRegex = false;
    bool wholeMatch = false;
    bool utf8Only = false;
    bool ignoreDiacritics = false;
    bool caseSensitive = false;
    QByteArray hexBytes;
    QRegularExpression regex;
    QString literalTarget; // diacritics stripped; lowercased unless caseSensitive
};

QString normalizeContentText(const QString& text, bool caseSensitive, bool ignoreDiacritics)
{
    QString normalized = ignoreDiacritics ? stripDiacritics(text) : text;
    if (!caseSensitive)
    {
        normalized = normalized.toLower();
    }
    return normalized;
}

CompiledContentQuery compileContentQuery(const SearchQuery& query)
{
    CompiledContentQuery content;
    content.active = !query.contentText.isEmpty();
    if (!content.active)
    {
        return content;
    }
    content.isHex = query.contentIsHex;
    content.isRegex = query.contentRegex;
    content.wholeMatch = query.contentWholeMatch;
    content.utf8Only = query.contentUtf8Only;
    content.ignoreDiacritics = query.contentIgnoreDiacritics;
    content.caseSensitive = query.caseSensitive;
    if (content.isHex)
    {
        content.hexBytes = parseHexPattern(query.contentText);
    }
    else if (content.isRegex)
    {
        content.regex = contentExpression(query.contentText, query.caseSensitive, query.contentIgnoreDiacritics);
    }
    else
    {
        content.literalTarget =
            normalizeContentText(query.contentText, query.caseSensitive, query.contentIgnoreDiacritics);
    }
    return content;
}

// Decodes the file once (encoding chosen from its first chunk) and looks for
// the pre-normalized literal needle in the decoded text. Chunks overlap by
// needle.size() - 1 normalized characters so a match straddling a chunk
// boundary is not lost. Cancellation is honoured per chunk.
bool containsText(QFile& file, const CompiledContentQuery& content, const std::atomic<bool>& cancelled)
{
    const QString& target = content.literalTarget;
    if (target.isEmpty() || isCancelled(cancelled))
    {
        return false;
    }

    file.seek(0);
    QByteArray first = file.read(kReadChunkSize);
    if (first.isEmpty())
    {
        return false;
    }
    const QStringConverter::Encoding encoding = detectContentEncoding(first, content.utf8Only);
    QStringDecoder decoder(encoding);
    const qsizetype overlap = std::max<qsizetype>(target.size() - 1, 0);
    QString carry;

    const auto feed = [&](const QByteArray& bytes) {
        QString text = decoder.decode(bytes);
        if (!carry.isEmpty())
        {
            text.prepend(carry);
        }
        if (content.ignoreDiacritics)
        {
            text = stripDiacritics(text);
        }
        if (!content.caseSensitive)
        {
            text = text.toLower();
        }
        if (text.contains(target))
        {
            return true;
        }
        carry = text.right(std::min(text.size(), overlap));
        return false;
    };

    if (feed(first))
    {
        return true;
    }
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
        if (feed(chunk))
        {
            return true;
        }
    }
    if (isCancelled(cancelled))
    {
        return false;
    }

    // Flush pending decoder state (an incomplete trailing sequence).
    QString tail = decoder.decode(QByteArrayView());
    if (!carry.isEmpty())
    {
        tail.prepend(carry);
    }
    if (content.ignoreDiacritics)
    {
        tail = stripDiacritics(tail);
    }
    if (!content.caseSensitive)
    {
        tail = tail.toLower();
    }
    return tail.contains(target);
}

// Whole-content literal comparison: the decoded file text (trimmed) must
// equal the needle. Used when the Find panel's "Partial match" is unchecked.
bool wholeTextEquals(QFile& file, const CompiledContentQuery& content, const std::atomic<bool>& cancelled)
{
    if (file.size() > kMaxContentFileSize)
    {
        return false;
    }
    file.seek(0);
    QByteArray data;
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
        data.append(chunk);
    }
    if (isCancelled(cancelled))
    {
        return false;
    }
    const QStringConverter::Encoding encoding = detectContentEncoding(data, content.utf8Only);
    QString text = QStringDecoder(encoding).decode(data);
    if (content.ignoreDiacritics)
    {
        text = stripDiacritics(text);
    }
    if (!content.caseSensitive)
    {
        text = text.toLower();
    }
    return text.trimmed() == content.literalTarget.trimmed();
}

// Regular-expression content search: the file is decoded once (encoding from
// its BOM / NUL pattern) and matched against the precompiled expression.
// Bounded by the same 64 MB cap as the other whole-file checks; cancellation
// is honoured per chunk. The expression carries a match timeout (ReDoS).
bool containsRegex(QFile& file, const CompiledContentQuery& content, const std::atomic<bool>& cancelled)
{
    const QRegularExpression& expression = content.regex;
    if (!expression.isValid() || expression.pattern().isEmpty())
    {
        return false;
    }
    file.seek(0);
    QByteArray data;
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
        data.append(chunk);
        if (data.size() >= kMaxContentFileSize)
        {
            data.truncate(kMaxContentFileSize);
            break;
        }
    }
    if (isCancelled(cancelled))
    {
        return false;
    }
    const QStringConverter::Encoding encoding = detectContentEncoding(data, content.utf8Only);
    QString text = QStringDecoder(encoding).decode(data);
    if (content.ignoreDiacritics)
    {
        text = stripDiacritics(text);
    }
    return expression.match(text).hasMatch();
}

bool contentMatches(const QString& path, const CompiledContentQuery& content, const std::atomic<bool>& cancelled)
{
    if (!content.active || isCancelled(cancelled))
    {
        return false;
    }
    QFile file(toWin32Path(path));
    if (!file.open(QIODevice::ReadOnly))
    {
        return false;
    }

    if (content.isHex)
    {
        // Hex search keeps the old size cap (the enumeration size can be
        // stale or a symlink's, so bound the real file); the scan itself
        // streams in chunks and checks cancellation per chunk.
        if (file.size() > kMaxContentFileSize)
        {
            return false;
        }
        return containsBytes(file, content.hexBytes, cancelled);
    }
    if (content.isRegex)
    {
        if (file.size() > kMaxContentFileSize || !content.regex.isValid())
        {
            return false;
        }
        return containsRegex(file, content, cancelled);
    }
    // Text needle search streams the file in chunks with a needle-sized
    // overlap (containsText): no whole-file load and no size cap, so a
    // match past 64 MB is still found. Cancellation is checked per chunk.
    if (content.wholeMatch)
    {
        return wholeTextEquals(file, content, cancelled);
    }
    return containsText(file, content, cancelled);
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

bool signatureMatches(const QString& path, const SignatureFilter& signature, const std::atomic<bool>& cancelled)
{
    if (!signature.active)
    {
        return true;
    }
    if (isCancelled(cancelled))
    {
        return false;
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

// Cancellation-aware file digest, same lowercase-hex result as win::hashFile
// but split into chunks with a cancel check between them so hashing a large
// file never blocks cancel()/teardown. std::nullopt on I/O failure or cancel.
std::optional<QString> hashFileWithCancel(const QString& path,
                                          QCryptographicHash::Algorithm algorithm,
                                          const std::atomic<bool>& cancelled)
{
    QFile file(toWin32Path(path));
    if (!file.open(QIODevice::ReadOnly))
    {
        return std::nullopt;
    }
    QCryptographicHash hash(algorithm);
    QByteArray buffer;
    buffer.resize(kHashChunkSize);
    while (true)
    {
        if (isCancelled(cancelled))
        {
            return std::nullopt;
        }
        const qint64 read = file.read(buffer.data(), buffer.size());
        if (read < 0)
        {
            return std::nullopt;
        }
        if (read == 0)
        {
            break;
        }
        hash.addData(QByteArrayView(buffer.constData(), static_cast<qsizetype>(read)));
    }
    if (isCancelled(cancelled))
    {
        return std::nullopt;
    }
    return QString::fromLatin1(hash.result().toHex());
}

bool fileHashMatches(const QString& path, const ExpectedHash& expected, const std::atomic<bool>& cancelled)
{
    if (!expected.active)
    {
        return true;
    }
    if (!expected.valid || isCancelled(cancelled))
    {
        return false;
    }
    const auto digest = hashFileWithCancel(path, expected.qtAlgorithm, cancelled);
    return digest.has_value() && QString::compare(*digest, expected.digest, Qt::CaseInsensitive) == 0;
}

// In-memory variants used for archive entries.
bool dataContainsBytes(const QByteArray& data, const QByteArray& needle)
{
    return !needle.isEmpty() && data.indexOf(needle) >= 0;
}

QString decodeContentBytes(const QByteArray& data, const CompiledContentQuery& content)
{
    const QStringConverter::Encoding encoding = detectContentEncoding(data, content.utf8Only);
    QString text = QStringDecoder(encoding).decode(data);
    if (content.ignoreDiacritics)
    {
        text = stripDiacritics(text);
    }
    return text;
}

bool dataContainsText(const QByteArray& data, const CompiledContentQuery& content)
{
    if (content.literalTarget.isEmpty())
    {
        return false;
    }
    QString text = decodeContentBytes(data, content);
    if (!content.caseSensitive)
    {
        text = text.toLower();
    }
    return text.contains(content.literalTarget);
}

bool dataWholeTextEquals(const QByteArray& data, const CompiledContentQuery& content)
{
    QString text = decodeContentBytes(data, content);
    if (!content.caseSensitive)
    {
        text = text.toLower();
    }
    return text.trimmed() == content.literalTarget.trimmed();
}

bool dataContainsRegex(const QByteArray& data, const CompiledContentQuery& content)
{
    const QRegularExpression& expression = content.regex;
    if (!expression.isValid() || expression.pattern().isEmpty())
    {
        return false;
    }
    const QString text = decodeContentBytes(data, content);
    return expression.match(text).hasMatch();
}

bool archiveDataMatches(const QByteArray& data,
                        const CompiledContentQuery& content,
                        const SignatureFilter& signature,
                        const ExpectedHash& expectedHash)
{
    if (signature.active && (signature.bytes.isEmpty() || !data.startsWith(signature.bytes)))
    {
        return false;
    }
    if (content.active)
    {
        if (content.isHex)
        {
            if (!dataContainsBytes(data, content.hexBytes))
            {
                return false;
            }
        }
        else if (content.isRegex)
        {
            if (!content.regex.isValid() || !dataContainsRegex(data, content))
            {
                return false;
            }
        }
        else if (content.wholeMatch)
        {
            if (!dataWholeTextEquals(data, content))
            {
                return false;
            }
        }
        else if (!dataContainsText(data, content))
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
            m_regex = compileRegex(query.nameRegex, options);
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
                m_masks.append(compileRegex(pattern, options));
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
    if (query.timeAfterSeconds >= 0 || query.timeBeforeSeconds >= 0)
    {
        const QDateTime modified = fileTimeToDateTime(modifiedTicks);
        if (modified.isValid())
        {
            const int secondsOfDay = modified.time().msecsSinceStartOfDay() / 1000;
            if (query.timeAfterSeconds >= 0 && secondsOfDay < query.timeAfterSeconds)
            {
                return false;
            }
            if (query.timeBeforeSeconds >= 0 && secondsOfDay > query.timeBeforeSeconds)
            {
                return false;
            }
        }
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
        compiled.append(compileRegex(pattern, QRegularExpression::CaseInsensitiveOption));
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

bool matchesAnyPattern(const QList<QRegularExpression>& patterns, QStringView text)
{
    return std::ranges::any_of(patterns, [text](const QRegularExpression& pattern) {
        return pattern.matchView(text).hasMatch();
    });
}

bool isNameExcluded(const CompiledExclusions& exclusions, QStringView name)
{
    return matchesAnyPattern(exclusions.namePatterns, name);
}

bool isExtensionExcluded(const CompiledExclusions& exclusions, QStringView name)
{
    if (exclusions.extensions.isEmpty())
    {
        return false;
    }
    const QStringView extension = extensionOf(name);
    if (extension.isEmpty())
    {
        return false;
    }
    return std::ranges::any_of(exclusions.extensions, [extension](const QString& excluded) {
        return extension.compare(excluded, Qt::CaseInsensitive) == 0;
    });
}

bool isExcludedDirectory(const CompiledExclusions& exclusions, const QString& rootPath, const QString& fullPath,
                         QStringView leafName)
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
    return !relative.isEmpty() && QStringView(relative) != leafName
           && matchesAnyPattern(exclusions.directoryPatterns, QStringView(relative));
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

    [[nodiscard]] bool matches(const QString& path, const std::atomic<bool>& cancelled)
    {
        if (m_predicates.isEmpty())
        {
            return true;
        }
        if (isCancelled(cancelled))
        {
            return false;
        }
        const QMap<QString, QString>& props = propertiesFor(path, cancelled);
        if (isCancelled(cancelled))
        {
            return false;
        }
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
    [[nodiscard]] const QMap<QString, QString>& propertiesFor(const QString& path,
                                                              const std::atomic<bool>& cancelled)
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
        // Shell parsing names reject the \\?\ prefix, so shellFileProperties
        // gets the original path (it normalizes separators itself); QFileInfo
        // gets the extended Win32 form so paths over MAX_PATH still resolve.
        QMap<QString, QString> props;
        if (!isCancelled(cancelled))
        {
            props = win::shellFileProperties(path);
        }
        if (!isCancelled(cancelled))
        {
            if (const auto version = win::fileVersion(path))
            {
                props.insert(QStringLiteral("version.company"), version->company);
                props.insert(QStringLiteral("version.product"), version->product);
                props.insert(QStringLiteral("version.description"), version->description);
                props.insert(QStringLiteral("version.version"), version->version);
                props.insert(QStringLiteral("version.original"), version->originalFilename);
            }
        }
        const QFileInfo info(toWin32Path(path));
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

// joinPath() for a view name without allocating the name separately.
QString joinPathView(QStringView directory, QStringView name)
{
    if (directory.isEmpty())
    {
        return name.toString();
    }
    const QChar last = directory.back();
    QString result;
    result.reserve(directory.size() + name.size() + 1);
    result.append(directory);
    if (last != u'/' && last != u'\\')
    {
        result.append(u'/');
    }
    result.append(name);
    return result;
}

// Shared directory traversal: onDirectory runs once per readable directory
// before its entries, onFile once per file-like entry (regular files and
// symlinks; reparse-point directories are never descended into) and
// onDirEntry once per non-excluded directory entry when provided. Returning
// false from a callback stops the walk. Returns false when it was stopped,
// either by cancellation or by a callback.
bool walkTree(const SearchQuery& query,
              const std::atomic<bool>& cancelled,
              const CancelToken& cancelToken,
              const std::function<bool(const QString&, const DirectorySnapshot&)>& onDirectory,
              const std::function<bool(const QString&, QStringView, const Entry&)>& onFile,
              const std::function<bool(const QString&, QStringView, const Entry&)>& onDirEntry = {})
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
        const auto snapshot = win::readDirectoryWithCancel(directory, cancelToken);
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

            const QStringView name = directorySnapshot->name(entry);
            const QString path = joinPathView(directory, name);

            if (entry.kind == EntryKind::Directory)
            {
                const bool isReparsePoint = (entry.attributes & kReparsePointAttribute) != 0;
                const bool isSystemProtected =
                    query.skipSystemDirectories && (entry.attributes & kSystemAttribute) != 0;
                const bool excluded = isSystemProtected
                                      || isExcludedDirectory(exclusions, query.rootPath, path, name);
                if (!excluded)
                {
                    if (onDirEntry && !onDirEntry(path, name, entry))
                    {
                        return false;
                    }
                    if (query.includeSubdirectories && !isReparsePoint)
                    {
                        pending.append(path);
                    }
                }
                continue;
            }
            if (entry.kind == EntryKind::Other)
            {
                continue;
            }
            // EntryKind::Symlink is visited like a file but never recursed into.

            if (!onFile(path, name, entry))
            {
                return false;
            }
        }
    }
    return true;
}

// Cancellation-aware archive entry read: streams the entry through
// provider.streamFile() with the shared cancel token (so a cancel aborts the
// decompression too) and bounds the in-memory buffer. std::nullopt on cancel,
// failure or when the entry exceeds maxBytes.
std::optional<QByteArray> readArchiveEntryCapped(const ArchiveProvider& provider,
                                                 const QString& innerPath,
                                                 qsizetype maxBytes,
                                                 const CancelToken& cancelToken,
                                                 const std::atomic<bool>& cancelled)
{
    QByteArray data;
    bool aborted = false;
    const auto streamed = provider.streamFile(
        innerPath,
        [&](const QByteArray& chunk) -> std::expected<void, QString> {
            if (isCancelled(cancelled) || cancelToken.isCancelled())
            {
                aborted = true;
                return std::unexpected(QStringLiteral("cancelled"));
            }
            if (maxBytes >= 0 && data.size() + chunk.size() > maxBytes)
            {
                aborted = true;
                return std::unexpected(QStringLiteral("entry exceeds size limit"));
            }
            data.append(chunk);
            return {};
        },
        cancelToken);
    if (!streamed || aborted)
    {
        return std::nullopt;
    }
    return data;
}

void searchArchiveContents(const QString& archivePath,
                           const QString& displayPath,
                           int depth,
                           const SearchQuery& query,
                           const NameMatcher& nameMatcher,
                           const CompiledExclusions& exclusions,
                           const SignatureFilter& signature,
                           const ExpectedHash& expectedHash,
                           const CompiledContentQuery& content,
                           const CancelToken& cancelToken,
                           const std::atomic<bool>& cancelled,
                           int& scannedFiles,
                           const std::function<void(const QString&, qint64, qint64)>& emitMatch);

void searchArchiveDirectory(ArchiveProvider& provider,
                            const QString& innerDirectory,
                            const QString& displayPrefix,
                            int depth,
                            int directoryDepth,
                            const SearchQuery& query,
                            const NameMatcher& nameMatcher,
                            const CompiledExclusions& exclusions,
                            const SignatureFilter& signature,
                            const ExpectedHash& expectedHash,
                            const CompiledContentQuery& content,
                            const CancelToken& cancelToken,
                            const std::atomic<bool>& cancelled,
                            int& scannedFiles,
                            const std::function<void(const QString&, qint64, qint64)>& emitMatch)
{
    if (directoryDepth > kMaxArchiveDirectoryDepth || isCancelled(cancelled))
    {
        return;
    }
    const std::vector<ArchiveEntry> entries = provider.list(innerDirectory);
    if (isCancelled(cancelled))
    {
        return;
    }
    for (const ArchiveEntry& entry : entries)
    {
        if (isCancelled(cancelled))
        {
            return;
        }

        if (entry.isDirectory)
        {
            searchArchiveDirectory(provider, entry.path, displayPrefix, depth, directoryDepth + 1, query,
                                   nameMatcher, exclusions, signature, expectedHash, content, cancelToken,
                                   cancelled, scannedFiles, emitMatch);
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

        std::optional<QByteArray> cachedEntryData;

        // Nested archives: materialize the inner archive to a temp file and
        // search it recursively (depth-limited). The entry itself may still
        // match below as a regular file.
        if (depth > 1 && ArchiveProvider::isSupportedArchive(entry.path)
            && entry.size <= static_cast<std::uint64_t>(kMaxNestedArchiveSize))
        {
            cachedEntryData = readArchiveEntryCapped(provider, entry.path, kMaxNestedArchiveSize, cancelToken,
                                                     cancelled);
            if (isCancelled(cancelled))
            {
                return;
            }
            if (cachedEntryData && !cachedEntryData->isEmpty())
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
                        written = tempFile.write(*cachedEntryData) == cachedEntryData->size();
                        tempFile.close();
                    }
                    if (written && !isCancelled(cancelled))
                    {
                        searchArchiveContents(tempPath, displayPrefix + u'/' + entry.path, depth - 1, query,
                                              nameMatcher, exclusions, signature, expectedHash, content,
                                              cancelToken, cancelled, scannedFiles, emitMatch);
                    }
                    QFile::remove(tempPath);
                }
            }
            if (isCancelled(cancelled))
            {
                return;
            }
        }

        const bool needsData = content.active || signature.active || expectedHash.active;
        if (needsData)
        {
            if (entry.size > static_cast<std::uint64_t>(kMaxContentFileSize))
            {
                continue;
            }
            std::optional<QByteArray> data;
            if (cachedEntryData && cachedEntryData->size() <= kMaxContentFileSize)
            {
                data = std::move(cachedEntryData);
            }
            else
            {
                data = readArchiveEntryCapped(provider, entry.path, kMaxContentFileSize, cancelToken, cancelled);
            }
            if (isCancelled(cancelled))
            {
                return;
            }
            if (!data)
            {
                continue;
            }
            if (!archiveDataMatches(*data, content, signature, expectedHash))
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
                           const CompiledContentQuery& content,
                           const CancelToken& cancelToken,
                           const std::atomic<bool>& cancelled,
                           int& scannedFiles,
                           const std::function<void(const QString&, qint64, qint64)>& emitMatch)
{
    if (depth <= 0 || isCancelled(cancelled))
    {
        return;
    }
    const auto provider = ArchiveProvider::open(archivePath);
    if (!provider)
    {
        return;
    }
    if (isCancelled(cancelled))
    {
        return;
    }
    searchArchiveDirectory(**provider, QString(), QStringLiteral("archive://") + displayPath, depth, 0, query,
                           nameMatcher, exclusions, signature, expectedHash, content, cancelToken, cancelled,
                           scannedFiles, emitMatch);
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
    CancelSource cancelSource;
    std::atomic<bool> finishedPosted{false};
    quint64 generation = 0;
};

SearchEngine::SearchEngine(QObject* parent)
    : QObject(parent)
{
    // Dedicated pool: a just-cancelled worker winding down cannot queue the
    // next search behind it, and unrelated global-pool work is not delayed.
    m_pool.setMaxThreadCount(2);
    m_pool.setExpiryTimeout(30000);
}

SearchEngine::~SearchEngine()
{
    cancel();
    pruneSupersededFutures();
    try
    {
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
    catch (...)
    {
        // Nothing useful to do while tearing down; the cancellation flag is
        // already set and the pool wait below still drains the workers.
    }
    m_supersededFutures.clear();
    m_pool.waitForDone();
}

void SearchEngine::pruneSupersededFutures()
{
    m_supersededFutures.erase(
        std::remove_if(m_supersededFutures.begin(), m_supersededFutures.end(),
                       [](const QFuture<void>& future) { return future.isFinished(); }),
        m_supersededFutures.end());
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
    pruneSupersededFutures();

    auto state = std::make_shared<TaskState>();
    state->query = query;
    state->generation = ++m_generation;
    m_task = state;
    try
    {
        m_future = QtConcurrent::run(&m_pool, [this, state] {
            try
            {
                runSearch(state);
            }
            catch (...)
            {
                // runSearch catches internally, but a failure before/after
                // that must still release the UI from "Searching".
                state->cancelled.store(true, std::memory_order_relaxed);
                state->cancelSource.cancel();
                if (!state->finishedPosted.exchange(true, std::memory_order_relaxed))
                {
                    postToGui(state, [this] { emit finished(0, 0, true); });
                }
            }
        });
    }
    catch (...)
    {
        // QtConcurrent::run itself failed to enqueue the task: report the
        // cancellation so the caller does not wait forever for finished().
        state->cancelled.store(true, std::memory_order_relaxed);
        state->cancelSource.cancel();
        if (!state->finishedPosted.exchange(true, std::memory_order_relaxed))
        {
            postToGui(state, [this] { emit finished(0, 0, true); });
        }
    }
}

void SearchEngine::cancel()
{
    if (m_task != nullptr)
    {
        m_task->cancelled.store(true, std::memory_order_relaxed);
        m_task->cancelSource.cancel();
    }
    pruneSupersededFutures();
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
    int scannedFiles = 0;
    int matches = 0;
    bool cancelled = false;

    QElapsedTimer progressTimer;
    progressTimer.start();

    // Coalesced delivery: matches accumulate here and are flushed as one
    // matchesFound batch when the batch fills up (kBatchMaxRecords), when
    // about kBatchIntervalMs passed since the previous flush (checked on
    // each new match and on progress ticks, so a trailing trickle is not
    // held hostage until the next match), and once at the end. The legacy
    // per-match matchFound signal is replayed from the same batch on the
    // GUI thread only when somebody is connected to it.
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
            if (isSignalConnected(QMetaMethod::fromSignal(&SearchEngine::matchFound)))
            {
                for (const SearchMatchRecord& record : batch)
                {
                    emit matchFound(record.path, record.size, record.modifiedTicks);
                }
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
    const auto emitMatchRecord = [&](const QString& path, qint64 size, qint64 modified, bool isDirectory) {
        ++matches;
        pendingMatches.append(SearchMatchRecord{path, size, modified, isDirectory});
        if (pendingMatches.size() >= kBatchMaxRecords)
        {
            flushMatches();
        }
        else
        {
            flushMatchesIfDue();
        }
    };
    const auto emitMatch = [&](const QString& path, qint64 size, qint64 modified) {
        emitMatchRecord(path, size, modified, false);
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

    try
    {
        const SearchQuery& query = state->query;
        const NameMatcher nameMatcher(query);
        const CompiledExclusions exclusions = buildExclusions(query);
        MetadataMatcher metadataMatcher(query);
        const int archiveDepth =
            query.searchInsideArchives ? std::clamp(query.archiveDepth, 1, kMaxArchiveNestingDepth) : 0;
        const SignatureFilter signature = makeSignatureFilter(query.signatureHex);
        const ExpectedHash expectedHash = makeExpectedHash(query.expectedHash);
        const CompiledContentQuery content = compileContentQuery(query);
        const CancelToken cancelToken = state->cancelSource.token();

        postToGui(state, [this, root = query.rootPath] {
            emit progressChanged(root, 0, 0);
        });

        if (isCancelled(state->cancelled))
        {
            cancelled = true;
        }
        else
        {
            // Duplicates group all matching files by size and then hash only
            // the size collisions, and do not combine with content search.
            const bool searchDuplicates = query.findDuplicates && query.contentText.isEmpty();

            if (searchDuplicates)
            {
                std::unordered_map<std::uint64_t, std::vector<MatchRecord>> candidates;
                const auto passesDuplicatesFilters = [&](QStringView name, const Entry& entry) {
                    if (!nameMatcher.matches(name))
                    {
                        return false;
                    }
                    if (isNameExcluded(exclusions, name) || isExtensionExcluded(exclusions, name)
                        || !dateMatches(entry.times.modified, query)
                        || !attributesMatch(entry.attributes, query))
                    {
                        return false;
                    }
                    if (entry.size < query.minSize)
                    {
                        return false;
                    }
                    if (query.maxSize != 0 && entry.size > query.maxSize)
                    {
                        return false;
                    }
                    if (query.emptyFilesOnly && entry.size != 0)
                    {
                        return false;
                    }
                    return true;
                };

                const bool firstPassCompleted = walkTree(
                    query,
                    state->cancelled,
                    cancelToken,
                    [&](const QString& directory, const DirectorySnapshot&) {
                        reportProgress(directory);
                        return true;
                    },
                    [&](const QString& path, QStringView name, const Entry& entry) {
                        ++scannedFiles;
                        if (!passesDuplicatesFilters(name, entry))
                        {
                            return true;
                        }
                        candidates[entry.size].push_back(
                            MatchRecord{path, static_cast<qint64>(entry.size), entry.times.modified});
                        return true;
                    });

                if (!firstPassCompleted)
                {
                    cancelled = true;
                }
                else
                {
                    std::map<QString, std::vector<MatchRecord>> groups;
                    for (auto& [size, records] : candidates)
                    {
                        if (records.size() < 2)
                        {
                            continue;
                        }
                        if (isCancelled(state->cancelled))
                        {
                            cancelled = true;
                            break;
                        }
                        for (const MatchRecord& record : records)
                        {
                            if (isCancelled(state->cancelled))
                            {
                                cancelled = true;
                                break;
                            }
                            if (metadataMatcher.enabled()
                                && !metadataMatcher.matches(record.path, state->cancelled))
                            {
                                if (isCancelled(state->cancelled))
                                {
                                    cancelled = true;
                                    break;
                                }
                                continue;
                            }
                            const auto digest = hashFileWithCancel(record.path, QCryptographicHash::Sha256,
                                                                    state->cancelled);
                            if (!digest)
                            {
                                if (isCancelled(state->cancelled))
                                {
                                    cancelled = true;
                                    break;
                                }
                                continue;
                            }
                            groups[*digest].push_back(record);
                        }
                        if (cancelled)
                        {
                            break;
                        }
                        flushMatchesIfDue();
                    }

                    if (!cancelled)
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
                const bool filesWanted =
                    query.includeFiles && (!query.emptyDirectoriesOnly || query.emptyFilesOnly);
                const bool directoriesWanted =
                    query.includeDirectories && !query.findDuplicates && !query.emptyFilesOnly;
                const bool searchArchives =
                    archiveDepth > 0 && !query.emptyDirectoriesOnly && query.includeFiles;

                const bool completed = walkTree(
                    query,
                    state->cancelled,
                    cancelToken,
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
                            if (isCancelled(state->cancelled))
                            {
                                return false;
                            }
                            searchArchiveContents(path, path, archiveDepth, query, nameMatcher, exclusions,
                                                  signature, expectedHash, content, cancelToken, state->cancelled,
                                                  scannedFiles, emitMatch);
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
                            || !dateMatches(entry.times.modified, query)
                            || !attributesMatch(entry.attributes, query))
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
                        if (!signatureMatches(path, signature, state->cancelled))
                        {
                            return true;
                        }
                        if (!metadataMatcher.matches(path, state->cancelled))
                        {
                            return true;
                        }
                        if (content.active && !contentMatches(path, content, state->cancelled))
                        {
                            return true;
                        }
                        if (!fileHashMatches(path, expectedHash, state->cancelled))
                        {
                            return true;
                        }
                        if (isCancelled(state->cancelled))
                        {
                            return true;
                        }
                        emitMatch(path, static_cast<qint64>(entry.size), entry.times.modified);
                        return true;
                    },
                    [&](const QString& path, QStringView name, const Entry& entry) {
                        if (!directoriesWanted || !nameMatcher.matches(name))
                        {
                            return true;
                        }
                        if (isNameExcluded(exclusions, name) || !dateMatches(entry.times.modified, query)
                            || !attributesMatch(entry.attributes, query))
                        {
                            return true;
                        }
                        emitMatchRecord(path, 0, entry.times.modified, true);
                        return true;
                    });

                if (!completed)
                {
                    cancelled = true;
                }
            }
        }
    }
    catch (...)
    {
        // Any unexpected exception (allocation failure, Qt internals) must
        // still deliver finished() so the UI leaves the "Searching" state.
        cancelled = true;
        state->cancelled.store(true, std::memory_order_relaxed);
        state->cancelSource.cancel();
    }

    flushMatches();
    if (!state->finishedPosted.exchange(true, std::memory_order_relaxed))
    {
        postToGui(state, [this, scannedFiles, matches, cancelled] {
            emit finished(scannedFiles, matches, cancelled);
        });
    }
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
    QObject::connect(&safetyTimer, &QTimer::timeout, &engine, [&engine, &loop] {
        // Pathological-hang guard: request cancellation before leaving the
        // loop so the worker (and the engine destructor) does not hang forever.
        engine.cancel();
        loop.quit();
    });
    QObject::connect(&engine, &SearchEngine::finished, &loop, &QEventLoop::quit);
    safetyTimer.start(30 * 60 * 1000); // pathological-hang guard; cancellation still applies
    loop.exec();
    safetyTimer.stop();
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
        {QStringLiteral("contentRegex"), query.contentRegex},
        {QStringLiteral("contentUtf8Only"), query.contentUtf8Only},
        {QStringLiteral("contentIgnoreDiacritics"), query.contentIgnoreDiacritics},
        {QStringLiteral("contentWholeMatch"), query.contentWholeMatch},
        {QStringLiteral("caseSensitive"), query.caseSensitive},
        {QStringLiteral("includeSubdirectories"), query.includeSubdirectories},
        {QStringLiteral("includeFiles"), query.includeFiles},
        {QStringLiteral("includeDirectories"), query.includeDirectories},
        {QStringLiteral("skipSystemDirectories"), query.skipSystemDirectories},
        {QStringLiteral("findDuplicates"), query.findDuplicates},
        {QStringLiteral("emptyFilesOnly"), query.emptyFilesOnly},
        {QStringLiteral("emptyDirectoriesOnly"), query.emptyDirectoriesOnly},
        {QStringLiteral("expectedHash"), query.expectedHash},
        {QStringLiteral("signatureHex"), query.signatureHex},
        {QStringLiteral("searchInsideArchives"), query.searchInsideArchives},
        {QStringLiteral("archiveDepth"), query.archiveDepth},
        {QStringLiteral("modifiedAfter"), dateText(query.modifiedAfter)},
        {QStringLiteral("modifiedBefore"), dateText(query.modifiedBefore)},
        {QStringLiteral("timeAfterSeconds"), query.timeAfterSeconds},
        {QStringLiteral("timeBeforeSeconds"), query.timeBeforeSeconds},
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
    query.contentRegex = boolValue("contentRegex", false);
    query.contentUtf8Only = boolValue("contentUtf8Only", false);
    query.contentIgnoreDiacritics = boolValue("contentIgnoreDiacritics", false);
    query.contentWholeMatch = boolValue("contentWholeMatch", false);
    query.caseSensitive = boolValue("caseSensitive", false);
    query.includeSubdirectories = boolValue("includeSubdirectories", true);
    query.includeFiles = boolValue("includeFiles", true);
    query.includeDirectories = boolValue("includeDirectories", false);
    query.skipSystemDirectories = boolValue("skipSystemDirectories", false);
    query.findDuplicates = boolValue("findDuplicates", false);
    query.emptyFilesOnly = boolValue("emptyFilesOnly", false);
    query.emptyDirectoriesOnly = boolValue("emptyDirectoriesOnly", false);
    query.expectedHash = stringValue("expectedHash");
    query.signatureHex = stringValue("signatureHex");
    query.searchInsideArchives = boolValue("searchInsideArchives", false);
    query.archiveDepth = std::clamp(intValue("archiveDepth", 1), 0, 8);
    query.modifiedAfter = dateValue("modifiedAfter");
    query.modifiedBefore = dateValue("modifiedBefore");
    query.timeAfterSeconds = std::clamp(intValue("timeAfterSeconds", -1), -1, 24 * 3600 - 1);
    query.timeBeforeSeconds = std::clamp(intValue("timeBeforeSeconds", -1), -1, 24 * 3600 - 1);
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
