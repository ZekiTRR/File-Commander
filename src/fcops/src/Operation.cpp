#include "fcops/Operation.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fcwin/FileOps.h"
#include "fcwin/Hash.h"
#include "fpfs/ArchivePath.h"
#include "fpfs/ArchiveProvider.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>

#include <algorithm>

namespace fc {
namespace {

constexpr char verifyAfterCopyKey[] = "operations/verifyAfterCopy";
constexpr char verificationAlgorithm[] = "SHA256";

QString statusToTarget(const OperationRequest& request)
{
    return request.targetDirectory;
}

QString partPath(const QString& base, int index)
{
    return QStringLiteral("%1.%2").arg(base).arg(index, 3, 10, QLatin1Char('0'));
}

std::uint64_t partsTotalSize(const QString& firstPart)
{
    if (!firstPart.endsWith(QStringLiteral(".001"), Qt::CaseInsensitive))
    {
        return 0;
    }
    const QString base = firstPart.left(firstPart.size() - 4);
    std::uint64_t total = 0;
    for (int index = 1;; ++index)
    {
        const QFileInfo info(partPath(base, index));
        if (!info.exists())
        {
            break;
        }
        total += static_cast<std::uint64_t>(info.size());
    }
    return total;
}

} // namespace

Operation::Operation(OperationRequest request, QObject* parent)
    : QObject(parent)
    , m_request(std::move(request))
    , m_verifyAfterCopy(Settings::instance().value(QLatin1String(verifyAfterCopyKey), false).toBool())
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
    case OperationType::Wipe:
        return tr("Wipe %1 item(s)").arg(m_request.sources.size());
    case OperationType::Split:
        return tr("Split file");
    case OperationType::Combine:
        return tr("Combine parts");
    case OperationType::Extract:
        return tr("Extract %1 item(s)").arg(m_request.sources.size());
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

bool Operation::canUndo() const
{
    const std::lock_guard lock(m_journalMutex);
    return !m_undoCreatedTargets.isEmpty() || !m_undoMovedPairs.isEmpty() || !m_undoCreatedDirectories.isEmpty();
}

QStringList Operation::undoCreatedTargets() const
{
    const std::lock_guard lock(m_journalMutex);
    return m_undoCreatedTargets;
}

QList<QPair<QString, QString>> Operation::undoMovedPairs() const
{
    const std::lock_guard lock(m_journalMutex);
    return m_undoMovedPairs;
}

QStringList Operation::undoCreatedDirectories() const
{
    const std::lock_guard lock(m_journalMutex);
    return m_undoCreatedDirectories;
}

void Operation::recordCreatedTarget(const QString& path)
{
    const std::lock_guard lock(m_journalMutex);
    m_undoCreatedTargets.append(path);
}

void Operation::recordMovedPair(const QString& source, const QString& target)
{
    const std::lock_guard lock(m_journalMutex);
    m_undoMovedPairs.append(qMakePair(source, target));
}

void Operation::recordCreatedDirectory(const QString& path)
{
    const std::lock_guard lock(m_journalMutex);
    m_undoCreatedDirectories.append(path);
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

void Operation::copyOneFile(const QString& source, const QString& target, bool topLevel)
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
    const bool targetExisted = QFileInfo::exists(target);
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

    if (move)
    {
        if (topLevel)
        {
            recordMovedPair(source, target);
        }
        return;
    }
    if (!targetExisted)
    {
        recordCreatedTarget(target);
    }
    if (m_verifyAfterCopy)
    {
        verifyCopy(source, target);
    }
}

void Operation::verifyCopy(const QString& source, const QString& target)
{
    const auto sourceHash = win::hashFile(source, QLatin1String(verificationAlgorithm));
    const auto targetHash = win::hashFile(target, QLatin1String(verificationAlgorithm));
    if (!sourceHash || !targetHash || *sourceHash != *targetHash)
    {
        addError(QStringLiteral("Verification failed: %1").arg(target));
    }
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
            const bool existed = QFileInfo::exists(targetPath);
            QDir().mkpath(targetPath);
            if (!existed && m_request.type == OperationType::Copy)
            {
                recordCreatedTarget(targetPath);
            }
        }
        else
        {
            QDir().mkpath(QFileInfo(targetPath).absolutePath());
            copyOneFile(sourcePath, targetPath, false);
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
                    else
                    {
                        recordMovedPair(source, target);
                    }
                }
                else
                {
                    recordMovedPair(source, target);
                }
            }
            else
            {
                const bool existed = QFileInfo::exists(target);
                if (QDir().mkpath(target) && !existed)
                {
                    recordCreatedTarget(target);
                }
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
        const bool existed = QFileInfo::exists(source);
        if (!QDir().mkpath(source))
        {
            addError(source + QStringLiteral(": could not create folder"));
        }
        else if (!existed)
        {
            recordCreatedDirectory(source);
        }
    }
}

void Operation::runWipe()
{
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
        if (auto result = win::wipeFile(source, progress); !result)
        {
            if (!m_cancel.load(std::memory_order_relaxed))
            {
                addError(result.error().message);
            }
        }
    }
}

void Operation::runSplit()
{
    const QString source = m_request.sources.value(0);
    const std::uint64_t partSize = m_request.option;
    if (source.isEmpty() || partSize == 0)
    {
        addError(tr("Split needs a file and a part size"));
        return;
    }
    QFile input(source);
    if (!input.open(QIODevice::ReadOnly))
    {
        addError(source + QStringLiteral(": ") + input.errorString());
        return;
    }

    constexpr std::uint64_t bufferSize = 1024 * 1024;
    QByteArray buffer(static_cast<qsizetype>(std::min(bufferSize, partSize)), Qt::Uninitialized);
    std::uint64_t written = 0;
    int partIndex = 1;
    while (!input.atEnd())
    {
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        QFile part(partPath(source, partIndex));
        if (!part.open(QIODevice::WriteOnly))
        {
            addError(part.fileName() + QStringLiteral(": ") + part.errorString());
            return;
        }
        std::uint64_t partWritten = 0;
        while (partWritten < partSize && !input.atEnd())
        {
            if (m_cancel.load(std::memory_order_relaxed))
            {
                return;
            }
            const auto toRead = static_cast<qint64>(
                std::min(static_cast<std::uint64_t>(buffer.size()), partSize - partWritten));
            const qint64 read = input.read(buffer.data(), toRead);
            if (read <= 0)
            {
                break;
            }
            if (part.write(buffer.constData(), read) != read)
            {
                addError(part.fileName() + QStringLiteral(": write failed"));
                return;
            }
            partWritten += static_cast<std::uint64_t>(read);
            written += static_cast<std::uint64_t>(read);
            report(written);
        }
        ++partIndex;
    }
}

void Operation::runCombine()
{
    const QString firstPart = m_request.sources.value(0);
    if (!firstPart.endsWith(QStringLiteral(".001"), Qt::CaseInsensitive))
    {
        addError(tr("Select the first part (.001)"));
        return;
    }
    const QString base = firstPart.left(firstPart.size() - 4);
    QString target = base;
    if (QFileInfo::exists(target))
    {
        target = base + QStringLiteral(".combined");
    }
    QFile output(target);
    if (!output.open(QIODevice::WriteOnly))
    {
        addError(target + QStringLiteral(": ") + output.errorString());
        return;
    }

    std::uint64_t written = 0;
    for (int index = 1;; ++index)
    {
        QFile part(partPath(base, index));
        if (!part.open(QIODevice::ReadOnly))
        {
            break; // no more parts
        }
        while (!part.atEnd())
        {
            if (m_cancel.load(std::memory_order_relaxed))
            {
                return;
            }
            waitPauseAware();
            const QByteArray chunk = part.read(1024 * 1024);
            if (chunk.isEmpty())
            {
                break;
            }
            if (output.write(chunk) != chunk.size())
            {
                addError(target + QStringLiteral(": write failed"));
                return;
            }
            written += static_cast<std::uint64_t>(chunk.size());
            report(written);
        }
    }
}

void Operation::runExtract()
{
    QString currentArchive;
    std::shared_ptr<ArchiveProvider> provider;
    for (const QString& source : m_request.sources)
    {
        if (m_cancel.load(std::memory_order_relaxed))
        {
            return;
        }
        waitPauseAware();
        const ArchiveLocation location = parseArchivePath(source);
        if (!location.isArchive)
        {
            addError(source + QStringLiteral(": not an archive path"));
            continue;
        }
        if (location.archiveFile != currentArchive)
        {
            currentArchive = location.archiveFile;
            provider.reset();
            auto opened = ArchiveProvider::open(currentArchive);
            if (!opened)
            {
                addError(opened.error());
                continue;
            }
            provider = *opened;
        }
        if (provider == nullptr)
        {
            continue;
        }
        setCurrentFile(source);
        if (auto result = provider->extract(location.inner, m_request.targetDirectory); !result)
        {
            addError(result.error());
        }
    }
    m_processed.store(m_total.load(std::memory_order_relaxed), std::memory_order_relaxed);
}

void Operation::run()
{
    setStatus(OperationStatus::Running);
    std::uint64_t total = computeTotalSize();
    if (m_request.type == OperationType::Combine)
    {
        total = partsTotalSize(m_request.sources.value(0));
    }
    m_total.store(total, std::memory_order_relaxed);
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
    case OperationType::Wipe:
        runWipe();
        break;
    case OperationType::Split:
        runSplit();
        break;
    case OperationType::Combine:
        runCombine();
        break;
    case OperationType::Extract:
        runExtract();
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
