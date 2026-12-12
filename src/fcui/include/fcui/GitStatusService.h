#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QThreadPool>

#include <optional>

namespace fc {

// Lazily scans a directory's Git repository (git status --porcelain) on a
// worker and caches per-path status codes for the model:
// "M" modified, "A" added, "D" deleted, "R" renamed, "??" untracked,
// "*" for a directory containing changed descendants, "" for clean files
// (and for directories that are not part of any repository once scanned).
// cachedStatus returns nullopt while a scan for the directory has not
// finished yet; callers should then request() and repaint on statusReady.
class GitStatusService final : public QObject
{
    Q_OBJECT

public:
    explicit GitStatusService(QObject* parent = nullptr);
    ~GitStatusService() override;

    GitStatusService(const GitStatusService&) = delete;
    GitStatusService& operator=(const GitStatusService&) = delete;

    // Status of `path` according to the completed scan of `directory`
    // (the panel directory), or nullopt when no scan has finished yet.
    [[nodiscard]] std::optional<QString> cachedStatus(const QString& directory, const QString& path) const;
    void request(const QString& directory);
    // Drops the completed scan for a directory (next request rescans).
    void invalidate(const QString& directory);

    // Internal callback from the worker; runs on the GUI thread.
    void onStatusReady(const QString& directory, const QString& rootPath,
                       const QHash<QString, QString>& byRelPath);

signals:
    void statusReady(const QString& directory);

private:
    struct Scan
    {
        QString rootPath; // empty when directory is not in a repository
        QHash<QString, QString> byRelPath;
    };

    QThreadPool m_pool; // max 1 thread: git invocations are serialized
    QHash<QString, Scan> m_scans;
    QSet<QString> m_inFlight;
};

} // namespace fc
