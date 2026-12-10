#include "fcsearch/SearchEngine.h"

#include "fccore/DirectorySnapshot.h"
#include "fccore/Entry.h"
#include "fccore/PathUtils.h"
#include "fcwin/DirectoryReader.h"
#include "fcwin/Hash.h"

// fcsearch does not link fpfs in its own CMake target, so the archive provider
// header is reached relative to this file; the final executable links fpfs
// through fcui.
#include "fpfs/ArchiveProvider.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QMetaObject>
#include <QRegularExpression>
#include <QStringConverter>
#include <QStringList>
#include <QStringView>
#include <QThreadPool>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fc {
namespace {

constexpr qint64 kMaxContentFileSize = 64LL * 1024 * 1024;
constexpr qsizetype kReadChunkSize = 1024 * 1024;
constexpr qint64 kProgressIntervalMs = 100;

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
    // The enumeration size can be stale or a symlink's; bound the real file.
    if (file.size() > kMaxContentFileSize)
    {
        return false;
    }

    if (query.contentIsHex)
    {
        return containsBytes(file, contentHex, cancelled);
    }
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
                if (query.includeSubdirectories && !isReparsePoint)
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

void searchArchiveDirectory(ArchiveProvider& provider,
                            const QString& innerDirectory,
                            const SearchQuery& query,
                            const NameMatcher& nameMatcher,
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
            searchArchiveDirectory(provider, entry.path, query, nameMatcher, signature, expectedHash,
                                   contentHex, cancelled, scannedFiles, emitMatch);
            continue;
        }

        ++scannedFiles;

        const qsizetype slash = entry.path.lastIndexOf(u'/');
        const QString name = slash >= 0 ? entry.path.mid(slash + 1) : entry.path;
        if (!nameMatcher.matches(name))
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

        const QString virtualPath =
            QStringLiteral("archive://") + provider.archivePath() + u'/' + entry.path;
        emitMatch(virtualPath, static_cast<qint64>(entry.size), entry.modifiedTicks);
    }
}

void searchArchiveContents(const QString& archivePath,
                           const SearchQuery& query,
                           const NameMatcher& nameMatcher,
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
    searchArchiveDirectory(**provider, QString(), query, nameMatcher, signature, expectedHash, contentHex,
                           cancelled, scannedFiles, emitMatch);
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
}

void SearchEngine::start(const SearchQuery& query)
{
    cancel();
    if (!m_future.isFinished())
    {
        m_future.waitForFinished();
    }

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
    QMetaObject::invokeMethod(
        this,
        [this, state, action = std::move(action)] {
            // Results from a superseded search are dropped.
            if (state->generation == m_generation)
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

    const auto reportProgress = [&](const QString& directory) {
        if (progressTimer.elapsed() < kProgressIntervalMs)
        {
            return;
        }
        progressTimer.restart();
        postToGui(state, [this, directory, scannedFiles, matches] {
            emit progressChanged(directory, scannedFiles, matches);
        });
    };

    const auto emitMatch = [&](const QString& path, qint64 size, qint64 modified) {
        ++matches;
        postToGui(state, [this, path, size, modified] {
            emit matchFound(path, size, modified);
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
        const bool searchArchives = query.searchInsideArchives && !query.emptyDirectoriesOnly;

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
                    searchArchiveContents(path, query, nameMatcher, signature, expectedHash, contentHex,
                                          state->cancelled, scannedFiles, emitMatch);
                    if (isCancelled(state->cancelled))
                    {
                        return false;
                    }
                }

                if (!filesWanted || !nameMatcher.matches(name))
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

    postToGui(state, [this, scannedFiles, matches, cancelled] {
        emit finished(scannedFiles, matches, cancelled);
    });
}

} // namespace fc
