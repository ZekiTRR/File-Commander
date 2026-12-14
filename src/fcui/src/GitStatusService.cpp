#include "fcui/GitStatusService.h"

#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QMetaType>
#include <QPointer>
#include <QProcess>
#include <QRunnable>
#include <QStandardPaths>

namespace fc {
namespace {

struct ScanOutcome
{
    QString rootPath;
    QHash<QString, QString> byRelPath;
    QString currentBranch;
};

bool runGit(const QString& gitExecutable, const QString& directory, const QStringList& arguments,
            QByteArray& output)
{
    QProcess process;
    process.setProgram(gitExecutable);
    process.setArguments(QStringList{QStringLiteral("-C"), directory} + arguments);
    process.start();
    if (!process.waitForFinished(30000) || process.exitStatus() != QProcess::NormalExit
        || process.exitCode() != 0)
    {
        return false;
    }
    output = process.readAllStandardOutput();
    return true;
}

struct GitRunResult
{
    bool ok = false;       // process ran and exited with code 0
    bool cancelled = false;
    int exitCode = -1;
    QString stdOut;
    QString stdErr;
};

// Runs git on the worker thread, polling in short slices so a
// cancellation request (shared flag) kills the process promptly and the
// pipes are drained while waiting (a plain waitForFinished() could stall
// forever on a full pipe for chatty commands like push).
GitRunResult runGitCancellable(const QString& gitExecutable, const QString& directory,
                               const QStringList& arguments,
                               const std::shared_ptr<std::atomic<bool>>& cancelFlag)
{
    GitRunResult result;
    QProcess process;
    process.setProgram(gitExecutable);
    process.setArguments(QStringList{QStringLiteral("-C"), directory} + arguments);
    process.start();
    QByteArray out;
    QByteArray err;
    while (true)
    {
        if (process.waitForFinished(100))
        {
            break;
        }
        out += process.readAllStandardOutput();
        err += process.readAllStandardError();
        if (cancelFlag != nullptr && cancelFlag->load(std::memory_order_relaxed))
        {
            process.kill();
            (void)process.waitForFinished(3000);
            out += process.readAllStandardOutput();
            err += process.readAllStandardError();
            result.cancelled = true;
            result.stdOut = QString::fromUtf8(out);
            result.stdErr = QString::fromUtf8(err);
            result.exitCode = process.exitCode();
            return result;
        }
        if (process.state() == QProcess::NotRunning)
        {
            break; // failed to start / crashed: waitForFinished already timed out once
        }
    }
    out += process.readAllStandardOutput();
    err += process.readAllStandardError();
    result.stdOut = QString::fromUtf8(out);
    result.stdErr = QString::fromUtf8(err);
    result.exitCode = process.exitCode();
    result.ok = process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
    return result;
}

QString firstNonEmptyLine(const QString& text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
    {
        return trimmed;
    }
    const int newline = trimmed.indexOf(u'\n');
    return newline >= 0 ? trimmed.left(newline).trimmed() : trimmed;
}

QString displayCode(const QString& xy)
{
    if (xy == QStringLiteral("??"))
    {
        return xy;
    }
    if (xy == QStringLiteral("!!"))
    {
        return QStringLiteral("!");
    }
    // Prefer the worktree (second) column, fall back to the index column.
    const QChar worktree = xy.size() > 1 ? xy.at(1) : QChar(u' ');
    if (worktree != u' ' && worktree != u'?')
    {
        return QString(worktree);
    }
    const QChar index = xy.isEmpty() ? QChar(u' ') : xy.at(0);
    return index == u' ' ? QString() : QString(index);
}

ScanOutcome computeGitStatus(const QString& directory)
{
    ScanOutcome outcome;
    const QString gitExecutable = QStandardPaths::findExecutable(QStringLiteral("git"));
    if (gitExecutable.isEmpty())
    {
        return outcome;
    }
    QByteArray topLevel;
    if (!runGit(gitExecutable, directory, {QStringLiteral("rev-parse"), QStringLiteral("--show-toplevel")}, topLevel))
    {
        return outcome;
    }
    outcome.rootPath = QDir::cleanPath(QDir::fromNativeSeparators(QString::fromUtf8(topLevel).trimmed()));
    if (outcome.rootPath.isEmpty())
    {
        return outcome;
    }

    QByteArray branchOutput;
    if (runGit(gitExecutable,
               directory,
               {QStringLiteral("rev-parse"), QStringLiteral("--abbrev-ref"), QStringLiteral("HEAD")},
               branchOutput))
    {
        outcome.currentBranch = QString::fromUtf8(branchOutput).trimmed(); // "HEAD" when detached
    }

    QByteArray statusOutput;
    if (!runGit(gitExecutable,
               directory,
               {QStringLiteral("status"), QStringLiteral("--porcelain=v1"), QStringLiteral("-z"),
                QStringLiteral("--untracked-files=all"), QStringLiteral("--ignored=matching")},
               statusOutput))
    {
        outcome.rootPath.clear();
        return outcome;
    }
    const QStringList tokens = QString::fromUtf8(statusOutput).split(u'\0');
    for (qsizetype i = 0; i < tokens.size(); ++i)
    {
        const QString token = tokens.at(i);
        if (token.size() < 4)
        {
            continue;
        }
        const QString code = token.left(2);
        const QString relPath = QDir::cleanPath(token.mid(3));
        if (!relPath.isEmpty() && relPath != QStringLiteral("."))
        {
            outcome.byRelPath.insert(relPath, displayCode(code));
        }
        if (code.contains(u'R') || code.contains(u'C'))
        {
            ++i; // -z renames carry the source path in the following token
        }
    }
    return outcome;
}

class GitStatusRunnable final : public QRunnable
{
public:
    GitStatusRunnable(QPointer<GitStatusService> service, QString directory)
        : m_service(std::move(service))
        , m_directory(std::move(directory))
    {
    }

    void run() override
    {
        const ScanOutcome outcome = computeGitStatus(m_directory);
        const QPointer<GitStatusService> service = m_service;
        if (service == nullptr)
        {
            return;
        }
        QMetaObject::invokeMethod(
            service,
            [service, directory = m_directory, outcome] {
                if (service != nullptr)
                {
                    service->onStatusReady(directory, outcome.rootPath, outcome.byRelPath,
                                           outcome.currentBranch);
                }
            },
            Qt::QueuedConnection);
    }

private:
    QPointer<GitStatusService> m_service;
    QString m_directory;
};

class GitOperationRunnable final : public QRunnable
{
public:
    GitOperationRunnable(QPointer<GitStatusService> service, GitStatusService::GitOperation operation,
                         QString directory, QString branch, QString remote, bool force,
                         std::shared_ptr<std::atomic<bool>> cancelFlag)
        : m_service(std::move(service))
        , m_operation(operation)
        , m_directory(std::move(directory))
        , m_branch(std::move(branch))
        , m_remote(std::move(remote))
        , m_force(force)
        , m_cancelFlag(std::move(cancelFlag))
    {
    }

    void run() override
    {
        const QString gitExecutable = QStandardPaths::findExecutable(QStringLiteral("git"));
        bool success = false;
        QString message;
        if (gitExecutable.isEmpty())
        {
            message = QStringLiteral("git was not found on PATH.");
        }
        else if (m_operation == GitStatusService::GitOperation::Checkout && !m_force)
        {
            // Refuse to switch branches over uncommitted tracked changes
            // (untracked files never block). git itself would also refuse
            // conflicting switches, but an explicit pre-check produces a
            // clear message and never starts a half-finished switch.
            const GitRunResult status = runGitCancellable(
                gitExecutable,
                m_directory,
                {QStringLiteral("status"), QStringLiteral("--porcelain"), QStringLiteral("--untracked-files=no")},
                m_cancelFlag);
            if (status.cancelled)
            {
                message = QStringLiteral("Operation cancelled.");
            }
            else if (!status.stdOut.trimmed().isEmpty())
            {
                message = QStringLiteral("Refusing to switch to branch '%1': uncommitted changes present. "
                                         "Commit or stash them first, or force the checkout.")
                              .arg(m_branch);
            }
            else
            {
                runOperation(gitExecutable, success, message);
            }
        }
        else
        {
            runOperation(gitExecutable, success, message);
        }

        const QPointer<GitStatusService> service = m_service;
        if (service == nullptr)
        {
            return;
        }
        QMetaObject::invokeMethod(
            service,
            [service, operation = m_operation, directory = m_directory, success, message] {
                if (service != nullptr)
                {
                    service->onOperationFinished(operation, directory, success, message);
                }
            },
            Qt::QueuedConnection);
    }

private:
    void runOperation(const QString& gitExecutable, bool& success, QString& message)
    {
        QStringList arguments;
        QString doneText;
        switch (m_operation)
        {
        case GitStatusService::GitOperation::Fetch:
            arguments = {QStringLiteral("fetch")};
            if (!m_remote.isEmpty())
            {
                arguments.append(m_remote);
            }
            doneText = QStringLiteral("Fetch completed.");
            break;
        case GitStatusService::GitOperation::Pull:
            arguments = {QStringLiteral("pull"), QStringLiteral("--ff-only")};
            if (!m_remote.isEmpty())
            {
                arguments.append(m_remote);
            }
            else if (!m_branch.isEmpty())
            {
                arguments.append(QStringLiteral("origin")); // first positional is the remote
            }
            if (!m_branch.isEmpty())
            {
                arguments.append(m_branch);
            }
            doneText = QStringLiteral("Pull completed.");
            break;
        case GitStatusService::GitOperation::Push:
            arguments = {QStringLiteral("push")};
            if (!m_remote.isEmpty())
            {
                arguments.append(m_remote);
            }
            else if (!m_branch.isEmpty())
            {
                arguments.append(QStringLiteral("origin"));
            }
            if (!m_branch.isEmpty())
            {
                arguments.append(m_branch);
            }
            doneText = QStringLiteral("Push completed.");
            break;
        case GitStatusService::GitOperation::Checkout:
            arguments = {QStringLiteral("checkout")};
            if (m_force)
            {
                arguments.append(QStringLiteral("-f"));
            }
            arguments.append(m_branch);
            doneText = QStringLiteral("Switched to branch '%1'.").arg(m_branch);
            break;
        }

        const GitRunResult result = runGitCancellable(gitExecutable, m_directory, arguments, m_cancelFlag);
        if (result.cancelled)
        {
            success = false;
            message = QStringLiteral("Operation cancelled.");
            return;
        }
        success = result.ok;
        if (result.ok)
        {
            const QString out = result.stdOut.trimmed();
            const QString err = result.stdErr.trimmed();
            message = !out.isEmpty() ? out : (!err.isEmpty() ? err : doneText);
        }
        else
        {
            QString detail = firstNonEmptyLine(result.stdErr);
            if (detail.isEmpty())
            {
                detail = firstNonEmptyLine(result.stdOut);
            }
            if (detail.isEmpty())
            {
                detail = QStringLiteral("git %1 failed (exit code %2).")
                             .arg(arguments.isEmpty() ? QString{} : arguments.first())
                             .arg(result.exitCode);
            }
            message = detail;
        }
    }

    QPointer<GitStatusService> m_service;
    GitStatusService::GitOperation m_operation;
    QString m_directory;
    QString m_branch;
    QString m_remote;
    bool m_force = false;
    std::shared_ptr<std::atomic<bool>> m_cancelFlag;
};

class GitBranchesRunnable final : public QRunnable
{
public:
    GitBranchesRunnable(QPointer<GitStatusService> service, QString directory)
        : m_service(std::move(service))
        , m_directory(std::move(directory))
    {
    }

    void run() override
    {
        QStringList branches;
        QString current;
        const QString gitExecutable = QStandardPaths::findExecutable(QStringLiteral("git"));
        if (!gitExecutable.isEmpty())
        {
            QByteArray branchOutput;
            if (runGit(gitExecutable,
                       m_directory,
                       {QStringLiteral("branch"), QStringLiteral("--format=%(refname:short)")},
                       branchOutput))
            {
                const QStringList lines = QString::fromUtf8(branchOutput).split(u'\n');
                for (const QString& line : lines)
                {
                    const QString name = line.trimmed();
                    if (!name.isEmpty())
                    {
                        branches.append(name);
                    }
                }
            }
            QByteArray currentOutput;
            if (runGit(gitExecutable,
                       m_directory,
                       {QStringLiteral("rev-parse"), QStringLiteral("--abbrev-ref"), QStringLiteral("HEAD")},
                       currentOutput))
            {
                current = QString::fromUtf8(currentOutput).trimmed();
            }
        }

        const QPointer<GitStatusService> service = m_service;
        if (service == nullptr)
        {
            return;
        }
        QMetaObject::invokeMethod(
            service,
            [service, directory = m_directory, branches, current] {
                if (service != nullptr)
                {
                    service->onBranchesReady(directory, branches, current);
                }
            },
            Qt::QueuedConnection);
    }

private:
    QPointer<GitStatusService> m_service;
    QString m_directory;
};

} // namespace

GitStatusService::GitStatusService(QObject* parent)
    : QObject(parent)
{
    m_pool.setMaxThreadCount(1);
    // operationStarted/Finished carry the enum across (potentially
    // queued) connections.
    (void)qRegisterMetaType<GitOperation>("fc::GitStatusService::GitOperation");
}

GitStatusService::~GitStatusService()
{
    cancelAllOperations(); // let running git processes stop promptly
    m_pool.clear();
    m_pool.waitForDone();
}

std::optional<QString> GitStatusService::cachedStatus(const QString& directory, const QString& path) const
{
    const auto it = m_scans.constFind(directory);
    if (it == m_scans.constEnd())
    {
        return std::nullopt;
    }
    const Scan& scan = it.value();
    if (scan.rootPath.isEmpty())
    {
        return QString{}; // known non-repository directory
    }
    const QString absolute = QFileInfo(path).absoluteFilePath();
    const QString rel = QDir::cleanPath(QDir::fromNativeSeparators(QDir(scan.rootPath).relativeFilePath(absolute)));
    if (rel == QStringLiteral("..") || rel.startsWith(QStringLiteral("../")) || QDir::isAbsolutePath(rel))
    {
        return QString{}; // outside the repository
    }
    if (const auto found = scan.byRelPath.constFind(rel); found != scan.byRelPath.constEnd())
    {
        return *found;
    }
    // git reports an ignored directory itself (matching mode), so every
    // path below a known ignored directory is ignored as well.
    QString ancestor = rel;
    for (qsizetype slash = ancestor.lastIndexOf(u'/'); slash > 0; slash = ancestor.lastIndexOf(u'/'))
    {
        ancestor.truncate(slash);
        const auto found = scan.byRelPath.constFind(ancestor);
        if (found != scan.byRelPath.constEnd() && *found == QStringLiteral("!"))
        {
            return QStringLiteral("!");
        }
    }
    if (rel == QStringLiteral(".") || QFileInfo(path).isDir())
    {
        // The repository root matches every entry; other directories only
        // their "dir/" descendants. Ignored-only contents report "!".
        const QString prefix = rel == QStringLiteral(".") ? QString{} : rel + u'/';
        bool hasIgnored = false;
        for (auto known = scan.byRelPath.constBegin(); known != scan.byRelPath.constEnd(); ++known)
        {
            if (!known.key().startsWith(prefix))
            {
                continue;
            }
            if (known.value() != QStringLiteral("!"))
            {
                return QStringLiteral("*");
            }
            hasIgnored = true;
        }
        if (hasIgnored)
        {
            return QStringLiteral("!");
        }
    }
    return QStringLiteral("="); // inside the repository: tracked and unmodified
}

QString GitStatusService::statusDescription(const QString& code)
{
    if (code.isEmpty())
    {
        return QStringLiteral("Not in a Git repository");
    }
    if (code == QStringLiteral("M"))
    {
        return QStringLiteral("Modified");
    }
    if (code == QStringLiteral("A"))
    {
        return QStringLiteral("Added");
    }
    if (code == QStringLiteral("D"))
    {
        return QStringLiteral("Deleted");
    }
    if (code == QStringLiteral("R"))
    {
        return QStringLiteral("Renamed");
    }
    if (code == QStringLiteral("C"))
    {
        return QStringLiteral("Copied");
    }
    if (code == QStringLiteral("U"))
    {
        return QStringLiteral("Unmerged/conflict");
    }
    if (code == QStringLiteral("??"))
    {
        return QStringLiteral("Untracked");
    }
    if (code == QStringLiteral("!"))
    {
        return QStringLiteral("Ignored");
    }
    if (code == QStringLiteral("="))
    {
        return QStringLiteral("Unmodified (tracked)");
    }
    if (code == QStringLiteral("*"))
    {
        return QStringLiteral("Contains changes");
    }
    return code; // unknown/type-change codes stay readable as-is
}

void GitStatusService::request(const QString& directory)
{
    if (directory.isEmpty() || m_scans.contains(directory) || m_inFlight.contains(directory))
    {
        return;
    }
    m_inFlight.insert(directory);
    m_pool.start(new GitStatusRunnable(this, directory));
}

void GitStatusService::invalidate(const QString& directory)
{
    m_scans.remove(directory);
}

std::optional<QString> GitStatusService::currentBranch(const QString& directory) const
{
    const auto it = m_scans.constFind(directory);
    if (it == m_scans.constEnd() || it.value().rootPath.isEmpty())
    {
        return std::nullopt; // unknown yet, or known non-repository
    }
    return it.value().currentBranch;
}

void GitStatusService::requestBranches(const QString& directory)
{
    if (directory.isEmpty() || m_branchesInFlight.contains(directory))
    {
        return;
    }
    m_branchesInFlight.insert(directory);
    m_pool.start(new GitBranchesRunnable(this, directory));
}

bool GitStatusService::startOperation(GitOperation operation, const QString& directory, const QString& branch,
                                      const QString& remote, bool force)
{
    if (directory.isEmpty() || m_operationInFlight.contains(directory))
    {
        return false;
    }
    auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
    m_cancelFlags.insert(directory, cancelFlag);
    m_operationInFlight.insert(directory);
    emit operationStarted(operation, directory);
    m_pool.start(new GitOperationRunnable(this, operation, directory, branch, remote, force, cancelFlag));
    return true;
}

bool GitStatusService::fetch(const QString& directory, const QString& remote)
{
    return startOperation(GitOperation::Fetch, directory, {}, remote, false);
}

bool GitStatusService::pull(const QString& directory, const QString& remote, const QString& branch)
{
    return startOperation(GitOperation::Pull, directory, branch, remote, false);
}

bool GitStatusService::push(const QString& directory, const QString& remote, const QString& branch)
{
    return startOperation(GitOperation::Push, directory, branch, remote, false);
}

bool GitStatusService::checkout(const QString& directory, const QString& branch, bool force)
{
    if (branch.trimmed().isEmpty())
    {
        return false;
    }
    return startOperation(GitOperation::Checkout, directory, branch, {}, force);
}

bool GitStatusService::hasOperationInFlight(const QString& directory) const
{
    return m_operationInFlight.contains(directory);
}

void GitStatusService::cancelOperation(const QString& directory)
{
    const auto it = m_cancelFlags.constFind(directory);
    if (it != m_cancelFlags.constEnd() && it.value() != nullptr)
    {
        it.value()->store(true, std::memory_order_relaxed);
    }
}

void GitStatusService::cancelAllOperations()
{
    for (const auto& flag : m_cancelFlags)
    {
        if (flag != nullptr)
        {
            flag->store(true, std::memory_order_relaxed);
        }
    }
}

void GitStatusService::onStatusReady(const QString& directory, const QString& rootPath,
                                     const QHash<QString, QString>& byRelPath, const QString& currentBranchValue)
{
    m_inFlight.remove(directory);
    m_scans.insert(directory, Scan{rootPath, byRelPath, currentBranchValue});
    emit statusReady(directory);
}

void GitStatusService::onBranchesReady(const QString& directory, const QStringList& branches,
                                       const QString& current)
{
    m_branchesInFlight.remove(directory);
    emit branchesReady(directory, branches, current);
}

void GitStatusService::onOperationFinished(GitOperation operation, const QString& directory, bool success,
                                           const QString& message)
{
    m_operationInFlight.remove(directory);
    m_cancelFlags.remove(directory);
    emit operationFinished(operation, directory, success, message);
    if (!success)
    {
        return;
    }
    // Refresh badges (and the cached current branch) after any successful
    // mutation; a checkout also changes which branch is current, so
    // refresh the branch list too.
    invalidate(directory);
    request(directory);
    if (operation == GitOperation::Checkout)
    {
        requestBranches(directory);
    }
}

} // namespace fc
