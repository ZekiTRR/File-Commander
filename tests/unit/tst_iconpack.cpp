#include "fcui/SettingsDialog.h"
#include "fcui/ToolbarDefinitions.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QTest>
#include <QTemporaryDir>

namespace {

QString cleanPath(const QString& path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path));
}

QString iconsDirectory()
{
    return cleanPath(QCoreApplication::applicationDirPath()) + QStringLiteral("/icons");
}

fc::ToolbarButtonDef buttonOfType(fc::ToolbarButtonType type)
{
    fc::ToolbarButtonDef button;
    button.type = type;
    return button;
}

} // namespace

class IconPackTest final : public QObject
{
    Q_OBJECT

private slots:
    void storagePathKeepsBundledPacksRelative();
    void storagePathLeavesExternalPathsAbsolute();
    void legacyFlatIconsPathFallsBackToPacks();
    void applyIconPackAssignsSequentialIndices();
    void clearIconOverridesResetsButtonIcons();
    void iconFieldsRoundTripThroughJsonAndXml();
};

void IconPackTest::storagePathKeepsBundledPacksRelative()
{
    const QString appDir = cleanPath(QCoreApplication::applicationDirPath());
    QVERIFY(!appDir.isEmpty());
    const QString iconsDir = iconsDirectory();

    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(iconsDir + QStringLiteral("/packs/Foo.icl")),
             QStringLiteral("icons/packs/Foo.icl"));
    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(iconsDir + QStringLiteral("/Miranda/v30/xp_star.dll")),
             QStringLiteral("icons/Miranda/v30/xp_star.dll"));
    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(
                 QDir::toNativeSeparators(iconsDir + QStringLiteral("/packs/Foo.icl"))),
             QStringLiteral("icons/packs/Foo.icl"));
    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(QStringLiteral("icons/packs/Foo.icl")),
             QStringLiteral("icons/packs/Foo.icl"));
    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(iconsDir + QStringLiteral("/../toolbars.json")),
             cleanPath(appDir + QStringLiteral("/toolbars.json")));

    QCOMPARE(fc::SettingsDialog::iconPackResolvedPath(QStringLiteral("icons/packs/Foo.icl")),
             iconsDir + QStringLiteral("/packs/Foo.icl"));
    QCOMPARE(fc::SettingsDialog::iconPackResolvedPath(QStringLiteral("icons\\Miranda\\v30\\xp_star.dll")),
             iconsDir + QStringLiteral("/Miranda/v30/xp_star.dll"));
    QCOMPARE(fc::SettingsDialog::iconPackResolvedPath(
                 QDir::toNativeSeparators(iconsDir + QStringLiteral("/packs/Foo.icl"))),
             iconsDir + QStringLiteral("/packs/Foo.icl"));

    const QString stored = fc::SettingsDialog::iconPackStoragePath(iconsDir + QStringLiteral("/Sub/Bar.ico"));
    QCOMPARE(stored, QStringLiteral("icons/Sub/Bar.ico"));
    QCOMPARE(fc::SettingsDialog::iconPackResolvedPath(stored), iconsDir + QStringLiteral("/Sub/Bar.ico"));

#ifdef Q_OS_WIN
    QString lowerDrive = iconsDir + QStringLiteral("/packs/Foo.icl");
    lowerDrive[0] = lowerDrive.at(0).toLower();
    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(lowerDrive), QStringLiteral("icons/packs/Foo.icl"));
#endif
}

void IconPackTest::storagePathLeavesExternalPathsAbsolute()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString external = cleanPath(temp.filePath(QStringLiteral("External.icl")));
    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(external), external);
    QCOMPARE(fc::SettingsDialog::iconPackResolvedPath(external), external);

    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(QString()), QString());
    QCOMPARE(fc::SettingsDialog::iconPackResolvedPath(QString()), QString());
    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(QStringLiteral("   ")), QString());
    QCOMPARE(fc::SettingsDialog::iconPackResolvedPath(QStringLiteral("\t")), QString());

    const QString relativeMissing = QStringLiteral("icons/packs/DoesNotExist.icl");
    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(relativeMissing), relativeMissing);
    QCOMPARE(fc::SettingsDialog::iconPackResolvedPath(relativeMissing),
             iconsDirectory() + QStringLiteral("/packs/DoesNotExist.icl"));

    // Relative inputs outside icons/ resolve against the executable directory
    // and are stored as absolute clean paths.
    const QString appDir = cleanPath(QCoreApplication::applicationDirPath());
    const QString resolvedOutside = appDir + QStringLiteral("/custom/Outside.icl");
    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(QStringLiteral("custom/Outside.icl")),
             resolvedOutside);
    QCOMPARE(fc::SettingsDialog::iconPackResolvedPath(QStringLiteral("custom/Outside.icl")),
             resolvedOutside);
    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(QDir::toNativeSeparators(QStringLiteral("custom/Outside.icl"))),
             resolvedOutside);
    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(QStringLiteral("icons/packs/../../custom/Outside.icl")),
             resolvedOutside);
    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(QStringLiteral("./custom/../custom/Outside.icl")),
             resolvedOutside);

    // builtin: pseudo paths are neither resolved nor rewritten.
    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(QStringLiteral("builtin:copy")),
             QStringLiteral("builtin:copy"));
    QCOMPARE(fc::SettingsDialog::iconPackResolvedPath(QStringLiteral("builtin:copy")),
             QStringLiteral("builtin:copy"));
}

void IconPackTest::legacyFlatIconsPathFallsBackToPacks()
{
    const QString appDir = cleanPath(QCoreApplication::applicationDirPath());
    const QString iconsDir = cleanPath(appDir + QStringLiteral("/icons"));
    const QString packsDir = cleanPath(iconsDir + QStringLiteral("/packs"));

    const QString legacyOnlyName = QStringLiteral("LegacyOnly.icl");
    const QString bothName = QStringLiteral("BothPlaces.icl");
    const QString legacyOnlyInPacks = cleanPath(packsDir + QLatin1Char('/') + legacyOnlyName);
    const QString bothOld = cleanPath(iconsDir + QLatin1Char('/') + bothName);
    const QString bothInPacks = cleanPath(packsDir + QLatin1Char('/') + bothName);

    QVERIFY(QDir().mkpath(packsDir));
    QScopeGuard cleanup([&] {
        for (const QString& file : {legacyOnlyInPacks, bothOld, bothInPacks})
        {
            QFile::remove(file);
        }
        // Both rmdir calls only remove empty directories.
        QDir().rmdir(packsDir);
        QDir().rmdir(iconsDir);
    });
    for (const QString& file : {legacyOnlyInPacks, bothOld, bothInPacks})
    {
        QFile handle(file);
        QVERIFY2(handle.open(QIODevice::WriteOnly), qPrintable(file));
        handle.close();
    }

    // Stored flat "icons/<name>" whose old file is gone resolves to the
    // bundled packs folder, and the storage path is normalized to it.
    QCOMPARE(fc::SettingsDialog::iconPackResolvedPath(QStringLiteral("icons/") + legacyOnlyName),
             legacyOnlyInPacks);
    QCOMPARE(fc::SettingsDialog::iconPackStoragePath(QStringLiteral("icons/") + legacyOnlyName),
             QStringLiteral("icons/packs/") + legacyOnlyName);

    // Existing file at the stored (old) location always wins over the packs one.
    QCOMPARE(fc::SettingsDialog::iconPackResolvedPath(QStringLiteral("icons/") + bothName), bothOld);

    // Nothing at either location: the stored path is returned unchanged.
    QCOMPARE(fc::SettingsDialog::iconPackResolvedPath(QStringLiteral("icons/Missing.icl")),
             iconsDir + QStringLiteral("/Missing.icl"));

    // Paths already in the new layout and Miranda libraries never fall back.
    QCOMPARE(fc::SettingsDialog::iconPackResolvedPath(QStringLiteral("icons/packs/Nope.icl")),
             packsDir + QStringLiteral("/Nope.icl"));
    QCOMPARE(fc::SettingsDialog::iconPackResolvedPath(QStringLiteral("icons/Miranda/v30/xp_star.dll")),
             iconsDir + QStringLiteral("/Miranda/v30/xp_star.dll"));
}

void IconPackTest::applyIconPackAssignsSequentialIndices()
{
    fc::ToolbarButtonDef action = buttonOfType(fc::ToolbarButtonType::Action);
    action.id = QStringLiteral("copy");
    action.iconPath = QStringLiteral("old.ico");
    action.iconIndex = 7;

    fc::ToolbarButtonDef separator = buttonOfType(fc::ToolbarButtonType::Separator);
    separator.iconPath = QStringLiteral("keep.ico");
    separator.iconIndex = 9;

    fc::ToolbarButtonDef submenu = buttonOfType(fc::ToolbarButtonType::Submenu);
    fc::ToolbarButtonDef childAction = buttonOfType(fc::ToolbarButtonType::Action);
    childAction.id = QStringLiteral("paste");
    fc::ToolbarButtonDef childSeparator = buttonOfType(fc::ToolbarButtonType::Separator);
    childSeparator.iconPath = QStringLiteral("keep-child.ico");
    childSeparator.iconIndex = 4;
    fc::ToolbarButtonDef childProgram = buttonOfType(fc::ToolbarButtonType::Program);
    childProgram.command = QStringLiteral("notepad.exe");
    submenu.children = {childAction, childSeparator, childProgram};

    fc::ToolbarButtonDef script = buttonOfType(fc::ToolbarButtonType::Script);
    script.scriptPath = QStringLiteral("scripts/demo.lua");

    QList<fc::ToolbarButtonDef> buttons{action, separator, submenu, script};
    fc::SettingsDialog::applyIconPackToButtons(buttons, QStringLiteral("icons/packs/Test.icl"), 5);

    QCOMPARE(buttons.at(0).iconPath, QStringLiteral("icons/packs/Test.icl"));
    QCOMPARE(buttons.at(0).iconIndex, 0);
    QCOMPARE(buttons.at(1).iconPath, QStringLiteral("keep.ico"));
    QCOMPARE(buttons.at(1).iconIndex, 9);

    const fc::ToolbarButtonDef& appliedSubmenu = buttons.at(2);
    QCOMPARE(appliedSubmenu.iconPath, QStringLiteral("icons/packs/Test.icl"));
    QCOMPARE(appliedSubmenu.iconIndex, 1);
    QCOMPARE(appliedSubmenu.children.size(), 3);
    QCOMPARE(appliedSubmenu.children.at(0).iconPath, QStringLiteral("icons/packs/Test.icl"));
    QCOMPARE(appliedSubmenu.children.at(0).iconIndex, 2);
    QCOMPARE(appliedSubmenu.children.at(1).iconPath, QStringLiteral("keep-child.ico"));
    QCOMPARE(appliedSubmenu.children.at(1).iconIndex, 4);
    QCOMPARE(appliedSubmenu.children.at(2).iconPath, QStringLiteral("icons/packs/Test.icl"));
    QCOMPARE(appliedSubmenu.children.at(2).iconIndex, 3);
    QCOMPARE(buttons.at(3).iconPath, QStringLiteral("icons/packs/Test.icl"));
    QCOMPARE(buttons.at(3).iconIndex, 4);

    fc::SettingsDialog::applyIconPackToButtons(buttons, QStringLiteral("icons/packs/Other.icl"), 3);
    QCOMPARE(buttons.at(0).iconPath, QStringLiteral("icons/packs/Other.icl"));
    QCOMPARE(buttons.at(0).iconIndex, 0);
    QCOMPARE(buttons.at(2).iconPath, QStringLiteral("icons/packs/Other.icl"));
    QCOMPARE(buttons.at(2).iconIndex, 1);
    QCOMPARE(buttons.at(2).children.at(0).iconIndex, 2);
    QCOMPARE(buttons.at(2).children.at(2).iconIndex, 0);
    QCOMPARE(buttons.at(3).iconIndex, 1);

    // A zero/negative pack count leaves existing icons untouched.
    fc::SettingsDialog::applyIconPackToButtons(buttons, QStringLiteral("icons/packs/Ignored.icl"), 0);
    QCOMPARE(buttons.at(0).iconPath, QStringLiteral("icons/packs/Other.icl"));
    QCOMPARE(buttons.at(0).iconIndex, 0);
}

void IconPackTest::clearIconOverridesResetsButtonIcons()
{
    fc::ToolbarButtonDef action = buttonOfType(fc::ToolbarButtonType::Action);
    action.iconPath = QStringLiteral("icons/packs/A.icl");
    action.iconIndex = 2;
    fc::ToolbarButtonDef submenu = buttonOfType(fc::ToolbarButtonType::Submenu);
    submenu.iconPath = QStringLiteral("icons/packs/A.icl");
    submenu.iconIndex = 3;
    fc::ToolbarButtonDef child = buttonOfType(fc::ToolbarButtonType::Program);
    child.command = QStringLiteral("notepad.exe");
    child.iconPath = QStringLiteral("icons/packs/A.icl");
    child.iconIndex = 4;
    submenu.children.append(child);
    fc::ToolbarButtonDef separator = buttonOfType(fc::ToolbarButtonType::Separator);
    separator.iconPath = QStringLiteral("icons/sep.ico");
    separator.iconIndex = 5;

    QList<fc::ToolbarButtonDef> buttons{action, submenu, separator};
    fc::SettingsDialog::clearIconOverridesInButtons(buttons);
    for (const fc::ToolbarButtonDef& button : buttons)
    {
        QVERIFY(button.iconPath.isEmpty());
        QCOMPARE(button.iconIndex, 0);
    }
    QCOMPARE(buttons.at(1).children.size(), 1);
    QVERIFY(buttons.at(1).children.first().iconPath.isEmpty());
    QCOMPARE(buttons.at(1).children.first().iconIndex, 0);
}

void IconPackTest::iconFieldsRoundTripThroughJsonAndXml()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    fc::ToolbarButtonDef action = buttonOfType(fc::ToolbarButtonType::Action);
    action.id = QStringLiteral("copy");
    action.iconPath = QStringLiteral("icons/packs/Test.icl");
    action.iconIndex = 3;

    fc::ToolbarButtonDef submenu = buttonOfType(fc::ToolbarButtonType::Submenu);
    submenu.label = QStringLiteral("Tools");
    submenu.iconPath = QStringLiteral("icons/Miranda/v30/xp_star.dll");
    submenu.iconIndex = 12;
    fc::ToolbarButtonDef child = buttonOfType(fc::ToolbarButtonType::Program);
    child.command = QStringLiteral("notepad.exe");
    child.iconPath = QStringLiteral("images/custom.png");
    child.iconIndex = 0;
    submenu.children.append(child);

    fc::ToolbarDef toolbar;
    toolbar.name = QStringLiteral("Icons");
    toolbar.buttons = {action, submenu};

    for (const QString& suffix : {QStringLiteral("json"), QStringLiteral("xml")})
    {
        const QString path = temp.filePath(QStringLiteral("toolbars.%1").arg(suffix));
        QString error;
        QVERIFY2(fc::ToolbarDefinitions::saveToFile(path, {toolbar}, &error), qPrintable(error));
        const QList<fc::ToolbarDef> loaded = fc::ToolbarDefinitions::loadFromFile(path, &error);
        QVERIFY2(!loaded.isEmpty(), qPrintable(error));
        QCOMPARE(loaded.first().buttons.size(), 2);
        QCOMPARE(loaded.first().buttons.at(0).iconPath, action.iconPath);
        QCOMPARE(loaded.first().buttons.at(0).iconIndex, action.iconIndex);
        QCOMPARE(loaded.first().buttons.at(1).iconPath, submenu.iconPath);
        QCOMPARE(loaded.first().buttons.at(1).iconIndex, submenu.iconIndex);
        QCOMPARE(loaded.first().buttons.at(1).children.size(), 1);
        QCOMPARE(loaded.first().buttons.at(1).children.first().iconPath, child.iconPath);
        QCOMPARE(loaded.first().buttons.at(1).children.first().iconIndex, child.iconIndex);
    }
}

QTEST_GUILESS_MAIN(IconPackTest)
#include "tst_iconpack.moc"
