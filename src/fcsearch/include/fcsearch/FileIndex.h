#pragma once

#include <QFuture>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

namespace fc {

// One row returned by FileIndex::query().
struct IndexedMatch
{
    QString path;
    qint64 size = 0;
    qint64 modifiedTicks = 0; // FILETIME ticks (100 ns since 1601)
};

// Filter for FileIndex::query(). Zero / empty fields disable that filter.
//
// - nameContains: true substring search over path/name via the FTS5
//   trigram tokenizer for terms of at least three characters; shorter
//   terms fall back to a LIKE substring match on the file name.
// - extensions: lowercase, without the dot; empty matches every extension.
//   A leading dot is tolerated and stripped.
// - minSize / maxSize: inclusive byte range; 0 means unlimited.
// - modifiedAfterTicks / modifiedBeforeTicks: exclusive FILETIME bounds
//   (mtime > after, mtime < before); 0 means unlimited.
// - attributeRequired / attributeForbidden: Win32 FILE_ATTRIBUTE_* bits.
// - exifMakeContains / audioArtistContains / versionCompanyContains:
//   case-insensitive (SQLite LIKE) substrings.
// - minImageWidth / minImageHeight: 0 means unlimited.
struct FileIndexQuery
{
    QString nameContains;
    QStringList extensions;
    qint64 minSize = 0;
    qint64 maxSize = 0;
    qint64 modifiedAfterTicks = 0;
    qint64 modifiedBeforeTicks = 0;
    quint32 attributeRequired = 0;
    quint32 attributeForbidden = 0;
    QString exifMakeContains;
    int minImageWidth = 0;
    int minImageHeight = 0;
    QString audioArtistContains;
    QString versionCompanyContains;
};

// Lightweight SQLite-backed (FTS5) index of one directory tree.
//
// Files only: regular files (and symlinks to files) are indexed, matching
// SearchEngine's walk. Directories are never indexed, so a query can never
// return one -- callers that also need directory matches must fall back to
// a live search for those. The recursive directory reader's safety cap
// (250k entries, directories included) bounds one rebuild/update.
//
// updateAsync() first tries an incremental USN-journal pass: the last
// journal USN and a directory file-reference -> path map are kept in the DB
// (index_meta/dirs tables). Records since the watermark are mapped to
// affected directories, whose subtrees are then rescanned individually.
// Any doubt (no/disabled/recreated journal, unattributable record, I/O or
// SQL failure) falls back to the full reconcile walk.
//
// The object must live on the GUI thread: rebuild/update signals are queued
// there. At most one rebuild/update runs at a time; calls made while
// isBusy() is true are ignored (check isBusy() or wait for the finished
// signal before retrying). The destructor cancels and waits for the worker,
// so no work or signal can outlive the index.
//
// query() is synchronous and thread-safe: it opens its own SQL connection
// per call, so call it from a worker thread, not the GUI thread.
class FileIndex final : public QObject
{
    Q_OBJECT

public:
    explicit FileIndex(QObject* parent = nullptr);
    ~FileIndex() override;

    FileIndex(const FileIndex&) = delete;
    FileIndex& operator=(const FileIndex&) = delete;

    // Opens (creating if needed) the index DB for rootPath and stores the
    // cleaned root path. Must be called on the GUI thread. Cancels and waits
    // for a running rebuild/update first, so it can block briefly while the
    // worker winds down. Returns false when the DB cannot be opened or its
    // schema cannot be created.
    bool open(const QString& rootPath);

    [[nodiscard]] QString rootPath() const;
    [[nodiscard]] QString databasePath() const;
    [[nodiscard]] bool isBusy() const;

    // Rebuilds the index from scratch on a worker thread.
    void rebuildAsync();
    void updateAsync();

    // Removes the index DB (and its -wal/-shm/-journal sidecars) for a root.
    static void removeIndex(const QString& rootPath);
    static QString indexDirectory();
    static QString databasePathForRoot(const QString& rootPath);

    // Synchronous query; call from a worker thread (opens its own SQL
    // connection). Returns an empty list on any SQL failure, including a
    // missing/unreadable database.
    [[nodiscard]] QList<IndexedMatch> query(const FileIndexQuery& query) const;

signals:
    void rebuildFinished(int entryCount, bool success);
    void updateFinished(int changedCount, bool success);

private:
    struct TaskState;

    void startOperation(bool rebuild);
    void cancelCurrentTask();
    void runTask(const std::shared_ptr<TaskState>& state);
    void postToGui(const std::shared_ptr<TaskState>& state, std::function<void()> action);

    QString m_rootPath;
    QString m_databasePath;
    std::atomic_bool m_busy{false};
    std::shared_ptr<TaskState> m_task;
    QFuture<void> m_future;
    quint64 m_generation = 0;
};

} // namespace fc
