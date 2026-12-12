#include "fcwin/FileLocks.h"

#include "fccore/PathUtils.h"

#include <QStringList>

#include <array>
#include <vector>

#include <windows.h>
#include <RestartManager.h>

#pragma comment(lib, "rstrtmgr.lib")

namespace fc::win {
namespace {

// Same FormatMessage pattern as FileSecurityInfo.cpp.
QString formatWin32Error(DWORD code)
{
    std::array<wchar_t, 512> buffer{};
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                        nullptr,
                                        code,
                                        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                        buffer.data(),
                                        static_cast<DWORD>(buffer.size()),
                                        nullptr);
    if (length > 0)
    {
        return QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(length)).trimmed();
    }
    return QStringLiteral("error 0x%1").arg(code, 8, 16, QLatin1Char('0'));
}

struct RmSessionGuard
{
    DWORD handle = 0;
    bool active = false;
    ~RmSessionGuard()
    {
        if (active)
        {
            RmEndSession(handle);
        }
    }
    RmSessionGuard() = default;
    RmSessionGuard(const RmSessionGuard&) = delete;
    RmSessionGuard& operator=(const RmSessionGuard&) = delete;
};

// RM_PROCESS_INFO.ApplicationType enum (Rm-prefixed in RestartManager.h).
QString appTypeName(RM_APP_TYPE type)
{
    switch (type)
    {
    case RmUnknownApp:
        return QStringLiteral("Unknown");
    case RmMainWindow:
        return QStringLiteral("MainWindow");
    case RmOtherWindow:
        return QStringLiteral("OtherWindow");
    case RmService:
        return QStringLiteral("Service");
    case RmExplorer:
        return QStringLiteral("Explorer");
    case RmConsole:
        return QStringLiteral("Console");
    case RmCritical:
        return QStringLiteral("Critical");
    default:
        return QStringLiteral("Unknown");
    }
}

// RM_PROCESS_INFO.AppStatus RM_APP_STATUS bitmask, decoded like
// FileSecurityInfo.cpp's decodeRights().
QString statusText(ULONG status)
{
    struct NamedBit
    {
        ULONG bit;
        const char* name;
    };
    constexpr NamedBit namedBits[] = {
        {RmStatusRunning, "Running"},
        {RmStatusStopped, "Stopped"},
        {RmStatusStoppedOther, "StoppedOther"},
        {RmStatusRestarted, "Restarted"},
        {RmStatusErrorOnStop, "ErrorOnStop"},
        {RmStatusErrorOnRestart, "ErrorOnRestart"},
        {RmStatusShutdownMasked, "ShutdownMasked"},
        {RmStatusRestartMasked, "RestartMasked"},
    };

    ULONG knownMask = 0;
    QStringList names;
    for (const NamedBit& entry : namedBits)
    {
        knownMask |= entry.bit;
        if ((status & entry.bit) != 0)
        {
            names.append(QString::fromLatin1(entry.name));
        }
    }
    const ULONG unknownMask = status & static_cast<ULONG>(~knownMask);
    if (unknownMask != 0)
    {
        names.append(QStringLiteral("0x%1").arg(unknownMask, 8, 16, QLatin1Char('0')));
    }
    if (names.isEmpty())
    {
        return QStringLiteral("Unknown");
    }
    return names.join(QStringLiteral(", "));
}

} // namespace

std::expected<QList<LockingProcess>, QString> processesLockingFile(const QString& path)
{
    if (path.isEmpty())
    {
        return std::unexpected(QStringLiteral("path is empty"));
    }
    const QString win32Path = toWin32Path(path);
    const LPCWSTR widePath = reinterpret_cast<LPCWSTR>(win32Path.utf16());

    RmSessionGuard session;
    std::array<WCHAR, CCH_RM_SESSION_KEY + 1> sessionKey{};
    DWORD result = RmStartSession(&session.handle, 0, sessionKey.data());
    if (result != ERROR_SUCCESS)
    {
        return std::unexpected(path + QStringLiteral(": ") + formatWin32Error(result));
    }
    session.active = true; // guard ends the session (RmEndSession) on every exit path

    LPCWSTR resources[] = {widePath}; // RmRegisterResources takes LPCWSTR[] (non-const elements)
    result = RmRegisterResources(session.handle, 1, resources, 0, nullptr, 0, nullptr);
    if (result != ERROR_SUCCESS)
    {
        return std::unexpected(path + QStringLiteral(": ") + formatWin32Error(result));
    }

    // Two-call sizing: query the needed count with a null array, then grow
    // the buffer and retry while RmGetList reports ERROR_MORE_DATA (the
    // locking set can change between calls).
    UINT needed = 0;
    UINT count = 0;
    DWORD rebootReasons = 0;
    result = RmGetList(session.handle, &needed, &count, nullptr, &rebootReasons);
    if (result == ERROR_SUCCESS && needed == 0)
    {
        return QList<LockingProcess>{};
    }
    if (result != ERROR_SUCCESS && result != ERROR_MORE_DATA)
    {
        return std::unexpected(path + QStringLiteral(": ") + formatWin32Error(result));
    }
    if (needed == 0)
    {
        return QList<LockingProcess>{};
    }

    QList<LockingProcess> processes;
    constexpr int maxAttempts = 8;
    for (int attempt = 0; attempt < maxAttempts; ++attempt)
    {
        std::vector<RM_PROCESS_INFO> buffer(needed);
        count = needed;
        result = RmGetList(session.handle, &needed, &count, buffer.data(), &rebootReasons);
        if (result == ERROR_SUCCESS)
        {
            processes.reserve(static_cast<qsizetype>(count));
            for (UINT index = 0; index < count; ++index)
            {
                const RM_PROCESS_INFO& info = buffer[index];
                LockingProcess process;
                process.pid = static_cast<quint32>(info.Process.dwProcessId);
                process.name = QString::fromWCharArray(info.strAppName);
                if (process.name.isEmpty())
                {
                    process.name = QString::fromWCharArray(info.strServiceShortName);
                }
                process.appType = appTypeName(info.ApplicationType);
                process.status = statusText(info.AppStatus);
                processes.append(std::move(process));
            }
            return processes;
        }
        if (result != ERROR_MORE_DATA)
        {
            return std::unexpected(path + QStringLiteral(": ") + formatWin32Error(result));
        }
        if (needed == 0)
        {
            return QList<LockingProcess>{}; // lockers went away between calls
        }
        // ERROR_MORE_DATA: `needed` was updated; loop and retry bigger.
    }
    return std::unexpected(path + QStringLiteral(": ") + formatWin32Error(ERROR_MORE_DATA));
}

} // namespace fc::win
