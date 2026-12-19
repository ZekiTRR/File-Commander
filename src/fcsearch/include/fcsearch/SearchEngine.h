#pragma once

#include "fcsearch/SearchQuery.h"

#include <QFuture>
#include <QList>
#include <QObject>
#include <QString>
#include <QThreadPool>

#include <atomic>
#include <functional>
#include <memory>

namespace fc {

struct SearchMatchRecord
{
    QString path;
    qint64 size = 0;
    qint64 modifiedTicks = 0;
    bool isDirectory = false;
    bool operator==(const SearchMatchRecord&) const = default;
};

// Runs one recursive file search at a time on a dedicated thread pool
// (max 2 threads: a just-cancelled worker winding down cannot block the new
// search behind it, and cancelled workers exit quickly because every heavy
// phase polls the cancellation flag).
//
// The engine must live on the GUI thread: worker signals are queued and
// delivered there. start() cancels a search that is still running without
// waiting for it on the calling (GUI) thread: the superseded worker keeps
// running with its cancellation flag set, its queued results are dropped
// by generation check, and it is joined in the destructor. Only the
// destructor waits. Finished superseded futures are pruned in start() and
// cancel().
class SearchEngine final : public QObject
{
    Q_OBJECT

public:
    explicit SearchEngine(QObject* parent = nullptr);
    ~SearchEngine() override;

    SearchEngine(const SearchEngine&) = delete;
    SearchEngine& operator=(const SearchEngine&) = delete;
    SearchEngine(SearchEngine&&) = delete;
    SearchEngine& operator=(SearchEngine&&) = delete;

    // Cancels the current search (if any) and starts a new one. Never
    // blocks waiting for the superseded worker (see the class comment).
    void start(const SearchQuery& query);
    void cancel();
    [[nodiscard]] bool isRunning() const;

    // Synchronous variant for Smart Folders / collections refresh: runs the
    // whole search on the caller thread (no signals) and returns all matches.
    // `cancelled` may be null; when given it must outlive the call.
    [[nodiscard]] static QList<SearchMatchRecord> runSearchSync(const SearchQuery& query,
                                                                const std::atomic<bool>* cancelled = nullptr);

signals:
    // Legacy per-match signal, kept for source/binary compatibility with
    // older listeners. For each flushed batch it is replayed on the GUI
    // thread immediately before matchesFound() -- only when a receiver is
    // actually connected, so the common path pays no per-match overhead.
    // New code should use matchesFound only.
    void matchFound(const QString& path, qint64 size, qint64 modifiedTicks);
    // Batched results: matches are coalesced on the worker and flushed
    // when a batch reaches 256 records, when about 50 ms have passed since
    // the previous flush (checked when a match arrives and on progress
    // ticks), and always once before finished().
    void matchesFound(const QList<SearchMatchRecord>& matches);
    void progressChanged(const QString& currentDirectory, int scannedFiles, int matches);
    void finished(int scannedFiles, int matches, bool cancelled);

private:
    struct TaskState;

    void runSearch(const std::shared_ptr<TaskState>& state);
    void postToGui(const std::shared_ptr<TaskState>& state, std::function<void()> action);
    void pruneSupersededFutures();

    QThreadPool m_pool; // dedicated search pool; declared before futures so it outlives them
    std::shared_ptr<TaskState> m_task;
    QFuture<void> m_future;
    QList<QFuture<void>> m_supersededFutures; // still-running replaced searches, joined in dtor
    quint64 m_generation = 0;
};

} // namespace fc
