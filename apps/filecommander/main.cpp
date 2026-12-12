#include "fcui/MainWindow.h"

#include "fccore/Settings.h"
#include "fcwin/CrashDump.h"
#include "fcui/ExternalPreviewer.h"
#include "fcui/ThemeManager.h"

#include <QApplication>
#include <QDir>
#include <QIcon>

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    // Dialogs and secondary windows must never quit the application when
    // they close; only the primary window closing quits (connected below).
    app.setQuitOnLastWindowClosed(false);
    app.setWindowIcon(QIcon(QStringLiteral(":/resources/file_commander.png")));
    QCoreApplication::setOrganizationName(QStringLiteral("FileCommander"));
    QCoreApplication::setApplicationName(QStringLiteral("FileCommander"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0"));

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

    fc::MainWindow window;
    QObject::connect(&window, &fc::MainWindow::primaryWindowClosed, &app, &QCoreApplication::quit);
    window.show();

    const QStringList args = QCoreApplication::arguments();
    if (args.size() > 1)
    {
        window.openPath(args.at(1));
    }

    return app.exec();
}
