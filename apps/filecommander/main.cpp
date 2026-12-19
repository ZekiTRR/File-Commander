// WIN32_LEAN_AND_MEAN / NOMINMAX must be set before windows.h so its macros
// cannot clash with the Qt and STL headers included below.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "fcui/MainWindow.h"

#include "fccore/Settings.h"
#include "fcwin/CrashDump.h"
#include "fcwin/ExplorerIntegration.h"
#include "fcwin/JumpList.h"
#include "fcui/ExternalPreviewer.h"
#include "fcui/PlaceholderExpander.h"
#include "fcui/TcSettingsImport.h"
#include "fcui/TcUsercmdImport.h"
#include "fcui/ThemeManager.h"
#include "fcui/ToolbarDefinitions.h"
#include "fcui/WcxArchiveBridge.h"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLocale>
#include <QTextStream>
#include <QThread>
#include <QTranslator>

namespace {

// Named-pipe name for the single-instance service, derived from a
// deterministic hash of the executable's own directory: copies of the
// portable build living in different folders get different pipes and never
// forward launches (or paths) to each other, while relaunching the same
// copy finds its own running instance. The pipe lives in the kernel
// namespace, not on disk next to the exe. QCryptographicHash (not qHash,
// whose string seed varies per process) keeps the name stable across
// processes; the directory spelling is normalized (cleaned separators,
// case-folded on Windows) so equivalent spellings agree.
QString singleInstanceServerName()
{
    QString directoryPath = QCoreApplication::applicationDirPath();
    // Resolve junctions/symlinks and 8.3 spellings so two launches of the
    // same portable folder always hash to the same pipe name.
    const QString canonical = QFileInfo(directoryPath).canonicalFilePath();
    if (!canonical.isEmpty())
    {
        directoryPath = canonical;
    }
    directoryPath = QDir::cleanPath(directoryPath);
#ifdef Q_OS_WIN
    directoryPath = directoryPath.toLower();
#endif
    const QByteArray hash =
        QCryptographicHash::hash(directoryPath.toUtf8(), QCryptographicHash::Md5).toHex().left(16);
    return QStringLiteral("FileCommanderSingleInstance-") + QString::fromLatin1(hash);
}

void openPaths(fc::MainWindow& window, const QStringList& paths, const QString& selectPath = {})
{
    if (!paths.isEmpty())
    {
        if (!selectPath.isEmpty())
        {
            window.openPathSelecting(paths.at(0), selectPath);
        }
        else
        {
            window.openPath(paths.at(0), false, true);
        }
    }
    else if (!selectPath.isEmpty())
    {
        // A select target without an explicit folder: resolve a local item
        // (file or directory) to its parent folder and select it there.
        if (selectPath.contains(QStringLiteral("://")))
        {
            window.openPath(selectPath, false, true);
        }
        else
        {
            const QFileInfo info(selectPath);
            window.openPathSelecting(info.absolutePath(), info.absoluteFilePath());
        }
    }
    if (paths.size() > 1)
    {
        window.openPath(paths.at(1), true, true);
    }
}

// Strips surrounding quotes/whitespace from a path argument. The trailing
// stray quote case comes from CommandLineToArgvW when a path ends with a
// backslash escaping the closing quote (see cleanedLaunchPaths()).
QString cleanPathArgument(QString value)
{
    value = value.trimmed();
    if (value.size() >= 2 && value.startsWith(u'"') && value.endsWith(u'"'))
    {
        value = value.mid(1, value.size() - 2);
    }
    if (value.endsWith(u'"'))
    {
        value.chop(1);
    }
    return value.trimmed();
}

// Cleans positional arguments coming from the Windows shell. A command such
// as `"<exe>" --from-shell "C:\"` is parsed by CommandLineToArgvW with the
// trailing backslash escaping the closing quote, yielding `C:"`; the stray
// quote is chopped here. Unexpanded "%1" placeholders are dropped as well.
// Explorer switches that slipped through are never counted against the two
// panel slots.
QStringList cleanedLaunchPaths(const QStringList& rawPaths)
{
    QStringList cleaned;
    for (QString path : rawPaths)
    {
        if (path.endsWith(QLatin1Char('"')))
        {
            path.chop(1);
        }
        path = path.trimmed();
        if (path.isEmpty() || path == QStringLiteral("%1"))
        {
            continue;
        }
        const QString lower = path.toLower();
        if (lower == QStringLiteral("/e") || lower == QStringLiteral("/n")
            || lower == QStringLiteral("/select") || lower.startsWith(QStringLiteral("/select,"))
            || lower.startsWith(QStringLiteral("/select:")) || lower == QStringLiteral("/root")
            || lower.startsWith(QStringLiteral("/root,")) || lower.startsWith(QStringLiteral("/root:")))
        {
            continue;
        }
        cleaned.append(path);
        if (cleaned.size() >= 2)
        {
            break;
        }
    }
    return cleaned;
}

// Result of pre-parsing the raw command line for Windows Explorer switches
// (explorer /select,"C:\dir\file.ext" arrives as one "/select,C:\dir\file.ext"
// argument after CommandLineToArgvW; "/select" "<path>" is two arguments).
struct ParsedLaunchArguments
{
    QStringList parserArguments; // argv[0] + arguments safe for QCommandLineParser
    QString selectPath;          // target from /select, /select <path>
    QStringList extraPaths;      // folders from /root,<dir>
};

ParsedLaunchArguments parseLaunchArguments(const QStringList& rawArguments)
{
    ParsedLaunchArguments result;
    if (rawArguments.isEmpty())
    {
        return result;
    }
    result.parserArguments.append(rawArguments.first());
    for (qsizetype i = 1; i < rawArguments.size(); ++i)
    {
        const QString original = rawArguments.at(i);
        QString trimmed = original.trimmed();
        // Explorer also accepts combined switches such as "/e,/select,...":
        // peel the leading no-op switch prefixes before classifying.
        while (true)
        {
            const QString lower = trimmed.toLower();
            if (lower.startsWith(QStringLiteral("/e,")))
            {
                trimmed = trimmed.mid(3);
            }
            else if (lower.startsWith(QStringLiteral("/n,")))
            {
                trimmed = trimmed.mid(3);
            }
            else
            {
                break;
            }
        }
        const QString lower = trimmed.toLower();
        bool handled = false;
        const auto valueAfter = [&](qsizetype prefixLength) {
            QString value = cleanPathArgument(trimmed.mid(prefixLength));
            if (value.isEmpty() && i + 1 < rawArguments.size())
            {
                value = cleanPathArgument(rawArguments.at(++i));
            }
            return value;
        };
        if (lower == QStringLiteral("/e") || lower == QStringLiteral("/n")
            || lower == QStringLiteral("/separate"))
        {
            handled = true;
        }
        else if (lower.startsWith(QStringLiteral("/select,")) || lower.startsWith(QStringLiteral("/select:")))
        {
            const QString value = valueAfter(8); // "/select,"
            if (!value.isEmpty())
            {
                result.selectPath = value;
            }
            handled = true;
        }
        else if (lower == QStringLiteral("/select"))
        {
            const QString value = valueAfter(7);
            if (!value.isEmpty())
            {
                result.selectPath = value;
            }
            handled = true;
        }
        else if (lower.startsWith(QStringLiteral("/root,")) || lower.startsWith(QStringLiteral("/root:")))
        {
            const QString value = valueAfter(6); // "/root,"
            if (!value.isEmpty())
            {
                result.extraPaths.append(value);
            }
            handled = true;
        }
        else if (lower == QStringLiteral("/root"))
        {
            const QString value = valueAfter(5);
            if (!value.isEmpty())
            {
                result.extraPaths.append(value);
            }
            handled = true;
        }
        if (handled)
        {
            continue;
        }
        // Keep any other argument for QCommandLineParser (options and
        // positional paths). A peeled combined switch leaves its payload.
        result.parserArguments.append(trimmed.isEmpty() ? original : trimmed);
    }
    return result;
}

// Resolves a launch path into the folder to open and an optional row to
// select there. With selectSemantics (an explicit /select or --select target)
// any local item — file or directory — selects inside its parent folder
// (Explorer semantics: /select,<dir> opens the parent and selects <dir>).
// Without it, only an existing file becomes parent + select; folders keep
// pointing at themselves.
struct LaunchLocation
{
    QString folder;
    QString selectPath;
};

LaunchLocation resolveLaunchTarget(const QString& rawPath, bool selectSemantics)
{
    LaunchLocation location;
    const QString path = cleanPathArgument(rawPath);
    if (path.isEmpty())
    {
        return location;
    }
    // An unexpanded shell placeholder ("%1" when Explorer invoked the CLSID
    // key without a folder) must not be navigated to as a relative path.
    if (path == QStringLiteral("%1"))
    {
        return location;
    }
    // Scheme paths (archive://, VFS, virtual folders) are folders for the
    // panel; there is no local parent folder to select in.
    if (path.contains(QStringLiteral("://")))
    {
        location.folder = path;
        return location;
    }
    const QFileInfo info(path);
    if (selectSemantics || (info.exists() && info.isFile()))
    {
        location.folder = info.absolutePath();
        location.selectPath = info.absoluteFilePath();
        // A root directory has itself as parent: there is no row to select.
        if (QDir::cleanPath(location.folder)
                .compare(QDir::cleanPath(location.selectPath), Qt::CaseInsensitive)
            == 0)
        {
            location.selectPath.clear();
        }
        return location;
    }
    location.folder = path;
    return location;
}

} // namespace

int main(int argc, char* argv[])
{
    // Must run before QApplication: Qt's platform integration creates
    // windows/window classes during QApplication construction, and the
    // explicit AUMID has to be in place before any window exists so the
    // shell associates our windows (and the jump list) with this identity.
    // Plain WinAPI call, safe before any Qt object exists.
    fc::win::setExplicitAppUserModelId();
    QApplication app(argc, argv);
    // Dialogs and secondary windows must never quit the application when
    // they close; only the primary window closing quits (connected below).
    app.setQuitOnLastWindowClosed(false);
    app.setWindowIcon(QIcon(QStringLiteral(":/resources/file_commander.png")));
    QCoreApplication::setOrganizationName(QStringLiteral("FileCommander"));
    QCoreApplication::setApplicationName(QStringLiteral("FileCommander"));
    QCoreApplication::setApplicationVersion(QStringLiteral("1.0.0"));

    // Optional UI translation from <exe>/translations: tries
    // filecommander_<locale>.qm (e.g. ru_RU), then the language-only
    // filecommander_<language>.qm (ru), then a generic filecommander.qm.
    // A missing catalog is silently ignored and the source strings show,
    // exactly as before this hook existed. `translator` lives in main()'s
    // scope for the whole run, which installTranslator() requires.
    QTranslator translator;
    {
        const QLocale systemLocale = QLocale::system();
        const QString translationsDir =
            QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("translations"));
        const QStringList candidates{
            QStringLiteral("filecommander_%1.qm").arg(systemLocale.name()),
            QStringLiteral("filecommander_%1.qm").arg(systemLocale.name().section(u'_', 0, 0)),
            QStringLiteral("filecommander.qm"),
        };
        bool translationLoaded = false;
        for (const QString& candidate : candidates)
        {
            if (candidate == QStringLiteral("filecommander_.qm"))
            {
                continue; // empty locale name: nothing meaningful to load
            }
            if (translator.load(QDir(translationsDir).filePath(candidate)))
            {
                translationLoaded = true;
                break;
            }
        }
        if (translationLoaded)
        {
            app.installTranslator(&translator);
        }
    }

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("FileCommander - dual-pane file manager"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption newWindowOption(
        {QStringLiteral("w"), QStringLiteral("new-window")},
        QStringLiteral("Open the paths in a new window (when forwarding to a running instance)"));
    parser.addOption(newWindowOption);
    const QCommandLineOption fromShellOption(
        QStringLiteral("from-shell"),
        QStringLiteral("Launched by the Windows Explorer integration"));
    parser.addOption(fromShellOption);
    const QCommandLineOption importTcOption(
        QStringLiteral("import-tc"),
        QStringLiteral("Print the Total Commander settings of a Wincmd.ini that can be imported, then exit"),
        QStringLiteral("wincmd.ini"));
    parser.addOption(importTcOption);
    const QCommandLineOption importUsercmdOption(
        QStringLiteral("import-usercmd"),
        QStringLiteral("Print what a Total Commander Usercmd.ini would import into the toolbars, then exit"),
        QStringLiteral("usercmd.ini"));
    parser.addOption(importUsercmdOption);
    const QCommandLineOption importTcApplyOption(
        QStringLiteral("apply"),
        QStringLiteral("With --import-tc/--import-usercmd: write the imported settings (the active profile is "
                       "backed up first)"));
    parser.addOption(importTcApplyOption);
    const QCommandLineOption selectOption(
        QStringLiteral("select"),
        QStringLiteral("Open the folder containing <path> and select it (Explorer's /select,<path> is also "
                       "accepted)"),
        QStringLiteral("path"));
    parser.addOption(selectOption);
    parser.addPositionalArgument(QStringLiteral("path"),
                                 QStringLiteral("Folder to open in the active panel"),
                                 QStringLiteral("[path1] [path2]"));

    // Explorer launches pass switches such as "/select,C:\dir\file.ext" that
    // QCommandLineParser would reject as unknown options. Extract them from
    // the raw argument list first and hand only the remaining arguments to
    // the parser (--help/--version/parse errors still exit from process()).
    const ParsedLaunchArguments launchArguments = parseLaunchArguments(QCoreApplication::arguments());
    parser.process(launchArguments.parserArguments);
    QStringList paths = cleanedLaunchPaths(parser.positionalArguments());
    for (const QString& extraPath : launchArguments.extraPaths)
    {
        if (paths.size() >= 2)
        {
            break;
        }
        const QString cleaned = cleanPathArgument(extraPath);
        if (!cleaned.isEmpty() && cleaned != QStringLiteral("%1"))
        {
            paths.append(cleaned);
        }
    }
    QString selectArgument = launchArguments.selectPath;
    if (selectArgument.isEmpty())
    {
        selectArgument = cleanPathArgument(parser.value(selectOption));
    }
    const bool wantNewWindow = parser.isSet(newWindowOption);
    const bool fromShell = parser.isSet(fromShellOption);

    fc::Settings::instance().initialize();
    fc::installWcxArchiveBridge();
    fc::placeholders::initializeTemporaryFileCleanup();

    // Headless Total Commander settings import (no window is created):
    //   filecommander.exe --import-tc E:\TCPU\Wincmd.ini [--apply]
    // Without --apply it only prints the mappable settings.
    if (parser.isSet(importTcOption))
    {
        QTextStream out(stdout);
        const fc::TcImportScanResult result = fc::TcSettingsImport::scan(parser.value(importTcOption));
        out << "Mappable settings: " << result.changes.size() << "\n";
        for (const fc::TcSettingChange& change : result.changes)
        {
            out << change.tcSource << " -> " << change.fcKey << " = " << change.newValue.toString()
                << " (current: " << change.currentValue.toString() << ")\n";
        }
        out << "Without File Commander equivalent: " << result.unmapped.size() << "\n";
        for (const QString& warning : result.warnings)
        {
            out << "warning: " << warning << "\n";
        }
        if (parser.isSet(importTcApplyOption) && !result.changes.isEmpty())
        {
            const QString backup = fc::TcSettingsImport::backupActiveProfile();
            out << "Backup: " << backup << "\n";
            if (backup.isEmpty())
            {
                out << "Nothing applied: the backup failed.\n";
                return 1;
            }
            out << "Applied: " << fc::TcSettingsImport::apply(result.changes) << "\n";
        }
        return 0;
    }

    // Headless Total Commander user-command import:
    //   filecommander.exe --import-usercmd E:\TCPU\Usercmd.ini [--apply]
    // Commands become toolbar buttons, chunked into compact bars placed at
    // the bottom edge so the main toolbar stays usable.
    if (parser.isSet(importUsercmdOption))
    {
        QTextStream out(stdout);
        const fc::TcUsercmdImportResult result =
            fc::importTcUsercmdFile(parser.value(importUsercmdOption));
        out << "Imported commands: " << result.importedCommands
            << ", actions: " << result.importedActions << ", skipped: " << result.skipped << "\n";
        for (const QString& warning : result.warnings)
        {
            out << "warning: " << warning << "\n";
        }
        if (!parser.isSet(importTcApplyOption))
        {
            return result.toolbars.isEmpty() ? 1 : 0;
        }
        if (result.toolbars.isEmpty())
        {
            out << "Nothing to apply.\n";
            return 1;
        }
        const QString backup = fc::TcSettingsImport::backupActiveProfile();
        out << "Backup: " << backup << "\n";
        QList<fc::ToolbarDef> toolbars = fc::ToolbarDefinitions::load();
        const QString jsonPath = fc::ToolbarDefinitions::filePath();
        const QString legacyPath = fc::ToolbarDefinitions::legacyFilePath();
        const bool hasToolbarConfiguration = QFileInfo::exists(jsonPath)
            || QFileInfo::exists(jsonPath + QStringLiteral(".bak"))
            || QFileInfo::exists(legacyPath)
            || QFileInfo::exists(legacyPath + QStringLiteral(".bak"));
        if (toolbars.isEmpty() && hasToolbarConfiguration)
        {
            QString loadError;
            if (QFileInfo::exists(jsonPath) || QFileInfo::exists(jsonPath + QStringLiteral(".bak")))
            {
                (void)fc::ToolbarDefinitions::loadFromFile(jsonPath, &loadError);
            }
            else
            {
                (void)fc::ToolbarDefinitions::loadFromFile(legacyPath, &loadError);
            }
            if (!loadError.isEmpty())
            {
                out << "Could not load toolbar definitions: " << loadError << "\n";
                return 1;
            }
        }
        else if (!hasToolbarConfiguration)
        {
            toolbars = fc::ToolbarDefinitions::defaultMainToolbar();
        }
        int chunkIndex = 1;
        for (const fc::ToolbarDef& imported : result.toolbars)
        {
            for (int start = 0; start < imported.buttons.size(); start += 30)
            {
                fc::ToolbarDef chunk = imported;
                chunk.buttons = imported.buttons.mid(start, 30);
                chunk.name = QStringLiteral("%1 %2").arg(imported.name).arg(chunkIndex++);
                chunk.position = QStringLiteral("bottom");
                chunk.breakBefore = true;
                toolbars.append(chunk);
            }
        }
        if (!fc::ToolbarDefinitions::save(toolbars))
        {
            out << "Could not save the toolbars.\n";
            return 1;
        }
        out << "Saved " << toolbars.size() << " toolbar(s) to " << fc::ToolbarDefinitions::filePath() << "\n";
        return 0;
    }

    // Shell-namespace arguments ("::...", "shell:...") are virtual locations,
    // not file-system paths: hand them to the system Explorer instead of
    // opening them in a panel. If nothing else was requested, do not start
    // the GUI at all.
    QStringList regularPaths;
    bool hadShellNamespacePath = false;
    for (const QString& path : paths)
    {
        if (fc::win::ExplorerIntegration::isShellNamespacePath(path))
        {
            hadShellNamespacePath = true;
            if (!fc::win::ExplorerIntegration::openInSystemExplorer(path))
            {
                qWarning() << "FileCommander: failed to open shell namespace path in explorer:" << path;
            }
        }
        else
        {
            regularPaths.append(path);
        }
    }
    paths = regularPaths;
    if (!selectArgument.isEmpty() && fc::win::ExplorerIntegration::isShellNamespacePath(selectArgument))
    {
        hadShellNamespacePath = true;
        if (!fc::win::ExplorerIntegration::openInSystemExplorer(selectArgument))
        {
            qWarning() << "FileCommander: failed to open shell namespace path in explorer:"
                       << selectArgument;
        }
        selectArgument.clear();
    }
    if (hadShellNamespacePath && paths.isEmpty() && selectArgument.isEmpty())
    {
        return 0;
    }

    // Resolve the launch target(s): up to two folder paths for the two panels
    // plus an optional row to select in the first panel. A positional file
    // (or an explicit /select/--select target) becomes its folder + select
    // item and never consumes a second panel slot.
    QString launchSelectFolder;
    QString launchSelectPath;
    QStringList directoryPaths;
    if (!selectArgument.isEmpty())
    {
        const LaunchLocation selected = resolveLaunchTarget(selectArgument, true);
        launchSelectFolder = selected.folder;
        launchSelectPath = selected.selectPath;
        if (launchSelectPath.isEmpty() && !launchSelectFolder.isEmpty())
        {
            // A scheme target (archive://, VFS) or a filesystem root has no
            // parent row to select: just open it as the first folder.
            directoryPaths.append(launchSelectFolder);
        }
    }
    for (const QString& path : paths)
    {
        const LaunchLocation location = resolveLaunchTarget(path, false);
        if (location.folder.isEmpty())
        {
            continue;
        }
        if (!location.selectPath.isEmpty() && launchSelectPath.isEmpty())
        {
            launchSelectFolder = location.folder;
            launchSelectPath = location.selectPath;
            continue;
        }
        directoryPaths.append(location.folder);
    }
    QStringList launchPaths;
    if (!launchSelectPath.isEmpty())
    {
        launchPaths.append(launchSelectFolder);
        if (!directoryPaths.isEmpty())
        {
            const auto sameFolder = [](const QString& left, const QString& right) {
                return QDir::cleanPath(QDir::fromNativeSeparators(left))
                           .compare(QDir::cleanPath(QDir::fromNativeSeparators(right)),
                                    Qt::CaseInsensitive)
                       == 0;
            };
            if (!sameFolder(launchSelectFolder, directoryPaths.at(0)))
            {
                launchPaths.append(directoryPaths.at(0));
            }
        }
    }
    else
    {
        for (const QString& directory : directoryPaths)
        {
            if (launchPaths.size() >= 2)
            {
                break;
            }
            launchPaths.append(directory);
        }
    }

    const bool singleInstanceEnabled =
        fc::Settings::instance().value(QStringLiteral("behavior/singleInstance"), false).toBool();
    const QString openMode =
        fc::Settings::instance().value(QStringLiteral("integration/explorerOpenMode"),
                                       QStringLiteral("tab")).toString();
    const bool openInWindow = openMode == QStringLiteral("window");

    // Payload protocol (UTF-8 lines): the first line is the command
    // ("new-window", "new-tab" or empty for legacy manual forwarding),
    // followed by one folder path per line, then an optional
    // "select:<absolutePath>" line naming the item to select in the first
    // folder. Older payloads without the select line are still accepted.
    QString command;
    if (fromShell)
    {
        command = openInWindow ? QStringLiteral("new-window") : QStringLiteral("new-tab");
    }
    else if (wantNewWindow)
    {
        command = QStringLiteral("new-window");
    }
    QString payload = command + u'\n';
    for (const QString& path : launchPaths)
    {
        payload += path + u'\n';
    }
    if (!launchSelectPath.isEmpty())
    {
        payload += QStringLiteral("select:") + launchSelectPath + u'\n';
    }

    // Probe for a running instance before any heavy initialization (crash
    // dump handler, previewer detection, theme loading): a forwarding client
    // exits as fast as possible. The primary instance always hosts the pipe,
    // even when behavior/singleInstance is off, so shell integration launches
    // can reach an already running window.
    bool hostServer = false;
    {
        const QString serverName = singleInstanceServerName();
        const bool mayForward = fromShell || singleInstanceEnabled;
        // A launch racing the primary instance's startup finds no pipe yet
        // (the host listens only after settings/themes are ready). Retry for
        // a few seconds before deciding we are the host; without this the
        // second launch silently became another instance and opened a
        // duplicate window. Independent manual launches (singleInstance off
        // and no --from-shell) probe once and keep starting immediately.
        const int maxAttempts = mayForward ? 6 : 1;
        constexpr int connectTimeoutMs = 500;
        QLocalSocket probe;
        bool connected = false;
        for (int attempt = 0; attempt < maxAttempts; ++attempt)
        {
            if (attempt > 0)
            {
                QThread::msleep(450);
            }
            probe.connectToServer(serverName);
            if (probe.waitForConnected(connectTimeoutMs))
            {
                connected = true;
                break;
            }
            probe.abort();
        }
        if (connected)
        {
            if (mayForward)
            {
#ifdef Q_OS_WIN
                // The shell launched us with foreground rights: hand them to
                // the running instance so its window can be activated.
                AllowSetForegroundWindow(ASFW_ANY);
#endif
                const QByteArray bytes = payload.toUtf8();
                const qint64 written = probe.write(bytes);
                bool forwarded = written == bytes.size();
                if (forwarded)
                {
                    probe.waitForBytesWritten(1000);
                    forwarded = probe.bytesToWrite() == 0;
                }
                if (forwarded)
                {
                    probe.flush();
                    probe.disconnectFromServer();
                    return 0;
                }
            }
            // An independent manual launch (singleInstance=false) or a failed
            // write: drop the probe without taking the pipe from the running
            // instance and continue as a separate primary.
            probe.abort();
            hostServer = false;
        }
        else
        {
            hostServer = true;
        }
    }

    fc::win::installCrashDumpHandler(
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("dumps")));
    if (fc::Settings::instance().value(QLatin1String(fc::settingsKey::previewCommand)).toString().isEmpty())
    {
        const QString detected = fc::ExternalPreviewer::detectCommand();
        if (!detected.isEmpty())
        {
            fc::Settings::instance().setValue(QLatin1String(fc::settingsKey::previewCommand), detected);
        }
    }
    fc::ThemeManager::initialize();
    fc::ThemeManager::applyFromSettings();

    fc::MainWindow window;
    QObject::connect(&window, &fc::MainWindow::primaryWindowClosed, &app, &QCoreApplication::quit);
    window.show();

    if (hostServer)
    {
        const QString serverName = singleInstanceServerName();
        QLocalServer::removeServer(serverName);
        QLocalServer* singleInstanceServer = new QLocalServer(&app);
        auto handlePendingConnections = [singleInstanceServer, &window]() {
            while (singleInstanceServer->hasPendingConnections())
            {
                QLocalSocket* socket = singleInstanceServer->nextPendingConnection();
                if (socket == nullptr)
                {
                    break;
                }
                // The client writes the payload then disconnects; TCP-like
                // pipes have no message boundaries, so buffer readyRead
                // chunks and parse on disconnect instead of treating the
                // first chunk as complete.
                QObject::connect(socket, &QLocalSocket::readyRead, socket, [socket] {
                    QByteArray payload = socket->property("fcPayload").toByteArray();
                    payload += socket->readAll();
                    if (payload.size() <= 1024 * 1024) // refuse unbounded input
                    {
                        socket->setProperty("fcPayload", payload);
                    }
                    else
                    {
                        socket->setProperty("fcPayload", QByteArray{});
                    }
                });
                QObject::connect(socket, &QLocalSocket::disconnected, &window,
                                 [socket, &window] {
                                     QByteArray rawPayload =
                                         socket->property("fcPayload").toByteArray();
                                     // Pick up any bytes that arrived together
                                     // with the disconnect before readyRead ran.
                                     rawPayload += socket->readAll();
                                     socket->deleteLater();
                                     if (rawPayload.isEmpty() || rawPayload.size() > 1024 * 1024)
                                     {
                                         // Empty probe from an independent manual
                                         // launch: nothing to forward or activate.
                                         return;
                                     }
                                     const QStringList lines =
                                         QString::fromUtf8(rawPayload).split(u'\n');
                                     const QString command = lines.value(0);
                                     QStringList forwarded;
                                     QString selectPath;
                                     for (const QString& line : lines.mid(1))
                                     {
                                         if (line.isEmpty())
                                         {
                                             continue;
                                         }
                                         if (line.startsWith(QStringLiteral("select:")))
                                         {
                                             selectPath = line.mid(7);
                                             continue;
                                         }
                                         if (fc::win::ExplorerIntegration::isShellNamespacePath(line))
                                         {
                                             if (!fc::win::ExplorerIntegration::openInSystemExplorer(line))
                                             {
                                                 qWarning() << "FileCommander: failed to open shell namespace path in explorer:" << line;
                                             }
                                             continue;
                                         }
                                         forwarded.append(line);
                                     }
                                     if (command == QStringLiteral("new-tab"))
                                     {
                                         if (forwarded.isEmpty())
                                         {
                                             // Explorer/CLSID hand-off with no
                                             // path: just bring the window up.
                                             window.activateFromIntegration();
                                         }
                                         else
                                         {
                                             const QString firstFolder = forwarded.at(0);
                                             fc::MainWindow* target = fc::MainWindow::windowShowingFolder(
                                                 firstFolder, selectPath);
                                             if (target != nullptr)
                                             {
                                                 // Already open in some window:
                                                 // activate that tab/window with the
                                                 // requested selection instead of
                                                 // opening a duplicate tab.
                                                 target->activateFromIntegration();
                                             }
                                             else
                                             {
                                                 window.openPathInNewTab(firstFolder, false, selectPath, true);
                                                 window.activateFromIntegration();
                                                 target = &window;
                                             }
                                             if (forwarded.size() > 1)
                                             {
                                                 const QString secondFolder = forwarded.at(1);
                                                 if (fc::MainWindow* second =
                                                         fc::MainWindow::windowShowingFolder(secondFolder))
                                                 {
                                                     second->activateFromIntegration();
                                                 }
                                                 else
                                                 {
                                                     target->openPathInNewTab(secondFolder, true, {}, true);
                                                 }
                                             }
                                         }
                                     }
                                     else if (command == QStringLiteral("new-window"))
                                     {
                                         if (forwarded.isEmpty())
                                         {
                                             window.activateFromIntegration();
                                         }
                                         else
                                         {
                                             const QString firstFolder = forwarded.at(0);
                                             if (fc::MainWindow* target = fc::MainWindow::windowShowingFolder(
                                                     firstFolder, selectPath))
                                             {
                                                 // The folder is already open: reuse
                                                 // that window instead of spawning a
                                                 // duplicate one.
                                                 target->activateFromIntegration();
                                                 if (forwarded.size() > 1)
                                                 {
                                                     const QString secondFolder = forwarded.at(1);
                                                     if (fc::MainWindow* second =
                                                             fc::MainWindow::windowShowingFolder(secondFolder))
                                                     {
                                                         second->activateFromIntegration();
                                                     }
                                                     else
                                                     {
                                                         target->openPathInNewTab(secondFolder, true, {}, true);
                                                     }
                                                 }
                                             }
                                             else
                                             {
                                                 auto* secondary = new fc::MainWindow(false, &window);
                                                 secondary->setAttribute(Qt::WA_DeleteOnClose);
                                                 secondary->show();
                                                 openPaths(*secondary, forwarded, selectPath);
                                                 secondary->raise();
                                                 secondary->activateWindow();
                                             }
                                         }
                                     }
                                     else
                                     {
                                         // Legacy manual forward: reuse the
                                         // existing window showing the folder,
                                         // else open a tab in the running
                                         // window (no locked-tab prompt in the
                                         // socket handler).
                                         const auto openSecond = [](fc::MainWindow* target,
                                                                    const QStringList& folders) {
                                             if (target == nullptr || folders.size() <= 1)
                                             {
                                                 return;
                                             }
                                             const QString secondFolder = folders.at(1);
                                             if (fc::MainWindow* second =
                                                     fc::MainWindow::windowShowingFolder(secondFolder))
                                             {
                                                 second->activateFromIntegration();
                                             }
                                             else
                                             {
                                                 target->openPathInNewTab(secondFolder, true, {}, true);
                                             }
                                         };
                                         if (!forwarded.isEmpty())
                                         {
                                             const QString firstFolder = forwarded.at(0);
                                             if (fc::MainWindow* target = fc::MainWindow::windowShowingFolder(
                                                     firstFolder, selectPath))
                                             {
                                                 target->activateFromIntegration();
                                                 openSecond(target, forwarded);
                                             }
                                             else
                                             {
                                                 window.openPathInNewTab(firstFolder, false, selectPath, true);
                                                 openSecond(&window, forwarded);
                                                 window.activateFromIntegration();
                                             }
                                         }
                                         else if (!selectPath.isEmpty())
                                         {
                                             QString firstFolder = selectPath;
                                             QString item = selectPath;
                                             if (!selectPath.contains(QStringLiteral("://")))
                                             {
                                                 const QFileInfo info(selectPath);
                                                 firstFolder = info.absolutePath();
                                                 item = info.absoluteFilePath();
                                             }
                                             else
                                             {
                                                 item.clear();
                                             }
                                             if (fc::MainWindow* target = fc::MainWindow::windowShowingFolder(
                                                     firstFolder, item))
                                             {
                                                 target->activateFromIntegration();
                                             }
                                             else
                                             {
                                                 window.openPathInNewTab(firstFolder, false, item, true);
                                                 window.activateFromIntegration();
                                             }
                                         }
                                         else
                                         {
                                             window.activateFromIntegration();
                                         }
                                     }
                                 });
            }
        };
        QObject::connect(singleInstanceServer, &QLocalServer::newConnection, &window,
                         handlePendingConnections);
        if (!singleInstanceServer->listen(serverName))
        {
            qWarning() << "FileCommander: could not listen on single-instance pipe"
                       << serverName << singleInstanceServer->errorString();
            delete singleInstanceServer;
            singleInstanceServer = nullptr;
        }
        else if (singleInstanceServer->hasPendingConnections())
        {
            handlePendingConnections();
        }
    }

    if (fromShell)
    {
        if (!launchPaths.isEmpty())
        {
            window.openPathInNewTab(launchPaths.at(0), false, launchSelectPath, true);
            if (launchPaths.size() > 1)
            {
                window.openPathInNewTab(launchPaths.at(1), true, {}, true);
            }
        }
        window.activateFromIntegration();
    }
    else
    {
        openPaths(window, launchPaths, launchSelectPath);
    }
    return app.exec();
}
