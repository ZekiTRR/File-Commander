#include "fcops/Operation.h"

#include "fccore/PathUtils.h"
#include "fcwin/FileOps.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>

#include <algorithm>

namespace fc {
namespace {

QString statusToTarget(const OperationRequest& request)
{
    return request.targetDirectory;
}

} // namespace

Operation::Operation(OperationRequest request, QObject* parent)
    : QObject(parent)
    , m_request(std::move(request))
{
}

const OperationRequest& Operation::request() const noexcept
{
    return m_request;
}

QString Operation::title() const
{
    switch (m_request.type)
    {
    case OperationType::Copy:
        return tr("Copy %1 item(s) to %2").arg(m_request.sources.size()).arg(QDir::toNativeSeparators(statusToTarget(m_request)));
    case OperationType::Move:
        return tr("Move %1 item(s) to %2").arg(m_request.sources.size()).arg(QDir::toNativeSeparators(statusToTarget(m_request)));
    case OperationType::Delete:
        return tr("Delete %1 item(s)").arg(m_request.sources.size());
    case OperationType::Recycle:
        return tr("Recycle %1 item(s)").arg(m_request.sources.size());
    case OperationType::CreateDirectory:
        return tr("Create folder");
    }
    return {};
}

OperationStatus Operation::status() const noexcept
{
    return m_status.load(std::memory_order_relaxed);
}

std::uint64_t Operation::processedBytes() const noexcept
{
    return m_processed.load(std::memory_order_relaxed);
}

std::uint64_t Operation::totalBytes() const noexcept
{
    return m_total.load(std::memory_order_relaxed);
}

QString Operation::currentFile() const
{
    const std::lock_guard lock(m_textMutex);
    return m_currentFile;
}

QStringList Operation::errors() const
{
    const std::lock_guard lock(m_textMutex);
    return m_errors;
}

bool Operation::isCancelled() const noexcept
{
    return m_cancel.load(std::memory_order_relaxed);
}

void Operation::requestCancel()
{
    m_cancel.store(true, std::memory_order_relaxed);
    {
        const std::lock_guard lock(m_pauseMutex);
    }
    m_pauseCondition.notify_all();
}

void Operation::setPaused(bool paused)
{
    m_pause.store(paused, std::memory_order_relaxed);
    if (!paused)
    {
        {
            const std::lock_guard lock(m_pauseMutex);
        }
        m_pauseCondition.notify_all();
        m_status.store(OperationStatus::Running, std::memory_order_relaxed);
    }
    else if (m_status.load(std::memory_order_relaxed) == OperationStatus::Running)
    {
        m_status.store(OperationStatus::Paused, std::memory_order_relaxed);
    }
    emit progressChanged();
}

void Operation::setStatus(OperationStatus status) noexcept
{
    m_status.store(status, std::memory_order_relaxed);
}

void Operation::report(std::uint64_t processedBytes)
{
    m_processed.store(processedBytes, std::memory_order_relaxed);
    emit progressChanged();
}

void Operation::setCurrentFile(const QString& path)
{
    {
        const std::lock_guard lock(m_textMutex);
        m_currentFile = path;
    }
    emit progressChanged();
}

void Operation::addError(const QString& message)
{
    {
        const std::lock_guard lock(m_textMutex);
        m_errors.append(message);
    }
    emit progressChanged();
}

void Operation::waitWhilePaused()
{
    if (!m_pause.load(std::memory_order_relaxed))
    {
        return;
    }
    std::unique_lock lock(m_pauseMutex);
    m_pauseCondition.wait(lock, [this] {
        return !m_pause.load(std::memory_order_relaxed) || m_cancel.load(std::memory_order_relaxed);
    });
}

void Operation::waitPauseAware()
{
    waitWhilePaused();
}

std::uint64_t Operation::computeTotalSize() const
{
    std::uint64_t total = 0;
    for (const QString& source : m_request.sources)
    {
        if (m_cancel.load(std::memory_order_relaxed))
        {
            break;
        }
        const QFileInfo info(source);
        if (info.isDir() && !info.isSymLink())
        {
            QDirIterator iterator(source, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
            while (iterator.hasNext())
            {
                iterator.next();
                total += static_cast<std::uint64_t>(iterator.fileInfo().size());
            }
        }
        else
        {
            total += static_cast<std::uint64_t>(info.size());
        }
    }
    return total;
}

QString Operation::resolveTarget(const QString& source, const QFileInfo& info) const
{
    Q_UNUSED(source)
    const QString candidate = joinPath(m_request.targetDirectory, info.fileName());
    if (!QFileInfo::exists(candidate))
    {
        return candidate;
    }

    switch (m_request.conflictPolicy)
    {
    case ConflictPolicy::Overwrite:
        return candidate;
    case ConflictPolicy::Skip:
        return {};
    case ConflictPolicy::AutoRename:
        break;
    }

    const QString base = info.completeBaseName();
    const QString suffix = info.suffix();
    const QString suffixPart = suffix.isEmpty() ? QString() : u'.' + suffix;
    for (int counter = 2; counter < 10000; ++counter)
    {
        const QString renamed = QStringLiteral("%1 (%2)%3").arg(base).arg(counter).arg(suffixPart);
        const QString path = joinPath(m_request.targetDirectory, renamed);
        if (!QFileInfo::exists(path))
        {
            return path;
        }
    }
    return {};
}

void Operation::copyOneFile(const QString& source, const QString& target)
{
    if (m_cancel.load(std::memory_order_relaxed))
    {
        return;
    }
    waitPauseAware();
    setCurrentFile(source);

    const std::uint64_t base = m_processed.load(std::memory_order_relaxed);
    const auto progress = [this, base](std::uint64_t done, std::uint64_t) {
        report(base + done);
        waitPauseAware();
        return !m_cancel.load(std::memory_order_relaxed);
    };

    const bool move = m_request.type == OperationType::Move;
    auto result = move ? win::moveFile(source, target, progress) : win::copyFile(source, target, progress);
    if (!result)
    {
        if (!m_cancel.load(std::memory_order_relaxed))
        {
            addError(result.error().message);
        }
        return;
    }
    const std::uint64_t size = static_cast<std::uint64_t>(QFileInfo(source).size());
    report(base + size);
}

void Operation::copyTree(const QString& sourceDirectory, const QString& targetDirectory)
{
    QDirIterator iterator(sourceDirectory,
                          QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                          QDirIterator::Subdirectories);
    while (iterator.hasNext())
    {
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        const QString sourcePath = iterator.next();
        const QFileInfo info = iterator.fileInfo();
        const QString relative = sourcePath.mid(sourceDirectory.size() + 1);
        const QString targetPath = joinPath(targetDirectory, relative);
        if (info.isDir() && !info.isSymLink())
        {
            QDir().mkpath(targetPath);
        }
        else
        {
            QDir().mkpath(QFileInfo(targetPath).absolutePath());
            copyOneFile(sourcePath, targetPath);
        }
    }
}

void Operation::runCopyOrMove()
{
    for (const QString& source : m_request.sources)
    {
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        const QFileInfo info(source);
        if (!info.exists())
        {
            addError(source + QStringLiteral(": not found"));
            continue;
        }
        const QString target = resolveTarget(source, info);
        if (target.isEmpty())
        {
            continue; // skipped by conflict policy
        }

        if (info.isDir() && !info.isSymLink())
        {
            if (m_request.type == OperationType::Move)
            {
                setCurrentFile(source);
                const std::uint64_t base = m_processed.load(std::memory_order_relaxed);
                const auto progress = [this, base](std::uint64_t done, std::uint64_t) {
                    report(base + done);
                    waitPauseAware();
                    return !m_cancel.load(std::memory_order_relaxed);
                };
                if (auto result = win::moveFile(source, target, progress); !result)
                {
                    if (m_cancel.load(std::memory_order_relaxed))
                    {
                        return;
                    }
                    // Cross-volume directory moves are not handled by the Win32 API;
                    // fall back to copy + delete.
                    QDir().mkpath(target);
                    copyTree(source, target);
                    const auto deleted = win::deletePath(source, [](std::uint64_t, std::uint64_t) { return true; });
                    if (!deleted)
                    {
                        addError(deleted.error().message);
                    }
                }
            }
            else
            {
                QDir().mkpath(target);
                copyTree(source, target);
            }
        }
        else
        {
            copyOneFile(source, target);
        }
    }
}

void Operation::runDelete(bool recycle)
{
    if (recycle)
    {
        setCurrentFile(QString());
        if (auto result = win::recyclePaths(m_request.sources); !result)
        {
            addError(result.error().message);
        }
        report(m_total.load(std::memory_order_relaxed));
        return;
    }

    for (const QString& source : m_request.sources)
    {
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        setCurrentFile(source);
        const std::uint64_t base = m_processed.load(std::memory_order_relaxed);
        const auto progress = [this, base](std::uint64_t done, std::uint64_t) {
            report(base + done);
            return !m_cancel.load(std::memory_order_relaxed);
        };
        if (auto result = win::deletePath(source, progress); !result)
        {
            if (!m_cancel.load(std::memory_order_relaxed))
            {
                addError(result.error().message);
            }
        }
    }
}

void Operation::runCreateDirectory()
{
    for (const QString& source : m_request.sources)
    {
        if (!QDir().mkpath(source))
        {
            addError(source + QStringLiteral(": could not create folder"));
        }
    }
}

void Operation::run()
{
    setStatus(OperationStatus::Running);
    m_total.store(computeTotalSize(), std::memory_order_relaxed);
    emit progressChanged();

    switch (m_request.type)
    {
    case OperationType::Copy:
    case OperationType::Move:
        runCopyOrMove();
        break;
    case OperationType::Delete:
        runDelete(false);
        break;
    case OperationType::Recycle:
        runDelete(true);
        break;
    case OperationType::CreateDirectory:
        runCreateDirectory();
        break;
    }

    if (m_cancel.load(std::memory_order_relaxed))
    {
        setStatus(OperationStatus::Cancelled);
    }
    else if (!errors().isEmpty())
    {
        setStatus(OperationStatus::Failed);
    }
    else
    {
        setStatus(OperationStatus::Succeeded);
    }
    emit progressChanged();
    emit finished();
}

} // namespace fc
