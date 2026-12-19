#pragma once

#include <QFuture>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <atomic>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>

namespace fc {

namespace win {
class DirectoryChangeWatcher;
} // namespace win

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
// updatePathsAsync() is the explicit incremental variant for callers that
// already know which paths changed (for example a directory watcher that
// reports changed paths): only those paths are re-indexed -- an existing
// file is upserted, an existing directory's subtree is rescanned, a
// missing path is deleted (with its indexed subtree, if any). Nested paths
// collapse to their shallowest ancestor. Results arrive through the same
// updateFinished(count, success) signal, where count is the number of
// entry rows deleted plus inserted. Paths outside the root are ignored,
// and relative paths are interpreted relative to the root.
//
// startWatching() optionally watches the opened root tree in-process via
// fcwin's recursive ReadDirectoryChangesW watcher and drives updateAsync()
// (USN-incremental, falling back to the full reconcile walk) whenever the
// tree changes. It is opt-in: open() never starts it, and UI code that
// already drives its own watcher must not start this one at the same time
// for the same root (the calls would merely deduplicate through isBusy(),
// but it is wasted work). Changes detected while an update is running are
// retried once that update finishes.
//
// The object must live on the GUI thread: rebuild/update signals are queued
// there. At most one rebuild/update runs at a time; calls made while
// isBusy() is true are ignored (check isBusy() or wait for the finished
// signal before retrying). The destructor cancels and waits for the worker,
// so no work or signal can outlive the index.
//
// query() is synchronous and thread-safe: it opens its own SQL connection
// per call, so call it from a worker thread, not the GUI thread. The database
// path is snapshotted under a mutex at call time, so a concurrent open()
// switching roots cannot race with a query: the query either sees the old
// root's database or the new one, never a torn state. query()/queryChecked()
// also accept an optional cancellation flag, and queryEach() streams rows to
// a callback (return false from it, or set the flag, to stop early).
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

    // Last open()/queryChecked() failure, or empty when the last such call
    // succeeded. Diagnostic only; thread-safe. Note concurrent queries can
    // overwrite each other's error, so prefer the error returned by
    // queryChecked() when attributing a failure to a specific call.
    [[nodiscard]] QString lastError() const;

    // Rebuilds the index from scratch on a worker thread.
    void rebuildAsync();
    void updateAsync();

    // Incrementally re-indexes only changedPaths (see the class comment).
    // Dropped like the other operations when isBusy() is true.
    void updatePathsAsync(const QStringList& changedPaths);

    // Opt-in recursive watching of the opened root (see the class comment).
    // Must be called on the GUI thread. startWatching() returns false when
    // no root is open, the root is not an existing directory, or the watch
    // cannot be established. open() stops any active watch.
    bool startWatching();
    void stopWatching();
    [[nodiscard]] bool isWatching() const;

    // Removes the index DB (and its -wal/-shm/-journal sidecars, plus any
    // leftover ".migrating" temp file next to it) for a root.
    static void removeIndex(const QString& rootPath);
    // Always "<exe directory>/index": application data never leaves the
    // executable folder -- no AppData/%APPDATA% or other per-user
    // locations, in any mode. Settings::dataDirectory() is that
    // exe-local root.
    static QString indexDirectory();
    // DB path for a root: indexDirectory()/<sha1-of-root>.db.
    static QString databasePathForRoot(const QString& rootPath);

    // Synchronous query; call from a worker thread (opens its own SQL
    // connection). Returns an empty list on any SQL failure, including a
    // missing/unreadable database -- use queryChecked() when the caller
    // must tell "no matches" apart from "query failed".
    [[nodiscard]] QList<IndexedMatch> query(const FileIndexQuery& query) const;

    // Cancellable variant of query(): stops reading rows once *cancelled is
    // true and returns the matches collected so far. `cancelled` may be null
    // and must outlive the call.
    [[nodiscard]] QList<IndexedMatch> query(const FileIndexQuery& query,
                                            const std::atomic<bool>* cancelled) const;

    // Checked variant of query(): the error string describes the failure
    // (not opened, DB cannot be opened, prepare/exec failure). A successful
    // query with no matches yields an engaged empty list.
    [[nodiscard]] std::expected<QList<IndexedMatch>, QString> queryChecked(
        const FileIndexQuery& query) const;

    // Cancellable checked variant (see the cancelled query() overload).
    [[nodiscard]] std::expected<QList<IndexedMatch>, QString> queryChecked(
        const FileIndexQuery& query, const std::atomic<bool>* cancelled) const;

    // Streaming query: invokes onMatch for every row on the calling thread.
    // Return false from onMatch to stop early; a cancelled flag also stops
    // the row loop. Returns success even when stopped early; only SQL/open
    // failures yield an error. `cancelled` may be null.
    [[nodiscard]] std::expected<void, QString> queryEach(
        const FileIndexQuery& query, const std::function<bool(const IndexedMatch&)>& onMatch,
        const std::atomic<bool>* cancelled = nullptr) const;

signals:
    void rebuildFinished(int entryCount, bool success);
    void updateFinished(int changedCount, bool success);

private:
    struct TaskState;

    enum class Operation {
        Rebuild,
        Update,
        UpdatePaths,
    };

    void startOperation(Operation operation, QStringList changedPaths = {});
    void cancelCurrentTask();
    void runTask(const std::shared_ptr<TaskState>& state);
    void postToGui(const std::shared_ptr<TaskState>& state, std::function<void()> action);
    void setLastError(const QString& error) const;
    void onWatcherOperationFinished(); // GUI thread

    struct IndexState
    {
        QString rootPath;
        QString databasePath;
    };
    [[nodiscard]] IndexState stateSnapshot() const;

    // Guards m_rootPath / m_databasePath: open() rewrites them on the GUI
    // thread while query() workers snapshot them.
    mutable std::mutex m_stateMutex;
    QString m_rootPath;
    QString m_databasePath;
    std::atomic_bool m_busy{false};
    std::shared_ptr<TaskState> m_task;
    QFuture<void> m_future;
    quint64 m_generation = 0;

    mutable std::mutex m_lastErrorMutex;
    mutable QString m_lastError;

    // Owned child, created in the constructor. Only touched on the GUI
    // thread (its changesDetected signal is queued here).
    win::DirectoryChangeWatcher* m_watcher = nullptr;
    bool m_watchDirty = false; // changes arrived while an operation ran
};

} // namespace fc
