#pragma once

#include <QList>
#include <QString>

#include <expected>

namespace fc::win {

struct LockingProcess
{
    quint32 pid = 0;
    QString name;     // RM_PROCESS_INFO strAppName (service short name fallback)
    QString appType;  // RM_PROCESS_INFO ApplicationType, decoded ("Console", ...)
    QString status;   // RM_PROCESS_INFO AppStatus bitmask, decoded ("Running", ...)
};

// Lists the processes locking `path` through the Restart Manager API
// (RmStartSession/RmRegisterResources/RmGetList/RmEndSession, rstrtmgr.lib).
// Returns an empty list when nothing locks the file. Blocking; callers on
// the UI thread must run it on a worker pool.
[[nodiscard]] std::expected<QList<LockingProcess>, QString> processesLockingFile(const QString& path);

} // namespace fc::win
