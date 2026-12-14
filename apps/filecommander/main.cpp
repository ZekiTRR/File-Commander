#include "fcui/MainWindow.h"

#include "fccore/Settings.h"
#include "fcwin/CrashDump.h"
#include "fcwin/JumpList.h"
#include "fcui/ExternalPreviewer.h"
#include "fcui/ThemeManager.h"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCryptographicHash>
#include <QDir>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLocale>
#include <QTranslator>

namespace {

// Named-pipe name for the optional single-instance mode, derived from a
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
    parser.addPositionalArgument(QStringLiteral("path"),
                                 QStringLiteral("Folder to open in the active panel"),
                                 QStringLiteral("[path1] [path2]"));
    parser.process(app); // exits on --help/--version/parse errors
    const QStringList paths = parser.positionalArguments().mid(0, 2);
    const bool wantNewWindow = parser.isSet(newWindowOption);

    fc::win::installCrashDumpHandler(
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("dumps")));

    fc::Settings::instance().initialize();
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

    // Optional single-instance mode: a second launch forwards its paths to
    // the running primary window (optionally in a new secondary window)
    // and exits, instead of starting an independent process.
    QLocalServer* singleInstanceServer = nullptr;
    if (fc::Settings::instance().value(QStringLiteral("behavior/singleInstance"), false).toBool())
    {
        const QString serverName = singleInstanceServerName();
        QLocalSocket probe;
        probe.connectToServer(serverName);
        if (probe.waitForConnected(250))
        {
            QString payload = wantNewWindow ? QStringLiteral("new-window\n") : QStringLiteral("\n");
            for (const QString& path : paths)
            {
                payload += path + u'\n';
            }
            probe.write(payload.toUtf8());
            probe.waitForBytesWritten(1000);
            probe.disconnectFromServer();
            return 0;
        }
        QLocalServer::removeServer(serverName);
        singleInstanceServer = new QLocalServer(&app);
        if (!singleInstanceServer->listen(serverName))
        {
            delete singleInstanceServer;
            singleInstanceServer = nullptr;
        }
    }

    fc::MainWindow window;
    QObject::connect(&window, &fc::MainWindow::primaryWindowClosed, &app, &QCoreApplication::quit);
    window.show();

    if (singleInstanceServer != nullptr)
    {
        QObject::connect(singleInstanceServer, &QLocalServer::newConnection, &app,
                         [singleInstanceServer, &window] {
                             QLocalSocket* socket = singleInstanceServer->nextPendingConnection();
                             if (socket == nullptr)
                             {
                                 return;
                             }
                             // The client writes the payload then disconnects;
                             // TCP-like pipes have no message boundaries, so
                             // buffer readyRead chunks and parse on disconnect
                             // instead of treating the first chunk as complete.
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
                                                  const QStringList lines = QString::fromUtf8(
                                                      socket->property("fcPayload").toByteArray()).split(u'\n');
                                                  socket->deleteLater();
                                                  const bool inNewWindow =
                                                      !lines.isEmpty() && lines.first() == QStringLiteral("new-window");
                                                  QStringList forwarded;
                                                  for (const QString& line : lines.mid(1))
                                                  {
                                                      if (!line.isEmpty())
                                                      {
                                                          forwarded.append(line);
                                                      }
                                                  }
                                                  if (inNewWindow)
                                                  {
                                                      auto* secondary = new fc::MainWindow(false, &window);
                                                      secondary->setAttribute(Qt::WA_DeleteOnClose);
                                                      secondary->show();
                                                      openPaths(*secondary, forwarded);
                                                  }
                                                  else
                                                  {
                                                      openPaths(window, forwarded);
                                                      window.show();
                                                      window.raise();
                                                      window.activateWindow();
                                                  }
                                              });
                         });
    }

    openPaths(window, paths);
    return app.exec();
}
