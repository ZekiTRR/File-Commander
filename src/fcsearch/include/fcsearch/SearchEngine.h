#pragma once

#include "fcsearch/SearchQuery.h"

#include <QFuture>
#include <QObject>
#include <QString>

#include <functional>
#include <memory>

namespace fc {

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

    // Cancels the current search (if any) and starts a new one.
    void start(const SearchQuery& query);
    void cancel();
    [[nodiscard]] bool isRunning() const;

signals:
    void matchFound(const QString& path, qint64 size, qint64 modifiedTicks);
    void progressChanged(const QString& currentDirectory, int scannedFiles, int matches);
    void finished(int scannedFiles, int matches, bool cancelled);

private:
    struct TaskState;

    void runSearch(const std::shared_ptr<TaskState>& state);
    void postToGui(const std::shared_ptr<TaskState>& state, std::function<void()> action);

    std::shared_ptr<TaskState> m_task;
    QFuture<void> m_future;
    quint64 m_generation = 0;
};

} // namespace fc
