// WIN32_LEAN_AND_MEAN / NOMINMAX must be set before windows.h (included
// below, Windows only) so its macros cannot clash with the Qt and STL headers.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "fcui/ExternalPreviewer.h"

#include "fccore/Settings.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>

#ifdef Q_OS_WIN
#include <windows.h>
#include <sddl.h> // ConvertSidToStringSidW

#include <cstddef>
#include <string>
#include <vector>

#if defined(_MSC_VER)
#pragma comment(lib, "advapi32.lib")
#endif
#endif

namespace fc {
namespace {

QString findPreviewer(const QString& executable, const QStringList& extraLocations)
{
    if (const QString onPath = QStandardPaths::findExecutable(executable); !onPath.isEmpty())
    {
        return onPath;
    }
    for (const QString& location : extraLocations)
    {
        if (!location.isEmpty() && QFileInfo::exists(location))
        {
            return QDir::toNativeSeparators(location);
        }
    }
    return {};
}

// Portable qlite installs live in a versioned folder such as
// D:\Tools\qlite-0.1.8-win-x64\qlite.exe. When several versions are present,
// the last folder name wins (callers sort names ascending, so this prefers
// the newest-looking version directory).
QString findQliteUnderTools()
{
    const QDir tools(QStringLiteral("D:/Tools"));
    if (!tools.exists())
    {
        return {};
    }
    QStringList dirs;
    for (const QString& name :
         tools.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
    {
        if (name.startsWith(QStringLiteral("qlite"), Qt::CaseInsensitive))
        {
            dirs.append(name);
        }
    }
    for (auto it = dirs.rbegin(); it != dirs.rend(); ++it)
    {
        const QString exe = tools.filePath(*it + QStringLiteral("/qlite.exe"));
        if (QFileInfo::exists(exe))
        {
            return QDir::toNativeSeparators(exe);
        }
    }
    return {};
}

bool isQliteExecutable(const QString& program)
{
    const QString fileName = QFileInfo(program).fileName();
    return fileName.compare(QStringLiteral("qlite.exe"), Qt::CaseInsensitive) == 0 ||
           fileName.compare(QStringLiteral("qlite"), Qt::CaseInsensitive) == 0;
}

#ifdef Q_OS_WIN

// Current user's SID as a string ("S-1-5-21-...-1000"), or empty on failure.
// The SID is part of the QuickLook pipe name, so it is resolved once and
// cached for the lifetime of the process.
QString currentUserSidString()
{
    static const QString sid = [] {
        HANDLE token = nullptr;
        if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token) == 0)
        {
            return QString{};
        }
        DWORD needed = 0;
        ::GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
        if (needed == 0)
        {
            ::CloseHandle(token);
            return QString{};
        }
        std::vector<std::byte> buffer(needed);
        QString result;
        if (::GetTokenInformation(token, TokenUser, buffer.data(), needed, &needed) != 0)
        {
            const auto* tokenUser = reinterpret_cast<const TOKEN_USER*>(buffer.data());
            LPWSTR sidString = nullptr;
            if (::ConvertSidToStringSidW(tokenUser->User.Sid, &sidString) != 0 && sidString != nullptr)
            {
                result = QString::fromWCharArray(sidString);
                ::LocalFree(sidString);
            }
        }
        ::CloseHandle(token);
        return result;
    }();
    return sid;
}

// Writes one QuickLook pipe message line to the listening instance (qlite's
// helper answering in QuickLook's place, or real QuickLook). Connects only
// when the full line is ready; never probes with a bare connect/disconnect.
// Returns false when no instance is listening (pipe missing) or the bounded
// wait for a free pipe instance expires.
bool sendPipeMessage(const QString& message, const QString& path)
{
    const QString sid = currentUserSidString();
    if (sid.isEmpty())
    {
        return false;
    }
    const std::wstring pipePath =
        (QStringLiteral("\\\\.\\pipe\\QuickLook.App.Pipe.") + sid).toStdWString();
    const QByteArray line =
        (message + QLatin1Char('|') + QDir::toNativeSeparators(path) + QStringLiteral("\r\n"))
            .toUtf8();

    HANDLE handle = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 10; ++attempt)
    {
        handle = ::CreateFileW(pipePath.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle != INVALID_HANDLE_VALUE)
        {
            break;
        }
        if (::GetLastError() != ERROR_PIPE_BUSY)
        {
            return false; // No listener (or another hard error): caller falls back to the exe.
        }
        ::WaitNamedPipeW(pipePath.c_str(), 50); // Bounded total wait of about 500 ms.
    }
    if (handle == INVALID_HANDLE_VALUE)
    {
        return false;
    }

    bool ok = true;
    const char* data = line.constData();
    DWORD remaining = static_cast<DWORD>(line.size());
    while (remaining > 0)
    {
        DWORD written = 0;
        if (::WriteFile(handle, data, remaining, &written, nullptr) == 0 || written == 0)
        {
            ok = false;
            break;
        }
        data += written;
        remaining -= written;
    }
    ::CloseHandle(handle);
    return ok;
}

#else

bool sendPipeMessage(const QString&, const QString&)
{
    return false;
}

#endif // Q_OS_WIN

} // namespace

bool ExternalPreviewer::preview(const QString& path)
{
    if (path.isEmpty())
    {
        return false;
    }
    QString command =
        Settings::instance().value(QLatin1String(settingsKey::previewCommand)).toString().trimmed();
    if (command.isEmpty())
    {
        return false;
    }

    QStringList parts = QProcess::splitCommand(command);
    if (parts.isEmpty())
    {
        return false;
    }
    const QString program = parts.takeFirst();
    QStringList args = parts;

    if (isQliteExecutable(program))
    {
        // Ask the running qlite helper first; when it is not listening (helper
        // not started, or its quicklook_apps switch is off) launching the exe
        // still works, and --toggle gives open/switch/close-on-same-file
        // Space behaviour instead of plain open/switch.
        if (previewViaRunningInstance(path))
        {
            return true;
        }
        if (!args.contains(QStringLiteral("--toggle")))
        {
            args.prepend(QStringLiteral("--toggle"));
        }
    }
    args.append(path); // always one argument, so spaces in paths are safe
    return QProcess::startDetached(program, args, QFileInfo(path).absolutePath());
}

bool ExternalPreviewer::previewViaRunningInstance(const QString& path)
{
    if (path.isEmpty())
    {
        return false;
    }
    return sendPipeMessage(QStringLiteral("QuickLook.App.PipeMessages.Toggle"), path);
}

bool ExternalPreviewer::switchViaRunningInstance(const QString& path)
{
    if (path.isEmpty())
    {
        return false;
    }
    return sendPipeMessage(QStringLiteral("QuickLook.App.PipeMessages.Switch"), path);
}

bool ExternalPreviewer::closeViaRunningInstance()
{
    return sendPipeMessage(QStringLiteral("QuickLook.App.PipeMessages.Close"), QString{});
}

QString ExternalPreviewer::detectCommand()
{
    const QString localAppData = qEnvironmentVariable("LOCALAPPDATA");
    const QString programFiles = qEnvironmentVariable("ProgramFiles");

    struct Candidate
    {
        const char* executable;
        QStringList locations;
    };
    // qlite first: it is the previewer this integration targets, and
    // findPreviewer() already prefers PATH over the listed locations.
    const QList<Candidate> candidates = {
        {.executable = "qlite.exe",
         .locations = {findQliteUnderTools(),
                       localAppData + QStringLiteral("/Programs/qlite/qlite.exe"),
                       programFiles + QStringLiteral("/qlite/qlite.exe")}},
        {.executable = "QuickLook.exe",
         .locations = {localAppData + QStringLiteral("/Programs/QuickLook/QuickLook.exe"),
                       programFiles + QStringLiteral("/QuickLook/QuickLook.exe"),
                       localAppData + QStringLiteral("/Microsoft/WindowsApps/QuickLook.exe")}},
        {.executable = "Seer.exe", .locations = {programFiles + QStringLiteral("/Seer/Seer.exe")}},
        {.executable = "peek.exe", .locations = {programFiles + QStringLiteral("/Peek/peek.exe")}},
    };

    for (const Candidate& candidate : candidates)
    {
        const QString path = findPreviewer(QLatin1String(candidate.executable), candidate.locations);
        if (!path.isEmpty())
        {
            return path;
        }
    }
    return {};
}

} // namespace fc
