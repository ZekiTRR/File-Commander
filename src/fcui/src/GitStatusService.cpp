#include "fcui/GitStatusService.h"

#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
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

QString displayCode(const QString& xy)
{
    if (xy == QStringLiteral("??"))
    {
        return xy;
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

    QByteArray statusOutput;
    if (!runGit(gitExecutable,
               directory,
               {QStringLiteral("status"), QStringLiteral("--porcelain=v1"), QStringLiteral("-z"),
                QStringLiteral("--untracked-files=all")},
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
                    service->onStatusReady(directory, outcome.rootPath, outcome.byRelPath);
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
}

GitStatusService::~GitStatusService()
{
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
    if (it.value().rootPath.isEmpty())
    {
        return QString{}; // known non-repository directory
    }
    const QString absolute = QFileInfo(path).absoluteFilePath();
    const QString rel = QDir::cleanPath(QDir::fromNativeSeparators(QDir(it.value().rootPath).relativeFilePath(absolute)));
    if (rel.startsWith(QStringLiteral("../")) || rel == QStringLiteral(".."))
    {
        return QString{};
    }
    if (const auto found = it.value().byRelPath.constFind(rel); found != it.value().byRelPath.constEnd())
    {
        return *found;
    }
    if (QFileInfo(path).isDir())
    {
        const QString prefix = rel + u'/';
        for (const QString& known : it.value().byRelPath.keys())
        {
            if (known.startsWith(prefix))
            {
                return QStringLiteral("*");
            }
        }
    }
    return QString{};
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

void GitStatusService::onStatusReady(const QString& directory, const QString& rootPath,
                                     const QHash<QString, QString>& byRelPath)
{
    m_inFlight.remove(directory);
    m_scans.insert(directory, Scan{rootPath, byRelPath});
    emit statusReady(directory);
}

} // namespace fc
