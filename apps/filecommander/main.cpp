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
    QString directoryPath = QDir::cleanPath(QCoreApplication::applicationDirPath());
#ifdef Q_OS_WIN
    directoryPath = directoryPath.toLower();
#endif
    const QByteArray hash =
        QCryptographicHash::hash(directoryPath.toUtf8(), QCryptographicHash::Md5).toHex().left(16);
    return QStringLiteral("FileCommanderSingleInstance-") + QString::fromLatin1(hash);
}

void openPaths(fc::MainWindow& window, const QStringList& paths)
{
    if (!paths.isEmpty())
    {
        window.openPath(paths.at(0));
    }
    if (paths.size() > 1)
    {
        window.openPath(paths.at(1), true);
    }
}

// Cleans positional arguments coming from the Windows shell. A command such
// as `"<exe>" --from-shell "C:\"` is parsed by CommandLineToArgvW with the
// trailing backslash escaping the closing quote, yielding `C:"`; the stray
// quote is chopped here. Unexpanded "%1" placeholders are dropped as well.
QStringList cleanedLaunchPaths(const QStringList& rawPaths)
{
    QStringList cleaned;
    for (QString path : rawPaths.mid(0, 2))
    {
        if (path.endsWith(QLatin1Char('"')))
        {
            path.chop(1);
        }
        if (path.isEmpty() || path == QStringLiteral("%1"))
        {
            continue;
        }
        cleaned.append(path);
    }
    return cleaned;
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
    QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0"));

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
    parser.addPositionalArgument(QStringLiteral("path"),
                                 QStringLiteral("Folder to open in the active panel"),
                                 QStringLiteral("[path1] [path2]"));
    parser.process(app); // exits on --help/--version/parse errors
    QStringList paths = cleanedLaunchPaths(parser.positionalArguments());
    const bool wantNewWindow = parser.isSet(newWindowOption);
    const bool fromShell = parser.isSet(fromShellOption);

    fc::Settings::instance().initialize();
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
    if (hadShellNamespacePath && paths.isEmpty())
    {
        return 0;
    }

    const bool singleInstanceEnabled =
        fc::Settings::instance().value(QStringLiteral("behavior/singleInstance"), false).toBool();
    const QString openMode =
        fc::Settings::instance().value(QStringLiteral("integration/explorerOpenMode"),
                                       QStringLiteral("tab")).toString();
    const bool openInWindow = openMode == QStringLiteral("window");

    // Payload protocol (UTF-8 lines): the first line is the command
    // ("new-window", "new-tab" or empty for legacy manual forwarding),
    // followed by one path per line.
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
    for (const QString& path : paths)
    {
        payload += path + u'\n';
    }

    // Probe for a running instance before any heavy initialization (crash
    // dump handler, previewer detection, theme loading): a forwarding client
    // exits as fast as possible. The primary instance always hosts the pipe,
    // even when behavior/singleInstance is off, so shell integration launches
    // can reach an already running window.
    bool hostServer = false;
    {
        const QString serverName = singleInstanceServerName();
        QLocalSocket probe;
        probe.connectToServer(serverName);
        if (probe.waitForConnected(250))
        {
            if (fromShell || singleInstanceEnabled)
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
                                     for (const QString& line : lines.mid(1))
                                     {
                                         if (line.isEmpty())
                                         {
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
                                         if (!forwarded.isEmpty())
                                         {
                                             window.openPathInNewTab(forwarded.at(0));
                                             if (forwarded.size() > 1)
                                             {
                                                 window.openPathInNewTab(forwarded.at(1), true);
                                             }
                                         }
                                         window.activateFromIntegration();
                                     }
                                     else if (command == QStringLiteral("new-window"))
                                     {
                                         auto* secondary = new fc::MainWindow(false, &window);
                                         secondary->setAttribute(Qt::WA_DeleteOnClose);
                                         secondary->show();
                                         openPaths(*secondary, forwarded);
                                         secondary->raise();
                                         secondary->activateWindow();
                                     }
                                     else
                                     {
                                         openPaths(window, forwarded);
                                         window.activateFromIntegration();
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
        if (!paths.isEmpty())
        {
            window.openPathInNewTab(paths.at(0));
            if (paths.size() > 1)
            {
                window.openPathInNewTab(paths.at(1), true);
            }
        }
        window.activateFromIntegration();
    }
    else
    {
        openPaths(window, paths);
    }
    return app.exec();
}
