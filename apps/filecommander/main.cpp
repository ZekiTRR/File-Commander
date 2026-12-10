#include "fcui/MainWindow.h"

#include "fccore/Settings.h"
#include "fcui/ThemeManager.h"

#include <QApplication>

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("FileCommander"));
    QCoreApplication::setApplicationName(QStringLiteral("FileCommander"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0"));

    fc::Settings::instance().initialize();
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
