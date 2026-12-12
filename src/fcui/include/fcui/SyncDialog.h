#pragma once

#include <QDialog>
#include <QString>

#include <memory>

namespace fc {

// Folder synchronization dialog. Both trees are snapshotted recursively on a
// worker thread and every relative file path is classified as identical
// (same size and modification time), different, only-left or only-right.
// Copy and mirror operations then run on a worker thread as well; the UI
// thread only renders results and polls progress. Named root profiles are
// persisted as JSON in Settings under "sync/profiles".
class SyncDialog final : public QDialog
{
    Q_OBJECT

public:
    SyncDialog(const QString& leftDirectory, const QString& rightDirectory, QWidget* parent = nullptr);
    ~SyncDialog() override;

    SyncDialog(const SyncDialog&) = delete;
    SyncDialog& operator=(const SyncDialog&) = delete;
    SyncDialog(SyncDialog&&) = delete;
    SyncDialog& operator=(SyncDialog&&) = delete;

signals:
    // Emitted after files were copied or deleted so panels can refresh.
    void changed();

private:
    void done(int result) override;

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace fc
