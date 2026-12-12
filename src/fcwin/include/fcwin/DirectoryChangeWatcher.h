#pragma once

#include <QObject>
#include <QString>

#include <memory>

namespace fc::win {

// Watches one directory tree recursively with ReadDirectoryChangesW on a
// worker thread and emits changesDetected() (coalesced bursts) while the
// tree changes. Signals are delivered on this object's thread (connect
// from the GUI thread as usual). One root per instance: startWatching()
// a new path replaces the previous watch. stopWatching() (and destruction)
// joins the worker promptly via a stop event; no signals fire afterwards.
class DirectoryChangeWatcher final : public QObject
{
    Q_OBJECT

public:
    explicit DirectoryChangeWatcher(QObject* parent = nullptr);
    ~DirectoryChangeWatcher() override;

    DirectoryChangeWatcher(const DirectoryChangeWatcher&) = delete;
    DirectoryChangeWatcher& operator=(const DirectoryChangeWatcher&) = delete;

    // Starts watching `path` recursively. False when the path is not an
    // existing directory or the watch cannot be established.
    bool startWatching(const QString& path);
    void stopWatching();

    [[nodiscard]] bool isWatching() const;
    [[nodiscard]] QString watchedPath() const;

signals:
    void changesDetected(const QString& watchedPath);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace fc::win
