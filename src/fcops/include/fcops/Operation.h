#pragma once

#include <QList>
#include <QObject>
#include <QPair>
#include <QString>
#include <QStringList>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>

class QFileInfo;

namespace fc {

enum class OperationType
{
    Copy,
    Move,
    Delete,
    Recycle,
    CreateDirectory,
    Wipe,
    Split,
    Combine,
    Extract,
};

enum class ConflictPolicy
{
    Overwrite,
    Skip,
    AutoRename,
};

enum class OperationStatus
{
    Queued,
    Running,
    Paused,
    Cancelled,
    Succeeded,
    Failed,
};

struct OperationRequest
{
    OperationType type = OperationType::Copy;
    QStringList sources; // absolute paths (for CreateDirectory: the directories to create)
    QString targetDirectory; // destination for Copy/Move
    ConflictPolicy conflictPolicy = ConflictPolicy::AutoRename;
    std::uint64_t option = 0; // operation-specific numeric option (Split: part size in bytes)
};

// One queued file operation. run() executes on a worker thread; progress and
// status are read through atomics, signals are delivered to the UI thread.
class Operation final : public QObject
{
    Q_OBJECT

public:
    explicit Operation(OperationRequest request, QObject* parent = nullptr);

    [[nodiscard]] const OperationRequest& request() const noexcept;
    [[nodiscard]] QString title() const;
    [[nodiscard]] OperationStatus status() const noexcept;
    [[nodiscard]] std::uint64_t processedBytes() const noexcept;
    [[nodiscard]] std::uint64_t totalBytes() const noexcept;
    [[nodiscard]] QString currentFile() const;
    [[nodiscard]] QStringList errors() const;
    [[nodiscard]] bool isCancelled() const noexcept;

    // Undo journal. It is filled on the worker thread while the operation runs
    // and is safe to read from any thread afterwards. Created entries are in
    // creation order, so an undo should remove them in reverse order.
    [[nodiscard]] bool canUndo() const;
    [[nodiscard]] QStringList undoCreatedTargets() const;
    [[nodiscard]] QList<QPair<QString, QString>> undoMovedPairs() const;
    [[nodiscard]] QStringList undoCreatedDirectories() const;

    void requestCancel();
    void setPaused(bool paused);

    // Runs on a worker thread.
    void run();

signals:
    void progressChanged();
    void finished();

private:
    void setStatus(OperationStatus status) noexcept;
    void report(std::uint64_t processedBytes);
    void setCurrentFile(const QString& path);
    void addError(const QString& message);
    void waitWhilePaused();
    void waitPauseAware(); // pause check used from progress callbacks

    std::uint64_t computeTotalSize() const;
    QString resolveTarget(const QString& source, const QFileInfo& info) const;
    void copyOneFile(const QString& source, const QString& target, bool topLevel = true);
    void copyTree(const QString& sourceDirectory, const QString& targetDirectory);
    void verifyCopy(const QString& source, const QString& target);
    void recordCreatedTarget(const QString& path);
    void recordMovedPair(const QString& source, const QString& target);
    void recordCreatedDirectory(const QString& path);
    void runCopyOrMove();
    void runDelete(bool recycle);
    void runCreateDirectory();
    void runWipe();
    void runSplit();
    void runCombine();
    void runExtract();

    OperationRequest m_request;
    std::atomic<OperationStatus> m_status{OperationStatus::Queued};
    std::atomic<std::uint64_t> m_processed{0};
    std::atomic<std::uint64_t> m_total{0};
    std::atomic<bool> m_cancel{false};
    std::atomic<bool> m_pause{false};
    mutable std::mutex m_textMutex;
    QString m_currentFile;
    QStringList m_errors;
    std::mutex m_pauseMutex;
    std::condition_variable m_pauseCondition;
    mutable std::mutex m_journalMutex;
    QStringList m_undoCreatedTargets;
    QList<QPair<QString, QString>> m_undoMovedPairs;
    QStringList m_undoCreatedDirectories;
    bool m_verifyAfterCopy = false; // snapshotted from settings when enqueued
};

} // namespace fc
