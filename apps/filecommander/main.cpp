#include "fcui/MainWindow.h"

#include "fccore/Settings.h"
#include "fcwin/CrashDump.h"
#include "fcwin/JumpList.h"
#include "fcui/ExternalPreviewer.h"
#include "fcui/ThemeManager.h"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QDir>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>

namespace {

constexpr const char* singleInstanceServerName = "FileCommanderSingleInstance";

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
        QLocalSocket probe;
        probe.connectToServer(QLatin1String(singleInstanceServerName));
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
        QLocalServer::removeServer(QLatin1String(singleInstanceServerName));
        singleInstanceServer = new QLocalServer(&app);
        if (!singleInstanceServer->listen(QLatin1String(singleInstanceServerName)))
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
                             QObject::connect(socket, &QLocalSocket::readyRead, &window,
                                              [socket, &window] {
                                                  const QStringList lines =
                                                      QString::fromUtf8(socket->readAll()).split(u'\n');
                                                  socket->disconnectFromServer();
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
