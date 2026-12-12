#pragma once

#include "fcsearch/SearchQuery.h"

#include <QFuture>
#include <QList>
#include <QObject>
#include <QString>

#include <atomic>
#include <functional>
#include <memory>

namespace fc {

struct SearchMatchRecord
{
    QString path;
    qint64 size = 0;
    qint64 modifiedTicks = 0;
    bool operator==(const SearchMatchRecord&) const = default;
};

// Runs one recursive file search at a time on the global thread pool.
//
// The engine must live on the GUI thread: worker signals are queued and
// delivered there. start() cancels a search that is still running, and the
// destructor cancels and waits for the worker, so no callback can outlive the
// engine.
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

    // Cancels the current search (if any) and starts a new one.
    void start(const SearchQuery& query);
    void cancel();
    [[nodiscard]] bool isRunning() const;

    // Synchronous variant for Smart Folders / collections refresh: runs the
    // whole search on the caller thread (no signals) and returns all matches.
    // `cancelled` may be null; when given it must outlive the call.
    [[nodiscard]] static QList<SearchMatchRecord> runSearchSync(const SearchQuery& query,
                                                                const std::atomic<bool>* cancelled = nullptr);

signals:
    // Legacy per-match signal (no longer emitted by the engine; use
    // matchesFound, which batches results for efficient model updates).
    void matchFound(const QString& path, qint64 size, qint64 modifiedTicks);
    void matchesFound(const QList<SearchMatchRecord>& matches);
    void progressChanged(const QString& currentDirectory, int scannedFiles, int matches);
    void finished(int scannedFiles, int matches, bool cancelled);

private:
    struct TaskState;

    void runSearch(const std::shared_ptr<TaskState>& state);
    void postToGui(const std::shared_ptr<TaskState>& state, std::function<void()> action);

    std::shared_ptr<TaskState> m_task;
    QFuture<void> m_future;
    QList<QFuture<void>> m_supersededFutures; // still-running replaced searches, joined in dtor
    quint64 m_generation = 0;
};

} // namespace fc
