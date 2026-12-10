#include "fcui/ExternalPreviewer.h"

#include "fccore/Settings.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>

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

} // namespace

bool ExternalPreviewer::preview(const QString& path)
{
    if (path.isEmpty())
    {
        return false;
    }
    const QString command =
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
    parts.append(path); // always one argument, so spaces in paths are safe
    return QProcess::startDetached(program, parts, QFileInfo(path).absolutePath());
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
    const QList<Candidate> candidates = {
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
