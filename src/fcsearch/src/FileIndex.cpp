#include "fcsearch/FileIndex.h"

#include "fccore/DirectorySnapshot.h"
#include "fccore/Entry.h"
#include "fccore/PathUtils.h"
#include "fcwin/DirectoryReader.h"
#include "fcwin/FileMetadata.h"
#include "fcwin/ShellProperties.h"

#include <QCoreApplication>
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
#include <QSqlQuery>
#include <QThreadPool>
#include <QUuid>
#include <QVariant>
#include <QtConcurrent/QtConcurrentRun>

#include <atomic>
#include <memory>
#include <utility>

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
};

struct IndexWorkResult
{
    int count = 0;
    bool success = false;
};

bool isCancelled(const IndexWorkParams& params)
{
    return params.cancelled != nullptr && params.cancelled->load(std::memory_order_relaxed);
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
// shellFileProperties initializes COM (MTA) per call when needed.
void extractMetadata(IndexRecord& record)
{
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
        const QMap<QString, QString> properties = win::shellFileProperties(record.path);
        record.audioTitle = properties.value(QStringLiteral("audio.title"));
        record.audioArtist = properties.value(QStringLiteral("audio.artist"));
        record.audioAlbum = properties.value(QStringLiteral("audio.album"));
        record.audioYear = propertyInt(properties, QStringLiteral("audio.year"));
    }
    else if (isVideoExtension(record.ext))
    {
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

// The rebuild/update worker body. Returns the entry count (rebuild) or the
// changed count -- inserted + updated + deleted (update) -- plus success.
IndexWorkResult runIndexWork(const IndexWorkParams& params)
{
    if (params.rootPath.isEmpty() || params.databasePath.isEmpty() || params.cancelled == nullptr
        || isCancelled(params))
    {
        return {};
    }

    // Exactly one recursive snapshot per rebuild/update. Names are paths
    // relative to the root with '/' separators. A failed root read aborts
    // before the existing index is touched.
    const auto snapshotResult = win::readDirectoryRecursive(params.rootPath);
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
        extractMetadata(record);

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
    bool rebuild = true;
    std::atomic_bool cancelled{false};
    quint64 generation = 0;
};

FileIndex::FileIndex(QObject* parent)
    : QObject(parent)
{
}

FileIndex::~FileIndex()
{
    cancelCurrentTask();
    if (!m_future.isFinished())
    {
        m_future.waitForFinished();
    }
}

bool FileIndex::open(const QString& rootPath)
{
    if (rootPath.trimmed().isEmpty())
    {
        return false;
    }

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

    m_rootPath = QDir::cleanPath(QDir::fromNativeSeparators(rootPath.trimmed()));
    m_databasePath = databasePathForRoot(m_rootPath);

    if (!QDir().mkpath(indexDirectory()))
    {
        return false;
    }

    // Create/open the DB and schema now (tiny, on the calling GUI thread) so
    // open() reports problems the worker would only surface later.
    SqlConnectionGuard connection(m_databasePath);
    if (!connection.open())
    {
        return false;
    }
    return ensureSchema(connection.database());
}

QString FileIndex::rootPath() const
{
    return m_rootPath;
}

QString FileIndex::databasePath() const
{
    return m_databasePath;
}

bool FileIndex::isBusy() const
{
    return m_busy.load(std::memory_order_relaxed);
}

void FileIndex::rebuildAsync()
{
    startOperation(true);
}

void FileIndex::updateAsync()
{
    startOperation(false);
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
}

QString FileIndex::indexDirectory()
{
    // Indexes live next to the executable (portable layout), not in the
    // per-user AppLocalData folder: all FileCommander data stays in the
    // application folder.
    return QDir::cleanPath(
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("index")));
}

QString FileIndex::databasePathForRoot(const QString& rootPath)
{
    if (rootPath.trimmed().isEmpty())
    {
        return {};
    }
    const QString canonical =
        QDir::cleanPath(QDir::fromNativeSeparators(rootPath.trimmed())).toLower();
    const QString hex = QString::fromLatin1(
        QCryptographicHash::hash(canonical.toUtf8(), QCryptographicHash::Sha1).toHex());
    return QDir(indexDirectory()).filePath(hex + QStringLiteral(".db"));
}

void FileIndex::startOperation(bool rebuild)
{
    if (m_rootPath.isEmpty() || m_databasePath.isEmpty())
    {
        return;
    }
    // At most one worker at a time: a second request while busy is dropped.
    if (m_busy.exchange(true, std::memory_order_relaxed))
    {
        return;
    }

    auto state = std::make_shared<TaskState>();
    state->rootPath = m_rootPath;
    state->databasePath = m_databasePath;
    state->rebuild = rebuild;
    state->generation = ++m_generation;
    m_task = state;
    m_future = QtConcurrent::run(QThreadPool::globalInstance(), [this, state] { runTask(state); });
}

void FileIndex::cancelCurrentTask()
{
    if (m_task != nullptr)
    {
        m_task->cancelled.store(true, std::memory_order_relaxed);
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
            guard->m_busy.store(false, std::memory_order_relaxed);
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
    IndexWorkParams params;
    params.rootPath = state->rootPath;
    params.databasePath = state->databasePath;
    params.rebuild = state->rebuild;
    params.cancelled = &state->cancelled;

    const IndexWorkResult result = runIndexWork(params);
    const bool rebuild = state->rebuild;
    postToGui(state, [this, result, rebuild] {
        if (rebuild)
        {
            emit rebuildFinished(result.count, result.success);
        }
        else
        {
            emit updateFinished(result.count, result.success);
        }
    });
}

QList<IndexedMatch> FileIndex::query(const FileIndexQuery& query) const
{
    if (m_databasePath.isEmpty())
    {
        return {};
    }

    SqlConnectionGuard connection(m_databasePath);
    if (!connection.open())
    {
        return {};
    }
    QSqlDatabase& database = connection.database();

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
        return {};
    }
    for (qsizetype i = 0; i < parameters.size(); ++i)
    {
        sqlQuery.bindValue(static_cast<int>(i), parameters.at(i));
    }
    if (!sqlQuery.exec())
    {
        return {};
    }

    QList<IndexedMatch> results;
    while (sqlQuery.next())
    {
        IndexedMatch match;
        match.path = sqlQuery.value(0).toString();
        match.size = sqlQuery.value(1).toLongLong();
        match.modifiedTicks = sqlQuery.value(2).toLongLong();
        results.append(match);
    }
    return results;
}

} // namespace fc
