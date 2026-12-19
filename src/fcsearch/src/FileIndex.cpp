#include "fcsearch/FileIndex.h"

#include "fccore/DirectorySnapshot.h"
#include "fccore/Entry.h"
#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fcwin/DirectoryChangeWatcher.h"
#include "fcwin/DirectoryReader.h"
#include "fcwin/FileMetadata.h"
#include "fcwin/ShellProperties.h"
#include "fcwin/UsnJournal.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMap>
#include <QMetaObject>
#include <QPointer>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QThreadPool>
#include <QUuid>
#include <QVariant>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <atomic>
#include <memory>
#include <utility>
#include <vector>

namespace fc {
namespace {

// Opens one QSQLITE connection for the duration of a single operation and
// removes it again on destruction. The connection is created, used, closed
// and removed on the calling thread only, so query() can safely run on any
// worker thread.
class SqlConnectionGuard final
{
public:
    explicit SqlConnectionGuard(const QString& databasePath)
        : m_connectionName(QStringLiteral("fcindex-") + QUuid::createUuid().toString())
        , m_database(QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connectionName))
    {
        m_database.setDatabaseName(databasePath);
    }

    ~SqlConnectionGuard()
    {
        if (m_database.isOpen())
        {
            m_database.close();
        }
        m_database = QSqlDatabase();
        QSqlDatabase::removeDatabase(m_connectionName);
    }

    SqlConnectionGuard(const SqlConnectionGuard&) = delete;
    SqlConnectionGuard& operator=(const SqlConnectionGuard&) = delete;

    [[nodiscard]] bool open()
    {
        if (!m_database.open())
        {
            return false;
        }
        // Wait briefly for a concurrent rebuild/update instead of failing
        // query() with SQLITE_BUSY the moment a write transaction is open.
        QSqlQuery pragma(m_database);
        pragma.exec(QStringLiteral("PRAGMA busy_timeout = 5000"));
        // WAL lets the UI read while the indexer writes and makes short
        // watermark updates much cheaper (no per-transaction fsync of the
        // whole rollback journal). NORMAL is the recommended durability
        // trade-off for WAL. Both are best-effort: a read-only or network
        // database may refuse them and still works as before.
        pragma.exec(QStringLiteral("PRAGMA journal_mode = WAL"));
        pragma.exec(QStringLiteral("PRAGMA synchronous = NORMAL"));
        return true;
    }

    [[nodiscard]] QSqlDatabase& database() noexcept
    {
        return m_database;
    }

private:
    QString m_connectionName;
    QSqlDatabase m_database;
};

bool isCancelRequested(const std::atomic<bool>* cancelled)
{
    return cancelled != nullptr && cancelled->load(std::memory_order_relaxed);
}

// Full recursive snapshot or an error: indexing must never treat the
// 250k-entry safety cap as a complete tree (the update path would then
// delete every row missing from the truncated prefix).
std::expected<DirectorySnapshotPtr, win::WinError> readCompleteTree(const QString& path,
                                                                    const CancelToken& cancel = {})
{
    auto result = win::readDirectoryRecursiveDetailed(path, cancel);
    if (!result)
    {
        return std::unexpected(result.error());
    }
    if (result->truncated)
    {
        return std::unexpected(
            win::WinError{0, QStringLiteral("Directory tree is too large to read completely: %1").arg(path)});
    }
    return result->snapshot;
}

// "<context>: <SQLite error text>" for queryChecked()/lastError().
QString sqlFailure(const QString& context, const QSqlError& error)
{
    const QString text = error.text().trimmed();
    return text.isEmpty() ? context : context + QStringLiteral(": ") + text;
}

// "<sha1-of-cleaned-lowercase-root>.db" -- the file name inside
// FileIndex::indexDirectory(). The hash itself is the whole location
// scheme: indexes always live under the exe-local index directory.
QString databaseFileNameForRoot(const QString& rootPath)
{
    const QString canonical =
        QDir::cleanPath(QDir::fromNativeSeparators(rootPath.trimmed())).toLower();
    const QString hex = QString::fromLatin1(
        QCryptographicHash::hash(canonical.toUtf8(), QCryptographicHash::Sha1).toHex());
    return hex + QStringLiteral(".db");
}

bool execStatement(QSqlDatabase& database, const QString& sql)
{
    QSqlQuery query(database);
    return query.exec(sql);
}

bool ensureSchema(QSqlDatabase& database)
{
    const QStringList statements = {
        QStringLiteral(
            "CREATE TABLE IF NOT EXISTS entries ("
            "path TEXT PRIMARY KEY, "
            "name TEXT, "
            "ext TEXT, "
            "size INTEGER, "
            "mtime INTEGER, "
            "attrs INTEGER, "
            "exif_datetime TEXT, "
            "exif_make TEXT, "
            "exif_model TEXT, "
            "img_width INTEGER, "
            "img_height INTEGER, "
            "audio_title TEXT, "
            "audio_artist TEXT, "
            "audio_album TEXT, "
            "audio_year INTEGER, "
            "version_company TEXT, "
            "version_product TEXT)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_entries_ext ON entries(ext)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_entries_mtime ON entries(mtime)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_entries_size ON entries(size)"),
        QStringLiteral("CREATE VIRTUAL TABLE IF NOT EXISTS entries_fts USING fts5(path, name, tokenize='trigram')"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS index_meta(key TEXT PRIMARY KEY, value TEXT)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS dirs(ref TEXT PRIMARY KEY, path TEXT)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_dirs_path ON dirs(path)"),
    };
    for (const QString& statement : statements)
    {
        if (!execStatement(database, statement))
        {
            return false;
        }
    }

    // Migrate pre-trigram databases: an entries_fts created with the
    // default unicode61 tokenizer cannot answer substring queries, so
    // recreate it with trigram and repopulate from entries.
    {
        QSqlQuery check(database);
        if (!check.prepare(QStringLiteral("SELECT sql FROM sqlite_master WHERE name = 'entries_fts'"))
            || !check.exec() || !check.next())
        {
            return false;
        }
        if (!check.value(0).toString().contains(QStringLiteral("trigram"), Qt::CaseInsensitive))
        {
            if (!execStatement(database, QStringLiteral("DROP TABLE IF EXISTS entries_fts"))
                || !execStatement(database,
                                  QStringLiteral("CREATE VIRTUAL TABLE entries_fts USING fts5(path, name, "
                                                 "tokenize='trigram')"))
                || !execStatement(database,
                                  QStringLiteral("INSERT INTO entries_fts(path, name) SELECT path, name FROM entries")))
            {
                return false;
            }
        }
    }
    return true;
}

struct ExistingEntry
{
    qint64 size = 0;
    qint64 mtime = 0;
    qint64 attrs = 0;
};

bool loadExistingEntries(QSqlDatabase& database, QHash<QString, ExistingEntry>& existing)
{
    QSqlQuery query(database);
    if (!query.prepare(QStringLiteral("SELECT path, size, mtime, attrs FROM entries")))
    {
        return false;
    }
    if (!query.exec())
    {
        return false;
    }
    while (query.next())
    {
        const QString path = query.value(0).toString();
        if (!path.isEmpty())
        {
            existing.insert(path,
                            ExistingEntry{query.value(1).toLongLong(), query.value(2).toLongLong(),
                                          query.value(3).toLongLong()});
        }
    }
    return true;
}

// ---- USN-journal hint state (index_meta / dirs tables) ----

constexpr quint32 kFileAttributeDirectory = 0x10; // FILE_ATTRIBUTE_DIRECTORY
constexpr quint32 kFileAttributeReparsePoint = 0x400; // FILE_ATTRIBUTE_REPARSE_POINT

QString metaKeyLastUsn()
{
    return QStringLiteral("lastUsn");
}
QString metaKeyJournalId()
{
    return QStringLiteral("usnJournalId");
}
QString metaKeyVolumeSerial()
{
    return QStringLiteral("rootVolumeSerial");
}

bool getMetaValue(QSqlDatabase& database, const QString& key, QString& value)
{
    QSqlQuery query(database);
    if (!query.prepare(QStringLiteral("SELECT value FROM index_meta WHERE key = ?")))
    {
        return false;
    }
    query.bindValue(0, key);
    if (!query.exec() || !query.next())
    {
        return false;
    }
    value = query.value(0).toString();
    return true;
}

bool setMetaValue(QSqlDatabase& database, const QString& key, const QString& value)
{
    QSqlQuery query(database);
    if (!query.prepare(QStringLiteral("INSERT OR REPLACE INTO index_meta(key, value) VALUES (?, ?)")))
    {
        return false;
    }
    query.bindValue(0, key);
    query.bindValue(1, value);
    return query.exec();
}

bool clearUsnMeta(QSqlDatabase& database)
{
    return execStatement(database,
                         QStringLiteral("DELETE FROM index_meta WHERE key IN "
                                        "('lastUsn', 'usnJournalId', 'rootVolumeSerial')"));
}

// Case-insensitive (Windows paths): path equals dir or lies under it.
bool isPathInsideOrEqual(const QString& path, const QString& dir)
{
    const QString p = path.toLower();
    const QString d = dir.toLower();
    if (p == d)
    {
        return true;
    }
    const QString prefix = d.endsWith(u'/') ? d : d + u'/';
    return p.startsWith(prefix);
}

// dir with a trailing separator, for prefix checks against paths exactly
// as stored by the walk that produced dir.
QString childPrefixOf(const QString& dir)
{
    return dir.endsWith(u'/') ? dir : dir + u'/';
}

// LIKE pattern (with ESCAPE '\') matching dir's children: the escaped
// child prefix plus '%'. Character-based, unlike substr() length math,
// which would miscount astral-plane characters in dir.
QString likePrefixPattern(const QString& dir)
{
    QString escaped;
    escaped.reserve(dir.size() + 4);
    for (const QChar ch : childPrefixOf(dir))
    {
        if (ch == u'\\' || ch == u'%' || ch == u'_')
        {
            escaped.append(u'\\');
        }
        escaped.append(ch);
    }
    escaped.append(u'%');
    return escaped;
}

struct JournalCapture
{
    bool ok = false;
    quint64 nextUsn = 0;
    quint64 journalId = 0;
    quint32 volumeSerial = 0;
};

// Queries the journal of the root's volume and cross-checks it against the
// root directory's own volume serial. The serial check rejects roots that
// live on a mounted volume under rootPathOf()'s host volume (journal and
// file references would then belong to different volumes). Must be called
// BEFORE the tree walk: the captured nextUsn is the watermark from which
// the next update replays, so changes made during the walk are not lost.
JournalCapture captureJournal(const QString& rootPath)
{
    const win::UsnQueryResult query = win::queryUsnJournal(rootPathOf(rootPath));
    if (!query.ok)
    {
        return {};
    }
    const auto rootRef = win::volumeFileReferenceOf(rootPath);
    if (!rootRef || rootRef->volumeSerial != query.volumeSerial)
    {
        return {};
    }
    return JournalCapture{true, query.nextUsn, query.journalId, query.volumeSerial};
}

bool storeJournalMeta(QSqlDatabase& database, const JournalCapture& capture)
{
    if (!capture.ok)
    {
        return clearUsnMeta(database);
    }
    return setMetaValue(database, metaKeyLastUsn(), QString::number(capture.nextUsn))
        && setMetaValue(database, metaKeyJournalId(), QString::number(capture.journalId))
        && setMetaValue(database, metaKeyVolumeSerial(), QString::number(capture.volumeSerial));
}

// One dirs row: ref key ("<volumeSerial>:<index>") and absolute path.
using DirRow = std::pair<QString, QString>;

// Collects VolumeFileRef -> path rows for the snapshot root itself plus
// every non-reparse directory in the snapshot. requiredSerial == 0 records
// every volume; otherwise only directories on that volume are recorded
// (junction/mount subtrees are not descended into by the reader anyway).
// The caller checks cancellation; collection simply stops early then.
QList<DirRow> collectDirRows(const std::atomic<bool>* cancelled,
                             const QString& snapshotRoot,
                             const DirectorySnapshot& snapshot,
                             quint32 requiredSerial)
{
    QList<DirRow> rows;
    const auto addRef = [&rows, requiredSerial](const QString& path) {
        const auto ref = win::volumeFileReferenceOf(path);
        if (ref && (requiredSerial == 0 || ref->volumeSerial == requiredSerial))
        {
            rows.append(DirRow{ref->toKey(), path});
        }
    };

    addRef(snapshotRoot);
    for (const Entry& entry : snapshot.entries())
    {
        if (cancelled != nullptr && cancelled->load(std::memory_order_relaxed))
        {
            break;
        }
        if (entry.kind != EntryKind::Directory
            || (entry.attributes & kFileAttributeReparsePoint) != 0)
        {
            continue;
        }
        const QString relativeName = snapshot.name(entry).toString();
        if (!relativeName.isEmpty())
        {
            addRef(joinPath(snapshotRoot, relativeName));
        }
    }
    return rows;
}

bool replaceDirsTable(QSqlDatabase& database, const QList<DirRow>& rows,
                      const std::atomic<bool>* cancelled)
{
    if (!execStatement(database, QStringLiteral("DELETE FROM dirs")))
    {
        return false;
    }
    QSqlQuery query(database);
    if (!query.prepare(QStringLiteral("INSERT OR REPLACE INTO dirs(ref, path) VALUES (?, ?)")))
    {
        return false;
    }
    for (const DirRow& row : rows)
    {
        if (cancelled != nullptr && cancelled->load(std::memory_order_relaxed))
        {
            return false;
        }
        query.bindValue(0, row.first);
        query.bindValue(1, row.second);
        if (!query.exec())
        {
            return false;
        }
    }
    return true;
}

// Drops directories nested inside another kept directory, shallowest first.
QList<QString> shallowestDirs(const QSet<QString>& dirs)
{
    QList<QString> sorted(dirs.begin(), dirs.end());
    std::sort(sorted.begin(), sorted.end(), [](const QString& a, const QString& b) {
        const qsizetype depthA = a.count(u'/');
        const qsizetype depthB = b.count(u'/');
        if (depthA != depthB)
        {
            return depthA < depthB;
        }
        if (a.size() != b.size())
        {
            return a.size() < b.size();
        }
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    QList<QString> kept;
    for (const QString& dir : sorted)
    {
        bool covered = false;
        for (const QString& ancestor : kept)
        {
            if (isPathInsideOrEqual(dir, ancestor))
            {
                covered = true;
                break;
            }
        }
        if (!covered)
        {
            kept.append(dir);
        }
    }
    return kept;
}

// One filesystem file, fully resolved for one entries row.
struct IndexRecord
{
    QString path; // full path, also the entries primary key
    QString name; // base file name
    QString ext;  // lowercase, without dot
    qint64 size = 0;
    qint64 mtime = 0;
    quint32 attrs = 0;
    QString exifDatetime;
    QString exifMake;
    QString exifModel;
    int imgWidth = 0;
    int imgHeight = 0;
    QString audioTitle;
    QString audioArtist;
    QString audioAlbum;
    int audioYear = 0;
    QString versionCompany;
    QString versionProduct;
};

struct IndexWorkParams
{
    QString rootPath;
    QString databasePath;
    bool rebuild = true;
    const std::atomic<bool>* cancelled = nullptr;
    CancelToken cancelToken; // preferred by directory readers (they poll it while enumerating)
    bool pathsUpdate = false; // runPathsIndexWork() instead of USN/full walk
    QStringList changedPaths; // updatePathsAsync() only
};

struct IndexWorkResult
{
    int count = 0;
    bool success = false;
};

bool isCancelled(const IndexWorkParams& params)
{
    return isCancelRequested(params.cancelled) || params.cancelToken.isCancelled();
}

bool isImageExtension(const QString& ext)
{
    return ext == QStringLiteral("jpg") || ext == QStringLiteral("jpeg") || ext == QStringLiteral("png")
        || ext == QStringLiteral("gif") || ext == QStringLiteral("bmp") || ext == QStringLiteral("webp")
        || ext == QStringLiteral("tif") || ext == QStringLiteral("tiff");
}

bool isAudioExtension(const QString& ext)
{
    return ext == QStringLiteral("mp3") || ext == QStringLiteral("wav") || ext == QStringLiteral("flac")
        || ext == QStringLiteral("ogg") || ext == QStringLiteral("m4a") || ext == QStringLiteral("aac")
        || ext == QStringLiteral("wma");
}

bool isVideoExtension(const QString& ext)
{
    return ext == QStringLiteral("mp4") || ext == QStringLiteral("mkv") || ext == QStringLiteral("avi")
        || ext == QStringLiteral("mov") || ext == QStringLiteral("wmv") || ext == QStringLiteral("webm");
}

bool isVersionedExtension(const QString& ext)
{
    return ext == QStringLiteral("exe") || ext == QStringLiteral("dll") || ext == QStringLiteral("msi");
}

int propertyInt(const QMap<QString, QString>& properties, const QString& key)
{
    bool ok = false;
    const int value = properties.value(key).toInt(&ok);
    return ok && value > 0 ? value : 0;
}

// Extension-gated metadata extraction. Only image/audio/video/versioned
// files pay for a shell/COM or version-resource read; everything else gets
// no metadata calls and stays fast. Runs on the worker thread --
// shellFileProperties initializes COM (MTA) per call when needed. The cancel
// flag is checked before each expensive shell/version call, and a cancelled
// call leaves the remaining metadata empty (the caller rolls back).
void extractMetadata(IndexRecord& record, const std::atomic<bool>* cancelled)
{
    if (isCancelRequested(cancelled))
    {
        return;
    }
    if (isImageExtension(record.ext))
    {
        const QMap<QString, QString> properties = win::shellFileProperties(record.path);
        record.exifDatetime = properties.value(QStringLiteral("exif.datetime"));
        if (record.exifDatetime.isEmpty())
        {
            record.exifDatetime = properties.value(QStringLiteral("shell.datetaken"));
        }
        record.exifMake = properties.value(QStringLiteral("exif.make"));
        record.exifModel = properties.value(QStringLiteral("exif.model"));
        record.imgWidth = propertyInt(properties, QStringLiteral("exif.width"));
        if (record.imgWidth == 0)
        {
            record.imgWidth = propertyInt(properties, QStringLiteral("shell.width"));
        }
        record.imgHeight = propertyInt(properties, QStringLiteral("exif.height"));
        if (record.imgHeight == 0)
        {
            record.imgHeight = propertyInt(properties, QStringLiteral("shell.height"));
        }
    }
    else if (isAudioExtension(record.ext))
    {
        if (isCancelRequested(cancelled))
        {
            return;
        }
        const QMap<QString, QString> properties = win::shellFileProperties(record.path);
        record.audioTitle = properties.value(QStringLiteral("audio.title"));
        record.audioArtist = properties.value(QStringLiteral("audio.artist"));
        record.audioAlbum = properties.value(QStringLiteral("audio.album"));
        record.audioYear = propertyInt(properties, QStringLiteral("audio.year"));
    }
    else if (isVideoExtension(record.ext))
    {
        if (isCancelRequested(cancelled))
        {
            return;
        }
        const QMap<QString, QString> properties = win::shellFileProperties(record.path);
        record.imgWidth = propertyInt(properties, QStringLiteral("media.width"));
        if (record.imgWidth == 0)
        {
            record.imgWidth = propertyInt(properties, QStringLiteral("exif.width"));
        }
        if (record.imgWidth == 0)
        {
            record.imgWidth = propertyInt(properties, QStringLiteral("shell.width"));
        }
        record.imgHeight = propertyInt(properties, QStringLiteral("media.height"));
        if (record.imgHeight == 0)
        {
            record.imgHeight = propertyInt(properties, QStringLiteral("exif.height"));
        }
        if (record.imgHeight == 0)
        {
            record.imgHeight = propertyInt(properties, QStringLiteral("shell.height"));
        }
        // exif.datetime already falls back to System.Media.DateEncoded
        // (DateEncoded) inside shellFileProperties.
        record.exifDatetime = properties.value(QStringLiteral("exif.datetime"));
        if (record.exifDatetime.isEmpty())
        {
            record.exifDatetime = properties.value(QStringLiteral("shell.datetaken"));
        }
    }
    else if (isVersionedExtension(record.ext))
    {
        if (isCancelRequested(cancelled))
        {
            return;
        }
        if (const auto version = win::fileVersion(record.path))
        {
            record.versionCompany = version->company;
            record.versionProduct = version->product;
        }
    }
}

void bindRecord(QSqlQuery& query, const IndexRecord& record)
{
    query.bindValue(0, record.path);
    query.bindValue(1, record.name);
    query.bindValue(2, record.ext);
    query.bindValue(3, record.size);
    query.bindValue(4, record.mtime);
    query.bindValue(5, static_cast<qint64>(record.attrs));
    query.bindValue(6, record.exifDatetime);
    query.bindValue(7, record.exifMake);
    query.bindValue(8, record.exifModel);
    query.bindValue(9, record.imgWidth);
    query.bindValue(10, record.imgHeight);
    query.bindValue(11, record.audioTitle);
    query.bindValue(12, record.audioArtist);
    query.bindValue(13, record.audioAlbum);
    query.bindValue(14, record.audioYear);
    query.bindValue(15, record.versionCompany);
    query.bindValue(16, record.versionProduct);
}

constexpr const char* kEntryColumns =
    "(path, name, ext, size, mtime, attrs, exif_datetime, exif_make, exif_model, "
    "img_width, img_height, audio_title, audio_artist, audio_album, audio_year, "
    "version_company, version_product) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)";

struct UsnAttemptResult
{
    bool handled = false; // false: caller must fall back to the full walk
    IndexWorkResult result;
};

// Incremental update from the USN journal. Reads the stored watermark and
// journal identity, replays records since the watermark, maps them to
// affected directories via the dirs table, and rescans only those subtrees
// (delete entries under each, then re-index). Returns handled == false --
// before anything is mutated, or after rolling back -- whenever the journal
// is unavailable/changed, a record cannot be attributed to a directory
// inside the root, or any I/O/SQL step fails; the caller then runs the
// unchanged full-walk update. Cancellation returns handled with failure.
UsnAttemptResult tryUsnIndexUpdate(const IndexWorkParams& params)
{
    if (isCancelled(params))
    {
        return UsnAttemptResult{true, {}};
    }

    SqlConnectionGuard connection(params.databasePath);
    if (!connection.open() || !ensureSchema(connection.database()))
    {
        return {};
    }
    QSqlDatabase& database = connection.database();

    QString lastUsnText;
    QString journalIdText;
    QString volumeSerialText;
    if (!getMetaValue(database, metaKeyLastUsn(), lastUsnText) || lastUsnText.isEmpty()
        || !getMetaValue(database, metaKeyJournalId(), journalIdText) || journalIdText.isEmpty()
        || !getMetaValue(database, metaKeyVolumeSerial(), volumeSerialText)
        || volumeSerialText.isEmpty())
    {
        return {}; // no watermark (index predates USN hints, or no journal then)
    }
    bool parseOk = false;
    const quint64 lastUsn = lastUsnText.toULongLong(&parseOk);
    if (!parseOk)
    {
        return {};
    }
    const quint64 storedJournalId = journalIdText.toULongLong(&parseOk);
    if (!parseOk)
    {
        return {};
    }
    const quint32 storedVolumeSerial = volumeSerialText.toUInt(&parseOk);
    if (!parseOk)
    {
        return {};
    }

    const auto rootRef = win::volumeFileReferenceOf(params.rootPath);
    if (!rootRef || rootRef->volumeSerial != storedVolumeSerial)
    {
        return {};
    }
    const QString volumeRoot = rootPathOf(params.rootPath);
    const win::UsnQueryResult journalNow = win::queryUsnJournal(volumeRoot);
    if (!journalNow.ok || journalNow.journalId != storedJournalId
        || journalNow.volumeSerial != storedVolumeSerial || journalNow.nextUsn < lastUsn)
    {
        return {}; // journal missing, recreated, or wrapped past the watermark
    }
    const win::UsnQueryResult readResult = win::readUsnSince(volumeRoot, lastUsn);
    if (!readResult.ok || readResult.journalId != storedJournalId
        || readResult.volumeSerial != storedVolumeSerial || readResult.nextUsn < lastUsn)
    {
        return {};
    }

    if (readResult.records.empty())
    {
        if (isCancelled(params))
        {
            return UsnAttemptResult{true, {}};
        }
        if (!database.transaction())
        {
            return {};
        }
        if (!setMetaValue(database, metaKeyLastUsn(),
                          QString::number(static_cast<qulonglong>(readResult.nextUsn))))
        {
            database.rollback();
            return {};
        }
        if (!database.commit())
        {
            database.rollback();
            return {};
        }
        return UsnAttemptResult{true, IndexWorkResult{0, true}};
    }

    // Known directories by file-reference index (one volume: the serial was
    // validated above, so the index alone is a sufficient key here).
    QHash<quint64, QString> dirPathByRef;
    {
        QSqlQuery query(database);
        if (!query.prepare(QStringLiteral("SELECT ref, path FROM dirs")) || !query.exec())
        {
            return {};
        }
        while (query.next())
        {
            const QString key = query.value(0).toString();
            const QString path = query.value(1).toString();
            const qsizetype colon = key.lastIndexOf(u':');
            if (colon < 0 || path.isEmpty() || !isPathInsideOrEqual(path, params.rootPath))
            {
                continue;
            }
            bool refOk = false;
            const quint32 rowSerial = key.left(colon).toUInt(&refOk);
            if (!refOk || rowSerial != storedVolumeSerial)
            {
                continue; // foreign-volume row: cannot attribute safely
            }
            const quint64 index = key.mid(colon + 1).toULongLong(&refOk);
            if (refOk)
            {
                dirPathByRef.insert(index, path);
            }
        }
    }
    if (dirPathByRef.isEmpty())
    {
        return {};
    }

    // Attribute every record to its parent directory. Records are in
    // journal order, so a directory created in this window is known by the
    // time records inside it appear; the extra passes also resolve any
    // out-of-order chains (e.g. a rename landing after a child record).
    // Anything still unattributed might belong inside the root through a
    // directory we failed to record, so the whole update falls back.
    QVector<char> attributed(readResult.records.size(), 0);
    QSet<QString> affectedSet;
    qsizetype remaining = static_cast<qsizetype>(readResult.records.size());
    while (remaining > 0)
    {
        bool progress = false;
        for (qsizetype i = 0; i < static_cast<qsizetype>(readResult.records.size()); ++i)
        {
            if (attributed.at(i) != 0)
            {
                continue;
            }
            const win::UsnRecord& record = readResult.records[static_cast<std::size_t>(i)];
            const auto parentIt = dirPathByRef.constFind(record.parentRef);
            if (parentIt == dirPathByRef.constEnd())
            {
                continue;
            }
            attributed[i] = 1;
            --remaining;
            progress = true;
            const QString parentPath = parentIt.value();
            affectedSet.insert(parentPath);
            if ((record.attributes & kFileAttributeDirectory) != 0 && !record.name.isEmpty())
            {
                dirPathByRef.insert(record.fileRef, joinPath(parentPath, record.name));
            }
        }
        if (!progress)
        {
            break;
        }
    }
    if (remaining > 0)
    {
        return {}; // unattributable record in the window: play safe
    }

    // An affected directory may itself have been deleted (its contents'
    // records name it as parent); climb to the nearest surviving ancestor
    // so its parent subtree rescan (and dirs refresh) covers the deletion.
    QSet<QString> expandedSet;
    for (const QString& dir : affectedSet)
    {
        QString current = dir;
        while (!QFileInfo::exists(current))
        {
            if (current == params.rootPath)
            {
                break;
            }
            const QString parent = parentDirectory(current);
            if (parent.isEmpty() || parent == current)
            {
                current.clear();
                break;
            }
            current = parent;
        }
        if (current.isEmpty() || !isPathInsideOrEqual(current, params.rootPath))
        {
            return {};
        }
        expandedSet.insert(current);
    }
    const QList<QString> affectedDirs = shallowestDirs(expandedSet);
    if (affectedDirs.isEmpty())
    {
        return {};
    }

    // Snapshot every affected subtree before mutating anything, so a read
    // failure here still falls back cleanly.
    struct SubtreePlan
    {
        QString dir;
        DirectorySnapshotPtr snapshot;
        QList<DirRow> dirRows;
    };
    QList<SubtreePlan> plans;
    for (const QString& dir : affectedDirs)
    {
        if (isCancelled(params))
        {
            return UsnAttemptResult{true, {}};
        }
        const auto snapshotResult = readCompleteTree(dir, params.cancelToken);
        if (!snapshotResult)
        {
            return {};
        }
        SubtreePlan plan;
        plan.dir = dir;
        plan.snapshot = *snapshotResult;
        plan.dirRows = collectDirRows(params.cancelled, dir, *plan.snapshot, storedVolumeSerial);
        if (isCancelled(params))
        {
            return UsnAttemptResult{true, {}};
        }
        plans.append(std::move(plan));
    }

    if (!database.transaction())
    {
        return {};
    }
    const auto rollbackFallback = [&database]() {
        database.rollback();
        return UsnAttemptResult{};
    };
    const auto rollbackFailure = [&database]() {
        database.rollback();
        return UsnAttemptResult{true, {}};
    };

    QSqlQuery entryInsertQuery(database);
    if (!entryInsertQuery.prepare(QStringLiteral("INSERT OR REPLACE INTO entries")
                                  + QString::fromLatin1(kEntryColumns)))
    {
        return rollbackFallback();
    }
    QSqlQuery ftsInsertQuery(database);
    if (!ftsInsertQuery.prepare(QStringLiteral("INSERT INTO entries_fts(path, name) VALUES (?, ?)")))
    {
        return rollbackFallback();
    }
    QSqlQuery ftsDeleteQuery(database);
    if (!ftsDeleteQuery.prepare(QStringLiteral("DELETE FROM entries_fts WHERE path = ?")))
    {
        return rollbackFallback();
    }
    QSqlQuery entryDeleteQuery(database);
    if (!entryDeleteQuery.prepare(QStringLiteral("DELETE FROM entries WHERE path = ?")))
    {
        return rollbackFallback();
    }
    QSqlQuery dirsDeleteQuery(database);
    if (!dirsDeleteQuery.prepare(
            QStringLiteral("DELETE FROM dirs WHERE path = ? OR path LIKE ? ESCAPE '\\'")))
    {
        return rollbackFallback();
    }
    QSqlQuery dirsInsertQuery(database);
    if (!dirsInsertQuery.prepare(
            QStringLiteral("INSERT OR REPLACE INTO dirs(ref, path) VALUES (?, ?)")))
    {
        return rollbackFallback();
    }

    int changedCount = 0;

    // Delete everything currently indexed under each affected directory.
    // The FTS rows go by exact path (FTS5 restricts DELETE expressions).
    for (const SubtreePlan& plan : plans)
    {
        if (isCancelled(params))
        {
            return rollbackFailure();
        }
        const QString prefixPattern = likePrefixPattern(plan.dir);
        QStringList doomedPaths;
        {
            QSqlQuery selectQuery(database);
            if (!selectQuery.prepare(
                    QStringLiteral("SELECT path FROM entries WHERE path = ? "
                                   "OR path LIKE ? ESCAPE '\\'")))
            {
                return rollbackFallback();
            }
            selectQuery.bindValue(0, plan.dir);
            selectQuery.bindValue(1, prefixPattern);
            if (!selectQuery.exec())
            {
                return rollbackFallback();
            }
            while (selectQuery.next())
            {
                doomedPaths.append(selectQuery.value(0).toString());
            }
        }
        for (const QString& doomed : doomedPaths)
        {
            entryDeleteQuery.bindValue(0, doomed);
            if (!entryDeleteQuery.exec())
            {
                return rollbackFallback();
            }
            ftsDeleteQuery.bindValue(0, doomed);
            if (!ftsDeleteQuery.exec())
            {
                return rollbackFallback();
            }
            ++changedCount;
        }
        dirsDeleteQuery.bindValue(0, plan.dir);
        dirsDeleteQuery.bindValue(1, prefixPattern);
        if (!dirsDeleteQuery.exec())
        {
            return rollbackFallback();
        }
    }

    // Re-index each affected subtree from its snapshot.
    for (const SubtreePlan& plan : plans)
    {
        for (const Entry& entry : plan.snapshot->entries())
        {
            if (isCancelled(params))
            {
                return rollbackFailure();
            }
            if (entry.kind != EntryKind::File && entry.kind != EntryKind::Symlink)
            {
                continue;
            }
            const QString relativeName = plan.snapshot->name(entry).toString();
            if (relativeName.isEmpty())
            {
                continue;
            }
            const QString fullPath = joinPath(plan.dir, relativeName);

            IndexRecord record;
            record.path = fullPath;
            const qsizetype slash = relativeName.lastIndexOf(u'/');
            record.name = slash >= 0 ? relativeName.mid(slash + 1) : relativeName;
            record.ext = QFileInfo(fullPath).suffix().toLower();
            record.size = static_cast<qint64>(entry.size);
            record.mtime = entry.times.modified;
            record.attrs = entry.attributes;
            extractMetadata(record, params.cancelled);

            bindRecord(entryInsertQuery, record);
            if (!entryInsertQuery.exec())
            {
                return rollbackFallback();
            }
            ftsInsertQuery.bindValue(0, fullPath);
            ftsInsertQuery.bindValue(1, record.name);
            if (!ftsInsertQuery.exec())
            {
                return rollbackFallback();
            }
            ++changedCount;
        }
    }

    // Refresh dirs rows for the rescanned subtrees, then advance the
    // watermark. Watermark advancement and the subtree changes commit (or
    // roll back) together, so a crash cannot lose journal records.
    for (const SubtreePlan& plan : plans)
    {
        for (const DirRow& row : plan.dirRows)
        {
            if (isCancelled(params))
            {
                return rollbackFailure();
            }
            dirsInsertQuery.bindValue(0, row.first);
            dirsInsertQuery.bindValue(1, row.second);
            if (!dirsInsertQuery.exec())
            {
                return rollbackFallback();
            }
        }
    }
    if (isCancelled(params))
    {
        return rollbackFailure();
    }
    if (!setMetaValue(database, metaKeyLastUsn(),
                      QString::number(static_cast<qulonglong>(readResult.nextUsn)))
        || !setMetaValue(database, metaKeyJournalId(),
                         QString::number(static_cast<qulonglong>(storedJournalId)))
        || !setMetaValue(database, metaKeyVolumeSerial(), QString::number(storedVolumeSerial)))
    {
        return rollbackFallback();
    }
    if (!database.commit())
    {
        database.rollback();
        return {};
    }
    return UsnAttemptResult{true, IndexWorkResult{changedCount, true}};
}

// The full-walk rebuild/update worker body (the fallback for updates, and
// the only path for rebuilds). Returns the entry count (rebuild) or the
// changed count -- inserted + updated + deleted (update) -- plus success.
IndexWorkResult runFullIndexWork(const IndexWorkParams& params)
{
    if (params.rootPath.isEmpty() || params.databasePath.isEmpty() || params.cancelled == nullptr
        || isCancelled(params))
    {
        return {};
    }

    // Capture the journal watermark before the walk (see captureJournal):
    // changes made during the walk then have USNs >= this value and are
    // replayed by the next update, instead of being silently incorporated
    // into the snapshot under a stale watermark.
    const JournalCapture journalCapture = captureJournal(params.rootPath);

    // Exactly one recursive snapshot per rebuild/update. Names are paths
    // relative to the root with '/' separators. A failed root read aborts
    // before the existing index is touched.
    const auto snapshotResult = readCompleteTree(params.rootPath, params.cancelToken);
    if (!snapshotResult || isCancelled(params))
    {
        return {};
    }
    const DirectorySnapshotPtr& snapshot = *snapshotResult;

    QDir().mkpath(FileIndex::indexDirectory());

    SqlConnectionGuard connection(params.databasePath);
    if (!connection.open())
    {
        return {};
    }
    QSqlDatabase& database = connection.database();

    if (params.rebuild)
    {
        if (!execStatement(database, QStringLiteral("DROP TABLE IF EXISTS entries"))
            || !execStatement(database, QStringLiteral("DROP TABLE IF EXISTS entries_fts")))
        {
            return {};
        }
    }
    if (!ensureSchema(database))
    {
        return {};
    }

    QHash<QString, ExistingEntry> existing;
    if (!params.rebuild && !loadExistingEntries(database, existing))
    {
        return {};
    }

    // Directory file-references for the USN hint, resolved from the same
    // snapshot (outside the transaction, so handle opens do not extend it).
    const QList<DirRow> dirRows = collectDirRows(params.cancelled, params.rootPath, *snapshot,
                                                 journalCapture.ok ? journalCapture.volumeSerial : 0);
    if (isCancelled(params))
    {
        return {};
    }

    if (!database.transaction())
    {
        return {};
    }
    const auto rollback = [&database]() {
        database.rollback();
        return IndexWorkResult{};
    };

    QSqlQuery insertQuery(database);
    const QString insertSql = params.rebuild
        ? QStringLiteral("INSERT INTO entries") + QString::fromLatin1(kEntryColumns)
        : QStringLiteral("INSERT OR REPLACE INTO entries") + QString::fromLatin1(kEntryColumns);
    if (!insertQuery.prepare(insertSql))
    {
        return rollback();
    }

    QSqlQuery ftsInsertQuery(database);
    if (!ftsInsertQuery.prepare(QStringLiteral("INSERT INTO entries_fts(path, name) VALUES (?, ?)")))
    {
        return rollback();
    }

    QSqlQuery ftsDeleteQuery(database);
    if (!ftsDeleteQuery.prepare(QStringLiteral("DELETE FROM entries_fts WHERE path = ?")))
    {
        return rollback();
    }

    QSqlQuery entryDeleteQuery(database);
    if (!params.rebuild
        && !entryDeleteQuery.prepare(QStringLiteral("DELETE FROM entries WHERE path = ?")))
    {
        return rollback();
    }

    // Replace the whole dirs map from this walk and store the pre-walk
    // journal watermark (or clear stale USN state when no journal could be
    // captured). Both commit atomically with the entries below.
    if (!replaceDirsTable(database, dirRows, params.cancelled)
        || !storeJournalMeta(database, journalCapture))
    {
        return rollback();
    }

    QSet<QString> seen;
    seen.reserve(static_cast<qsizetype>(snapshot->size()));
    int resultCount = 0;

    for (const Entry& entry : snapshot->entries())
    {
        if (isCancelled(params))
        {
            return rollback();
        }
        // Files only (symlinks to files included, like SearchEngine);
        // directories derive from file paths and are not indexed.
        if (entry.kind != EntryKind::File && entry.kind != EntryKind::Symlink)
        {
            continue;
        }

        const QString relativeName = snapshot->name(entry).toString();
        if (relativeName.isEmpty())
        {
            continue;
        }
        const QString fullPath = joinPath(params.rootPath, relativeName);
        seen.insert(fullPath);

        const auto existingIt = existing.find(fullPath);
        const bool existed = existingIt != existing.end();
        if (!params.rebuild && existed)
        {
            const ExistingEntry& old = existingIt.value();
            if (old.size == static_cast<qint64>(entry.size) && old.mtime == entry.times.modified
                && old.attrs == static_cast<qint64>(entry.attributes))
            {
                continue; // unchanged: keep the row (and its metadata) as-is
            }
        }

        IndexRecord record;
        record.path = fullPath;
        const qsizetype slash = relativeName.lastIndexOf(u'/');
        record.name = slash >= 0 ? relativeName.mid(slash + 1) : relativeName;
        record.ext = QFileInfo(fullPath).suffix().toLower();
        record.size = static_cast<qint64>(entry.size);
        record.mtime = entry.times.modified;
        record.attrs = entry.attributes;
        extractMetadata(record, params.cancelled);

        bindRecord(insertQuery, record);
        if (!insertQuery.exec())
        {
            return rollback();
        }

        if (!params.rebuild && existed)
        {
            ftsDeleteQuery.bindValue(0, fullPath);
            if (!ftsDeleteQuery.exec())
            {
                return rollback();
            }
        }
        ftsInsertQuery.bindValue(0, fullPath);
        ftsInsertQuery.bindValue(1, record.name);
        if (!ftsInsertQuery.exec())
        {
            return rollback();
        }
        ++resultCount;
    }

    if (!params.rebuild)
    {
        for (auto it = existing.constBegin(); it != existing.constEnd(); ++it)
        {
            if (seen.contains(it.key()))
            {
                continue;
            }
            if (isCancelled(params))
            {
                return rollback();
            }
            entryDeleteQuery.bindValue(0, it.key());
            if (!entryDeleteQuery.exec())
            {
                return rollback();
            }
            ftsDeleteQuery.bindValue(0, it.key());
            if (!ftsDeleteQuery.exec())
            {
                return rollback();
            }
            ++resultCount;
        }
    }

    if (!database.commit())
    {
        database.rollback();
        return {};
    }
    return IndexWorkResult{resultCount, true};
}

// Incremental update restricted to explicit changed paths (the
// updatePathsAsync() worker). Each affected path is resolved against the
// live filesystem before any mutation: an existing directory is rescanned
// as a subtree, an existing file (or symlink to one) is re-read through
// its parent snapshot so size/mtime/attrs match the full walk exactly,
// and anything else (deleted, broken symlink, symlink to a directory,
// file reported as a directory in the parent snapshot) deletes its
// indexed rows. Nested paths collapse to the shallowest ancestor. All
// mutations commit atomically; the USN watermark is deliberately left
// untouched -- the paths applied here are also in the journal since the
// watermark, and replaying them idempotently is harmless.
IndexWorkResult runPathsIndexWork(const IndexWorkParams& params)
{
    if (params.rootPath.isEmpty() || params.databasePath.isEmpty() || params.cancelled == nullptr
        || isCancelled(params))
    {
        return {};
    }

    QStringList normalized;
    for (const QString& rawPath : params.changedPaths)
    {
        if (isCancelled(params))
        {
            return {};
        }
        QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(rawPath.trimmed()));
        if (cleaned.isEmpty())
        {
            continue;
        }
        if (!QDir::isAbsolutePath(cleaned))
        {
            cleaned = QDir::cleanPath(joinPath(params.rootPath, cleaned));
        }
        if (!isPathInsideOrEqual(cleaned, params.rootPath)
            || normalized.contains(cleaned, Qt::CaseInsensitive))
        {
            continue;
        }
        normalized.append(cleaned);
    }
    QSet<QString> normalizedSet;
    for (const QString& path : normalized)
    {
        normalizedSet.insert(path);
    }
    const QList<QString> affectedDirs = shallowestDirs(normalizedSet);
    if (affectedDirs.isEmpty())
    {
        return IndexWorkResult{0, true};
    }

    struct PathPlan
    {
        enum class Kind {
            Missing,
            File,
            Directory,
        };

        QString path;
        Kind kind = Kind::Missing;
        DirectorySnapshotPtr snapshot; // Directory: subtree at path
        IndexRecord fileRecord;        // File only
        QList<DirRow> dirRows;         // Directory only
    };

    QList<PathPlan> plans;
    QHash<QString, DirectorySnapshotPtr> parentSnapshots;
    for (const QString& path : affectedDirs)
    {
        if (isCancelled(params))
        {
            return {};
        }
        PathPlan plan;
        plan.path = path;
        const QFileInfo info(path);
        if (info.exists() && info.isDir() && !info.isSymLink())
        {
            const auto snapshotResult = readCompleteTree(path, params.cancelToken);
            if (!snapshotResult)
            {
                return {};
            }
            plan.kind = PathPlan::Kind::Directory;
            plan.snapshot = *snapshotResult;
            plan.dirRows = collectDirRows(params.cancelled, path, *plan.snapshot, 0);
        }
        else if (info.exists() && !info.isDir())
        {
            const QString parent = parentDirectory(path);
            DirectorySnapshotPtr parentSnapshot = parentSnapshots.value(parent);
            if (!parentSnapshot)
            {
                const auto snapshotResult =
                    win::readDirectoryWithCancel(parent.isEmpty() ? params.rootPath : parent, params.cancelToken);
                if (!snapshotResult)
                {
                    return {};
                }
                parentSnapshot = *snapshotResult;
                parentSnapshots.insert(parent, parentSnapshot);
            }
            const Entry* found = nullptr;
            for (const Entry& entry : parentSnapshot->entries())
            {
                if (parentSnapshot->name(entry).toString().compare(info.fileName(), Qt::CaseInsensitive) == 0)
                {
                    found = &entry;
                    break;
                }
            }
            if (found != nullptr && found->kind != EntryKind::Directory)
            {
                plan.kind = PathPlan::Kind::File;
                plan.fileRecord.path = path;
                plan.fileRecord.name = info.fileName();
                plan.fileRecord.ext = info.suffix().toLower();
                plan.fileRecord.size = static_cast<qint64>(found->size);
                plan.fileRecord.mtime = found->times.modified;
                plan.fileRecord.attrs = found->attributes;
                extractMetadata(plan.fileRecord, params.cancelled);
            }
        }
        plans.append(std::move(plan));
    }
    if (isCancelled(params))
    {
        return {};
    }

    QDir().mkpath(QFileInfo(params.databasePath).absolutePath());
    SqlConnectionGuard connection(params.databasePath);
    if (!connection.open() || !ensureSchema(connection.database()))
    {
        return {};
    }
    QSqlDatabase& database = connection.database();
    if (!database.transaction())
    {
        return {};
    }
    const auto rollbackFallback = [&database]() {
        database.rollback();
        return IndexWorkResult{};
    };

    QSqlQuery entrySelectQuery(database);
    if (!entrySelectQuery.prepare(
            QStringLiteral("SELECT path FROM entries WHERE path = ? COLLATE NOCASE "
                           "OR path LIKE ? ESCAPE '\\'")))
    {
        return rollbackFallback();
    }
    QSqlQuery entryInsertQuery(database);
    if (!entryInsertQuery.prepare(QStringLiteral("INSERT OR REPLACE INTO entries")
                                  + QString::fromLatin1(kEntryColumns)))
    {
        return rollbackFallback();
    }
    QSqlQuery ftsInsertQuery(database);
    if (!ftsInsertQuery.prepare(QStringLiteral("INSERT INTO entries_fts(path, name) VALUES (?, ?)")))
    {
        return rollbackFallback();
    }
    QSqlQuery ftsDeleteQuery(database);
    if (!ftsDeleteQuery.prepare(QStringLiteral("DELETE FROM entries_fts WHERE path = ?")))
    {
        return rollbackFallback();
    }
    QSqlQuery entryDeleteQuery(database);
    if (!entryDeleteQuery.prepare(QStringLiteral("DELETE FROM entries WHERE path = ?")))
    {
        return rollbackFallback();
    }
    QSqlQuery dirsDeleteQuery(database);
    if (!dirsDeleteQuery.prepare(
            QStringLiteral("DELETE FROM dirs WHERE path = ? OR path LIKE ? ESCAPE '\\'")))
    {
        return rollbackFallback();
    }
    QSqlQuery dirsInsertQuery(database);
    if (!dirsInsertQuery.prepare(
            QStringLiteral("INSERT OR REPLACE INTO dirs(ref, path) VALUES (?, ?)")))
    {
        return rollbackFallback();
    }

    int changedCount = 0;
    for (const PathPlan& plan : plans)
    {
        if (isCancelled(params))
        {
            return rollbackFallback();
        }
        const QString prefixPattern = likePrefixPattern(plan.path);
        QStringList doomedPaths;
        entrySelectQuery.bindValue(0, plan.path);
        entrySelectQuery.bindValue(1, prefixPattern);
        if (!entrySelectQuery.exec())
        {
            return rollbackFallback();
        }
        while (entrySelectQuery.next())
        {
            doomedPaths.append(entrySelectQuery.value(0).toString());
        }
        for (const QString& doomed : doomedPaths)
        {
            // A file plan keeps its own row (replaced below); every other
            // doomed row -- including a case-variant of the same path --
            // is deleted.
            if (plan.kind == PathPlan::Kind::File && doomed == plan.path)
            {
                continue;
            }
            entryDeleteQuery.bindValue(0, doomed);
            if (!entryDeleteQuery.exec())
            {
                return rollbackFallback();
            }
            ftsDeleteQuery.bindValue(0, doomed);
            if (!ftsDeleteQuery.exec())
            {
                return rollbackFallback();
            }
            ++changedCount;
        }
        dirsDeleteQuery.bindValue(0, plan.path);
        dirsDeleteQuery.bindValue(1, prefixPattern);
        if (!dirsDeleteQuery.exec())
        {
            return rollbackFallback();
        }

        if (plan.kind == PathPlan::Kind::File)
        {
            bindRecord(entryInsertQuery, plan.fileRecord);
            if (!entryInsertQuery.exec())
            {
                return rollbackFallback();
            }
            ftsDeleteQuery.bindValue(0, plan.path);
            if (!ftsDeleteQuery.exec())
            {
                return rollbackFallback();
            }
            ftsInsertQuery.bindValue(0, plan.fileRecord.path);
            ftsInsertQuery.bindValue(1, plan.fileRecord.name);
            if (!ftsInsertQuery.exec())
            {
                return rollbackFallback();
            }
            ++changedCount;
        }
        else if (plan.kind == PathPlan::Kind::Directory)
        {
            for (const DirRow& row : plan.dirRows)
            {
                if (isCancelled(params))
                {
                    return rollbackFallback();
                }
                dirsInsertQuery.bindValue(0, row.first);
                dirsInsertQuery.bindValue(1, row.second);
                if (!dirsInsertQuery.exec())
                {
                    return rollbackFallback();
                }
            }
            for (const Entry& entry : plan.snapshot->entries())
            {
                if (isCancelled(params))
                {
                    return rollbackFallback();
                }
                if (entry.kind != EntryKind::File && entry.kind != EntryKind::Symlink)
                {
                    continue;
                }
                const QString relativeName = plan.snapshot->name(entry).toString();
                if (relativeName.isEmpty())
                {
                    continue;
                }
                IndexRecord record;
                record.path = joinPath(plan.path, relativeName);
                const qsizetype slash = relativeName.lastIndexOf(u'/');
                record.name = slash >= 0 ? relativeName.mid(slash + 1) : relativeName;
                record.ext = QFileInfo(record.path).suffix().toLower();
                record.size = static_cast<qint64>(entry.size);
                record.mtime = entry.times.modified;
                record.attrs = entry.attributes;
                extractMetadata(record, params.cancelled);

                bindRecord(entryInsertQuery, record);
                if (!entryInsertQuery.exec())
                {
                    return rollbackFallback();
                }
                ftsInsertQuery.bindValue(0, record.path);
                ftsInsertQuery.bindValue(1, record.name);
                if (!ftsInsertQuery.exec())
                {
                    return rollbackFallback();
                }
                ++changedCount;
            }
        }
    }

    if (isCancelled(params))
    {
        return rollbackFallback();
    }
    if (!database.commit())
    {
        database.rollback();
        return {};
    }
    return IndexWorkResult{changedCount, true};
}

// Worker entry point: updates try the USN-journal hint first and fall back
// to the full walk on any doubt; rebuilds always take the full walk (which
// also refreshes the dirs map and journal watermark).
IndexWorkResult runIndexWork(const IndexWorkParams& params)
{
    if (params.pathsUpdate)
    {
        return runPathsIndexWork(params);
    }
    if (!params.rebuild && params.cancelled != nullptr && !isCancelled(params))
    {
        const UsnAttemptResult attempt = tryUsnIndexUpdate(params);
        if (attempt.handled)
        {
            return attempt.result;
        }
        if (isCancelled(params))
        {
            return {};
        }
    }
    return runFullIndexWork(params);
}

// Trigram substring MATCH: the whole term as one quoted phrase (embedded
// quotes doubled per FTS5 syntax). The trigram tokenizer turns this into
// a true substring search over path/name.
QString ftsMatchExpression(const QString& term)
{
    QString escaped = term;
    escaped.replace(u'"', QStringLiteral("\"\""));
    return QStringLiteral("\"") + escaped + QStringLiteral("\"");
}

// "%value%" with LIKE wildcards escaped; pairs with ESCAPE '\'.
QString likeContainsPattern(const QString& value)
{
    QString escaped;
    escaped.reserve(value.size() + 2);
    for (const QChar ch : value)
    {
        if (ch == u'\\' || ch == u'%' || ch == u'_')
        {
            escaped.append(u'\\');
        }
        escaped.append(ch);
    }
    return u'%' + escaped + u'%';
}

} // namespace

struct FileIndex::TaskState
{
    QString rootPath;
    QString databasePath;
    FileIndex::Operation operation = FileIndex::Operation::Rebuild;
    QStringList changedPaths;
    std::atomic_bool cancelled{false};
    CancelSource cancelSource; // shared with directory readers (readDirectoryWithCancel)
    quint64 generation = 0;
};

FileIndex::FileIndex(QObject* parent)
    : QObject(parent)
    , m_watcher(new win::DirectoryChangeWatcher(this))
{
    connect(m_watcher, &win::DirectoryChangeWatcher::changesDetected, this,
            [this](const QString&) {
                if (stateSnapshot().rootPath.isEmpty())
                {
                    return;
                }
                if (isBusy())
                {
                    m_watchDirty = true; // retried by onWatcherOperationFinished()
                    return;
                }
                updateAsync();
            });
    connect(this, &FileIndex::rebuildFinished, this,
            [this](int, bool) { onWatcherOperationFinished(); });
    connect(this, &FileIndex::updateFinished, this,
            [this](int, bool) { onWatcherOperationFinished(); });
}

FileIndex::~FileIndex()
{
    stopWatching();
    cancelCurrentTask();
    if (!m_future.isFinished())
    {
        m_future.waitForFinished();
    }
}

void FileIndex::setLastError(const QString& error) const
{
    const std::lock_guard lock(m_lastErrorMutex);
    m_lastError = error;
}

QString FileIndex::lastError() const
{
    const std::lock_guard lock(m_lastErrorMutex);
    return m_lastError;
}

void FileIndex::onWatcherOperationFinished()
{
    if (!m_watchDirty || m_watcher == nullptr || !m_watcher->isWatching()
        || stateSnapshot().rootPath.isEmpty())
    {
        return;
    }
    m_watchDirty = false;
    updateAsync();
}

FileIndex::IndexState FileIndex::stateSnapshot() const
{
    const std::lock_guard lock(m_stateMutex);
    return IndexState{m_rootPath, m_databasePath};
}

bool FileIndex::open(const QString& rootPath)
{
    setLastError(QString());
    if (rootPath.trimmed().isEmpty())
    {
        setLastError(QStringLiteral("Cannot open index: empty root path"));
        return false;
    }

    // Any watch belonged to the previous root; the caller decides whether
    // to start watching the new one.
    stopWatching();
    m_watchDirty = false;

    // Switch roots only once a running worker has wound down; bumping the
    // generation also drops its still-queued finished signal.
    cancelCurrentTask();
    if (!m_future.isFinished())
    {
        m_future.waitForFinished();
    }
    ++m_generation;
    m_task.reset();
    m_busy.store(false, std::memory_order_relaxed);

    // Publish the new root/database atomically: query() workers snapshot this
    // state under the same mutex, so a query can never observe the new root
    // with the old database path (or vice versa).
    const QString cleanRoot = QDir::cleanPath(QDir::fromNativeSeparators(rootPath.trimmed()));
    const QString databasePath = databasePathForRoot(cleanRoot);
    {
        const std::lock_guard lock(m_stateMutex);
        m_rootPath = cleanRoot;
        m_databasePath = databasePath;
    }

    if (!QDir().mkpath(indexDirectory()))
    {
        setLastError(QStringLiteral("Cannot create index directory: %1").arg(indexDirectory()));
        return false;
    }

    // Create/open the DB and schema now (tiny, on the calling GUI thread) so
    // open() reports problems the worker would only surface later.
    SqlConnectionGuard connection(databasePath);
    if (!connection.open())
    {
        setLastError(sqlFailure(QStringLiteral("Cannot open index database %1").arg(databasePath),
                                connection.database().lastError()));
        return false;
    }
    if (!ensureSchema(connection.database()))
    {
        setLastError(sqlFailure(QStringLiteral("Cannot create index schema in %1").arg(databasePath),
                                connection.database().lastError()));
        return false;
    }
    return true;
}

QString FileIndex::rootPath() const
{
    return stateSnapshot().rootPath;
}

QString FileIndex::databasePath() const
{
    return stateSnapshot().databasePath;
}

bool FileIndex::isBusy() const
{
    return m_busy.load(std::memory_order_relaxed);
}

void FileIndex::rebuildAsync()
{
    startOperation(Operation::Rebuild);
}

void FileIndex::updateAsync()
{
    startOperation(Operation::Update);
}

void FileIndex::updatePathsAsync(const QStringList& changedPaths)
{
    startOperation(Operation::UpdatePaths, changedPaths);
}

bool FileIndex::startWatching()
{
    const IndexState state = stateSnapshot();
    if (m_watcher == nullptr || state.rootPath.isEmpty())
    {
        return false;
    }
    return m_watcher->startWatching(state.rootPath);
}

void FileIndex::stopWatching()
{
    if (m_watcher != nullptr)
    {
        m_watcher->stopWatching();
    }
    m_watchDirty = false;
}

bool FileIndex::isWatching() const
{
    return m_watcher != nullptr && m_watcher->isWatching();
}

void FileIndex::removeIndex(const QString& rootPath)
{
    if (rootPath.trimmed().isEmpty())
    {
        return;
    }
    const QString path = databasePathForRoot(rootPath);
    if (path.isEmpty())
    {
        return;
    }
    QFile::remove(path);
    QFile::remove(path + QStringLiteral("-wal"));
    QFile::remove(path + QStringLiteral("-shm"));
    QFile::remove(path + QStringLiteral("-journal"));
    QFile::remove(path + QStringLiteral(".migrating"));
}

QString FileIndex::indexDirectory()
{
    // Exe-local policy: indexes always live in a subfolder of the
    // executable directory, never in AppData or other per-user locations,
    // regardless of portable/non-portable mode.
    return QDir::cleanPath(QDir(Settings::dataDirectory()).filePath(QStringLiteral("index")));
}

QString FileIndex::databasePathForRoot(const QString& rootPath)
{
    if (rootPath.trimmed().isEmpty())
    {
        return {};
    }
    return QDir(indexDirectory()).filePath(databaseFileNameForRoot(rootPath));
}

void FileIndex::startOperation(Operation operation, QStringList changedPaths)
{
    const IndexState state = stateSnapshot();
    if (state.rootPath.isEmpty() || state.databasePath.isEmpty())
    {
        return;
    }
    // At most one worker at a time: a second request while busy is dropped.
    if (m_busy.exchange(true, std::memory_order_relaxed))
    {
        return;
    }

    auto task = std::make_shared<TaskState>();
    task->rootPath = state.rootPath;
    task->databasePath = state.databasePath;
    task->operation = operation;
    task->changedPaths = std::move(changedPaths);
    task->generation = ++m_generation;
    m_task = task;
    m_future = QtConcurrent::run(QThreadPool::globalInstance(), [this, task] { runTask(task); });
}

void FileIndex::cancelCurrentTask()
{
    if (m_task != nullptr)
    {
        m_task->cancelled.store(true, std::memory_order_relaxed);
        m_task->cancelSource.cancel();
    }
}

void FileIndex::postToGui(const std::shared_ptr<TaskState>& state, std::function<void()> action)
{
    QPointer<FileIndex> guard(this);
    QMetaObject::invokeMethod(
        this,
        [guard, state, action = std::move(action)] {
            if (!guard)
            {
                return;
            }
            // Only the current task may clear the busy flag: a stale queued
            // completion (open() already started a new task) must not.
            if (guard->m_task == state)
            {
                guard->m_busy.store(false, std::memory_order_relaxed);
                guard->m_task.reset();
            }
            // Results from a superseded operation are dropped.
            if (state->generation == guard->m_generation)
            {
                action();
            }
        },
        Qt::QueuedConnection);
}

void FileIndex::runTask(const std::shared_ptr<TaskState>& state)
{
    const bool rebuild = state->operation == Operation::Rebuild;
    IndexWorkResult result{0, false};
    try
    {
        IndexWorkParams params;
        params.rootPath = state->rootPath;
        params.databasePath = state->databasePath;
        params.rebuild = rebuild;
        params.pathsUpdate = state->operation == Operation::UpdatePaths;
        params.changedPaths = state->changedPaths;
        params.cancelled = &state->cancelled;
        params.cancelToken = state->cancelSource.token();

        result = runIndexWork(params);
    }
    catch (...)
    {
        // An unexpected exception (allocation, SQLite/Qt internals) must
        // still clear isBusy() and report failure on the GUI thread.
        state->cancelled.store(true, std::memory_order_relaxed);
        state->cancelSource.cancel();
        result = IndexWorkResult{0, false};
    }
    postToGui(state, [this, result, rebuild] {
        if (rebuild)
        {
            emit rebuildFinished(result.count, result.success);
        }
        else
        {
            // Update and UpdatePaths share updateFinished(); for
            // UpdatePaths the count is rows deleted + inserted.
            emit updateFinished(result.count, result.success);
        }
    });
}

namespace {

// Shared query implementation: SQL is built and executed on the caller's
// (worker) thread with its own SQLite connection, rows are streamed to
// onMatch. Returning false from onMatch stops early (success); a set cancel
// flag stops the row loop and is also reported as success with the partial
// result. Only open/prepare/exec failures produce an error.
std::expected<void, QString> runIndexQuery(QSqlDatabase& database,
                                           const FileIndexQuery& query,
                                           const std::atomic<bool>* cancelled,
                                           const std::function<bool(const IndexedMatch&)>& onMatch)
{
    if (isCancelRequested(cancelled))
    {
        return {};
    }

    // Normalize extensions: lowercase, no leading dot, de-duplicated.
    QStringList extensions;
    for (const QString& rawExtension : query.extensions)
    {
        QString ext = rawExtension.trimmed();
        while (!ext.isEmpty() && ext.front() == u'.')
        {
            ext.remove(0, 1);
        }
        ext = ext.toLower();
        if (!ext.isEmpty() && !extensions.contains(ext))
        {
            extensions.append(ext);
        }
    }

    bool ftsAvailable = false;
    {
        QSqlQuery check(database);
        check.prepare(QStringLiteral(
            "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = 'entries_fts' LIMIT 1"));
        ftsAvailable = check.exec() && check.next();
    }

    const QString trimmedName = query.nameContains.trimmed();
    // The trigram tokenizer needs at least three characters to form a
    // trigram; shorter terms keep the LIKE substring fallback below.
    const bool useFts = ftsAvailable && trimmedName.size() >= 3;

    QString sql = QStringLiteral("SELECT entries.path, entries.size, entries.mtime FROM entries");
    if (useFts)
    {
        sql += QStringLiteral(" JOIN entries_fts ON entries_fts.path = entries.path");
    }
    sql += QStringLiteral(" WHERE 1 = 1");

    QList<QVariant> parameters;

    if (!extensions.isEmpty())
    {
        sql += QStringLiteral(" AND entries.ext IN (");
        for (qsizetype i = 0; i < extensions.size(); ++i)
        {
            if (i > 0)
            {
                sql += u',';
            }
            sql += u'?';
            parameters.append(extensions.at(i));
        }
        sql += u')';
    }
    if (query.minSize > 0)
    {
        sql += QStringLiteral(" AND entries.size >= ?");
        parameters.append(query.minSize);
    }
    if (query.maxSize > 0)
    {
        sql += QStringLiteral(" AND entries.size <= ?");
        parameters.append(query.maxSize);
    }
    if (query.modifiedAfterTicks != 0)
    {
        sql += QStringLiteral(" AND entries.mtime > ?");
        parameters.append(query.modifiedAfterTicks);
    }
    if (query.modifiedBeforeTicks != 0)
    {
        sql += QStringLiteral(" AND entries.mtime < ?");
        parameters.append(query.modifiedBeforeTicks);
    }
    if (query.attributeRequired != 0)
    {
        sql += QStringLiteral(" AND (entries.attrs & ?) = ?");
        parameters.append(static_cast<qint64>(query.attributeRequired));
        parameters.append(static_cast<qint64>(query.attributeRequired));
    }
    if (query.attributeForbidden != 0)
    {
        sql += QStringLiteral(" AND (entries.attrs & ?) = 0");
        parameters.append(static_cast<qint64>(query.attributeForbidden));
    }
    if (!query.exifMakeContains.isEmpty())
    {
        sql += QStringLiteral(" AND entries.exif_make LIKE ? ESCAPE '\\'");
        parameters.append(likeContainsPattern(query.exifMakeContains));
    }
    if (query.minImageWidth > 0)
    {
        sql += QStringLiteral(" AND entries.img_width >= ?");
        parameters.append(query.minImageWidth);
    }
    if (query.minImageHeight > 0)
    {
        sql += QStringLiteral(" AND entries.img_height >= ?");
        parameters.append(query.minImageHeight);
    }
    if (!query.audioArtistContains.isEmpty())
    {
        sql += QStringLiteral(" AND entries.audio_artist LIKE ? ESCAPE '\\'");
        parameters.append(likeContainsPattern(query.audioArtistContains));
    }
    if (!query.versionCompanyContains.isEmpty())
    {
        sql += QStringLiteral(" AND entries.version_company LIKE ? ESCAPE '\\'");
        parameters.append(likeContainsPattern(query.versionCompanyContains));
    }
    if (useFts)
    {
        sql += QStringLiteral(" AND entries_fts MATCH ?");
        parameters.append(ftsMatchExpression(trimmedName));
    }
    else if (!trimmedName.isEmpty())
    {
        sql += QStringLiteral(" AND entries.name LIKE ? ESCAPE '\\'");
        parameters.append(likeContainsPattern(trimmedName));
    }
    sql += QStringLiteral(" ORDER BY entries.path");

    QSqlQuery sqlQuery(database);
    if (!sqlQuery.prepare(sql))
    {
        return std::unexpected(sqlFailure(QStringLiteral("Index query prepare failed"), sqlQuery.lastError()));
    }
    for (qsizetype i = 0; i < parameters.size(); ++i)
    {
        sqlQuery.bindValue(static_cast<int>(i), parameters.at(i));
    }
    if (!sqlQuery.exec())
    {
        return std::unexpected(sqlFailure(QStringLiteral("Index query failed"), sqlQuery.lastError()));
    }

    while (sqlQuery.next())
    {
        if (isCancelRequested(cancelled))
        {
            break; // cancellation yields the partial result without an error
        }
        IndexedMatch match;
        match.path = sqlQuery.value(0).toString();
        match.size = sqlQuery.value(1).toLongLong();
        match.modifiedTicks = sqlQuery.value(2).toLongLong();
        if (onMatch && !onMatch(match))
        {
            break;
        }
    }
    return {};
}

} // namespace

QList<IndexedMatch> FileIndex::query(const FileIndexQuery& query) const
{
    return this->query(query, nullptr);
}

QList<IndexedMatch> FileIndex::query(const FileIndexQuery& query, const std::atomic<bool>* cancelled) const
{
    const std::expected<QList<IndexedMatch>, QString> checked = queryChecked(query, cancelled);
    return checked ? *checked : QList<IndexedMatch>{};
}

std::expected<QList<IndexedMatch>, QString> FileIndex::queryChecked(const FileIndexQuery& query) const
{
    return queryChecked(query, nullptr);
}

std::expected<QList<IndexedMatch>, QString> FileIndex::queryChecked(const FileIndexQuery& query,
                                                                     const std::atomic<bool>* cancelled) const
{
    QList<IndexedMatch> results;
    const auto collect = [&results](const IndexedMatch& match) {
        results.append(match);
        return true;
    };
    const std::expected<void, QString> result = queryEach(query, collect, cancelled);
    if (!result)
    {
        return std::unexpected(result.error());
    }
    return results;
}

std::expected<void, QString> FileIndex::queryEach(
    const FileIndexQuery& query, const std::function<bool(const IndexedMatch&)>& onMatch,
    const std::atomic<bool>* cancelled) const
{
    const auto fail = [this](const QString& error) {
        setLastError(error);
        return std::unexpected(error);
    };

    // Snapshot the DB path under m_stateMutex: open() may be switching roots
    // on the GUI thread at the same time, and the SQL connection must use one
    // consistent path for the whole query.
    const IndexState state = stateSnapshot();
    if (state.databasePath.isEmpty())
    {
        return fail(QStringLiteral("Index query failed: index is not open"));
    }

    SqlConnectionGuard connection(state.databasePath);
    if (!connection.open())
    {
        return fail(sqlFailure(QStringLiteral("Cannot open index database %1").arg(state.databasePath),
                               connection.database().lastError()));
    }

    const std::expected<void, QString> result =
        runIndexQuery(connection.database(), query, cancelled, onMatch);
    if (!result)
    {
        return fail(result.error());
    }
    setLastError(QString());
    return {};
}

} // namespace fc
