#include "fcui/MainWindow.h"

#include "fccore/Settings.h"
#include "fcwin/CrashDump.h"
#include "fcui/ExternalPreviewer.h"
#include "fcui/ThemeManager.h"

#include <QApplication>
#include <QDir>

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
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
    window.show();

    const QStringList args = QCoreApplication::arguments();
    if (args.size() > 1)
    {
        window.openPath(args.at(1));
    }

    return app.exec();
}
