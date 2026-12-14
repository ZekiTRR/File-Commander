#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QThreadPool>

#include <atomic>
#include <memory>
#include <optional>

namespace fc {

// Lazily scans a directory's Git repository (git status --porcelain with
// ignored entries) on a worker and caches per-path status codes for the
// model:
// "M" modified, "A" added, "D" deleted, "R" renamed, "C" copied,
// "U" unmerged, "??" untracked, "!" ignored, "=" tracked and unmodified,
// "*" for a directory containing changed/untracked/ignored descendants,
// and "" outside a repository (or for a known non-repository directory
// once scanned).
// cachedStatus returns nullopt while a scan for the directory has not
// finished yet; callers should then request() and repaint on statusReady.
//
// Beyond scanning, the service runs mutating operations asynchronously on
// the same single-thread pool (serialized): fetch/pull/push and branch
// checkout, plus a branch list for checkout UIs. Each operation is
// reported through operationStarted()/operationFinished(); a successful
// operation invalidates the cached scan so badges refresh via
// statusReady(). cancelOperation() asks the running git process to stop
// (the completion is then reported as a failure with a "cancelled"
// message). checkout() refuses to run while tracked files have
// uncommitted changes (unless force=true), because switching branches
// would otherwise risk losing work or failing mid-switch.
class GitStatusService final : public QObject
{
    Q_OBJECT

public:
    // Mutating operations run by fetch()/pull()/push()/checkout().
    enum class GitOperation
    {
        Fetch,
        Pull,
        Push,
        Checkout
    };
    explicit GitStatusService(QObject* parent = nullptr);
    ~GitStatusService() override;

    GitStatusService(const GitStatusService&) = delete;
    GitStatusService& operator=(const GitStatusService&) = delete;

    // Status of `path` according to the completed scan of `directory`
    // (the panel directory), or nullopt when no scan has finished yet.
    // Inside a repository the result is always one of the codes described
    // above ("=" when the path has no status entry of its own).
    [[nodiscard]] std::optional<QString> cachedStatus(const QString& directory, const QString& path) const;
    // Short human-readable description of a cachedStatus() code, for
    // tooltips: M Modified, A Added, D Deleted, R Renamed, C Copied,
    // U Unmerged/conflict, "??" Untracked, "!" Ignored, "=" Unmodified
    // (tracked), "*" Contains changes. An empty code means "Not in a Git
    // repository".
    [[nodiscard]] static QString statusDescription(const QString& code);
    void request(const QString& directory);
    // Drops the completed scan for a directory (next request rescans).
    void invalidate(const QString& directory);

    // Current branch ("HEAD" when detached) from the last completed
    // scan, or nullopt while no scan has finished / for non-repositories.
    [[nodiscard]] std::optional<QString> currentBranch(const QString& directory) const;

    // Asynchronously lists local branch names (`git branch`); the result
    // arrives via branchesReady(). No-op while a list request for the
    // same directory is already running.
    void requestBranches(const QString& directory);

    // Asynchronous mutating operations (git CLI on the worker pool).
    // Each returns false without starting anything when `directory` is
    // empty or an operation for it is already running; completion is
    // always reported via operationFinished() (never synchronously).
    // On success the cached status is invalidated and rescanned, so
    // badges/currentBranch() follow via statusReady().
    //  - fetch: `git fetch` (default remote; `git fetch <remote>` when set)
    //  - pull: `git pull --ff-only` (plus remote/branch when given);
    //    --ff-only refuses instead of creating a surprise merge commit
    //  - push: `git push` (remote/branch appended when given; an empty
    //    remote with a branch defaults to "origin")
    bool fetch(const QString& directory, const QString& remote = {});
    bool pull(const QString& directory, const QString& remote = {}, const QString& branch = {});
    bool push(const QString& directory, const QString& remote = {}, const QString& branch = {});

    // `git checkout <branch>` (`git checkout -f <branch>` when force).
    // With force=false the worker first checks `git status --porcelain
    // --untracked-files=no` and refuses -- finishing with success=false
    // and an explanatory message -- while tracked files have uncommitted
    // changes. Untracked files never block a checkout here. An empty
    // branch name is rejected immediately (returns false).
    bool checkout(const QString& directory, const QString& branch, bool force = false);

    // True while a mutating operation runs for `directory`.
    [[nodiscard]] bool hasOperationInFlight(const QString& directory) const;

    // Asks the operation running for `directory` to stop (its git
    // process is killed; completion arrives as a failure whose message
    // mentions the cancellation). No-op when nothing is running.
    void cancelOperation(const QString& directory);
    void cancelAllOperations();

    // Internal callbacks from the workers; run on the GUI thread.
    void onStatusReady(const QString& directory, const QString& rootPath,
                       const QHash<QString, QString>& byRelPath, const QString& currentBranchValue = {});
    void onBranchesReady(const QString& directory, const QStringList& branches, const QString& current);
    void onOperationFinished(GitOperation operation, const QString& directory, bool success,
                             const QString& message);

signals:
    void statusReady(const QString& directory);
    // Local branches (short names) and the current branch ("HEAD" when
    // detached) for `directory`.
    void branchesReady(const QString& directory, const QStringList& branches, const QString& currentBranch);
    void operationStarted(GitOperation operation, const QString& directory);
    // `message` is a short human-readable result: git's trimmed output
    // on success, its error output (or a cancellation note) on failure.
    void operationFinished(GitOperation operation, const QString& directory, bool success,
                           const QString& message);

private:
    struct Scan
    {
        QString rootPath; // empty when directory is not in a repository
        QHash<QString, QString> byRelPath; // repo-relative path -> status code (see class comment)
        QString currentBranch; // "HEAD" when detached; empty when unknown
    };

    // Shared entry point for fetch/pull/push/checkout. Returns false
    // when the directory is empty or already has an operation running.
    bool startOperation(GitOperation operation, const QString& directory, const QString& branch,
                        const QString& remote, bool force);

    QThreadPool m_pool; // max 1 thread: git invocations are serialized
    QHash<QString, Scan> m_scans;
    QSet<QString> m_inFlight;
    QSet<QString> m_branchesInFlight;
    QSet<QString> m_operationInFlight;
    // Per-directory cancellation flags, shared with the running worker.
    QHash<QString, std::shared_ptr<std::atomic<bool>>> m_cancelFlags;
};

Q_DECLARE_METATYPE(GitStatusService::GitOperation)

} // namespace fc
