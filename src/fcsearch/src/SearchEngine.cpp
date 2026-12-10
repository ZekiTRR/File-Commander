#include "fcsearch/SearchEngine.h"

#include "fccore/DirectorySnapshot.h"
#include "fccore/Entry.h"
#include "fccore/PathUtils.h"
#include "fcwin/DirectoryReader.h"

#include <QElapsedTimer>
#include <QFile>
#include <QMetaObject>
#include <QRegularExpression>
#include <QStringConverter>
#include <QStringList>
#include <QThreadPool>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <optional>
#include <utility>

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

bool contentMatches(const QString& path, const SearchQuery& query, const std::atomic<bool>& cancelled)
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
        const QByteArray needle = parseHexPattern(query.contentText);
        return containsBytes(file, needle, cancelled);
    }
    if (containsText(file, query.contentText, query.caseSensitive, QStringConverter::Utf8, cancelled))
    {
        return true;
    }
    return containsText(file, query.contentText, query.caseSensitive, QStringConverter::Utf16LE, cancelled);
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
    int scannedFiles = 0;
    int matches = 0;
    bool cancelled = false;

    QElapsedTimer progressTimer;
    progressTimer.start();

    postToGui(state, [this, root = query.rootPath] {
        emit progressChanged(root, 0, 0);
    });

    QStringList pending;
    pending.append(query.rootPath);

    while (!pending.isEmpty())
    {
        if (isCancelled(state->cancelled))
        {
            cancelled = true;
            break;
        }

        const QString directory = pending.takeLast();
        const auto snapshot = win::readDirectory(directory);
        if (!snapshot)
        {
            continue; // unreadable directory: skip it and keep going
        }
        const DirectorySnapshotPtr& directorySnapshot = *snapshot;

        for (const Entry& entry : directorySnapshot->entries())
        {
            if (isCancelled(state->cancelled))
            {
                cancelled = true;
                break;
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
            // EntryKind::Symlink is matched like a file but never recursed into.

            ++scannedFiles;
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
            if (!query.contentText.isEmpty())
            {
                if (entry.size > static_cast<std::uint64_t>(kMaxContentFileSize))
                {
                    continue;
                }
                if (!contentMatches(path, query, state->cancelled))
                {
                    continue;
                }
            }

            ++matches;
            const qint64 size = static_cast<qint64>(entry.size);
            const qint64 modified = entry.times.modified;
            postToGui(state, [this, path, size, modified] {
                emit matchFound(path, size, modified);
            });
        }

        if (cancelled)
        {
            break;
        }

        if (progressTimer.elapsed() >= kProgressIntervalMs)
        {
            progressTimer.restart();
            postToGui(state, [this, directory, scannedFiles, matches] {
                emit progressChanged(directory, scannedFiles, matches);
            });
        }
    }

    postToGui(state, [this, scannedFiles, matches, cancelled] {
        emit finished(scannedFiles, matches, cancelled);
    });
}

} // namespace fc
