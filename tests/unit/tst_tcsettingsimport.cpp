#include "fcui/TcSettingsImport.h"

#include "fccore/Settings.h"

#include <QDir>
#include <QFile>
#include <QStringConverter>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>

namespace {

QString writeFixture(const QTemporaryDir& dir, const QString& text,
                     QStringConverter::Encoding encoding = QStringConverter::Utf8)
{
    const QString path = dir.filePath(QStringLiteral("Wincmd.ini"));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return {};
    }
    {
        QTextStream stream(&file);
        stream.setEncoding(encoding);
        stream.setGenerateByteOrderMark(encoding != QStringConverter::Utf8);
        stream << text;
    }
    return path;
}

const fc::TcSettingChange* findChange(const QList<fc::TcSettingChange>& changes, const QString& fcKey)
{
    for (const fc::TcSettingChange& change : changes) {
        if (change.fcKey == fcKey) {
            return &change;
        }
    }
    return nullptr;
}

}  // namespace

class TcSettingsImportTest final : public QObject
{
    Q_OBJECT

private slots:
    void rejectsMissingFile();
    void mapsCoreSettings();
    void mapsUtf16Ini();
    void skipsPathsIntoTcInstallation();
    void reportsUnmappedKeys();
    void applySkipsUnchangedValues();
};

void TcSettingsImportTest::rejectsMissingFile()
{
    const fc::TcImportScanResult result = fc::TcSettingsImport::scan(QStringLiteral("this-wincmd-does-not-exist.ini"));
    QVERIFY(result.changes.isEmpty());
    QVERIFY(!result.warnings.isEmpty());
}

void TcSettingsImportTest::mapsCoreSettings()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString ini = writeFixture(dir, QStringLiteral("[Configuration]\n"
                                                         "PanelsVertical=1\n"
                                                         "ShowHiddenSystem=2\n"
                                                         "DarkMode=2\n"
                                                         "onlyonce=1\n"
                                                         "Savepanels=1\n"
                                                         "GetDirSize=1\n"
                                                         "Editor=C:\\Tools\\editor.exe\n"
                                                         "Viewer=C:\\Tools\\viewer.exe\n"
                                                         "[Layout]\n"
                                                         "CmdLine=0\n"
                                                         "KeyButtons=1\n"
                                                         "DriveBar1=1\n"
                                                         "[Confirmation]\n"
                                                         "OverwriteFiles=0\n"
                                                         "[AllResolutions]\n"
                                                         "FontName=Consolas\n"
                                                         "FontSize=30\n"));
    QVERIFY(!ini.isEmpty());

    const fc::TcImportScanResult result = fc::TcSettingsImport::scan(ini);
    QVERIFY2(result.warnings.isEmpty(), qPrintable(result.warnings.join(QStringLiteral(" | "))));
    QCOMPARE(result.changes.size(), 14);

    const fc::TcSettingChange* orientation = findChange(result.changes, QStringLiteral("layout/orientation"));
    QVERIFY(orientation != nullptr);
    QCOMPARE(orientation->newValue.toInt(), static_cast<int>(Qt::Vertical));
    QCOMPARE(orientation->tcSource, QStringLiteral("Wincmd.ini [Configuration] PanelsVertical"));

    const fc::TcSettingChange* hidden = findChange(result.changes, QStringLiteral("behavior/showHidden"));
    QVERIFY(hidden != nullptr);
    QCOMPARE(hidden->newValue.toBool(), true);

    const fc::TcSettingChange* theme = findChange(result.changes, QStringLiteral("appearance/theme"));
    QVERIFY(theme != nullptr);
    QCOMPARE(theme->newValue.toString(), QStringLiteral("system"));

    QVERIFY(findChange(result.changes, QStringLiteral("behavior/singleInstance")) != nullptr);
    QVERIFY(findChange(result.changes, QStringLiteral("behavior/smartWorkspaceRestore")) != nullptr);
    QVERIFY(findChange(result.changes, QStringLiteral("behavior/countFolderSizes")) != nullptr);

    const fc::TcSettingChange* editor = findChange(result.changes, QStringLiteral("editor/command"));
    QVERIFY(editor != nullptr);
    QCOMPARE(editor->newValue.toString(), QStringLiteral("C:\\Tools\\editor.exe"));
    QVERIFY(findChange(result.changes, QStringLiteral("preview/command")) != nullptr);

    const fc::TcSettingChange* commandLine = findChange(result.changes, QStringLiteral("behavior/showCommandLine"));
    QVERIFY(commandLine != nullptr);
    QCOMPARE(commandLine->newValue.toBool(), false);

    const fc::TcSettingChange* fKeyBar = findChange(result.changes, QStringLiteral("toolbars/fKeyBar"));
    QVERIFY(fKeyBar != nullptr);
    QCOMPARE(fKeyBar->newValue.toBool(), true);

    const fc::TcSettingChange* driveBar = findChange(result.changes, QStringLiteral("toolbars/driveBar"));
    QVERIFY(driveBar != nullptr);
    QCOMPARE(driveBar->newValue.toString(), QStringLiteral("top"));

    const fc::TcSettingChange* policy = findChange(result.changes, QStringLiteral("operations/defaultConflictPolicy"));
    QVERIFY(policy != nullptr);
    QCOMPARE(policy->newValue.toString(), QStringLiteral("overwrite"));

    const fc::TcSettingChange* family = findChange(result.changes, QStringLiteral("appearance/fontFamily"));
    QVERIFY(family != nullptr);
    QCOMPARE(family->newValue.toString(), QStringLiteral("Consolas"));

    // 30 pt is outside FC's 6..24 pt spin range and is clamped.
    const fc::TcSettingChange* fontSize = findChange(result.changes, QStringLiteral("appearance/fontSize"));
    QVERIFY(fontSize != nullptr);
    QCOMPARE(fontSize->newValue.toInt(), 24);
    QVERIFY(fontSize->note.contains(QStringLiteral("clamped")));
}

void TcSettingsImportTest::mapsUtf16Ini()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // TC writes Wincmd.ini as UTF-16 with a BOM.
    const QString ini = writeFixture(dir,
                                     QStringLiteral("[Configuration]\n"
                                                    "ShowHiddenSystem=1\n"
                                                    "PanelsVertical=5\n"),
                                     QStringConverter::Utf16LE);
    QVERIFY(!ini.isEmpty());

    const fc::TcImportScanResult result = fc::TcSettingsImport::scan(ini);
    const fc::TcSettingChange* hidden = findChange(result.changes, QStringLiteral("behavior/showHidden"));
    QVERIFY(hidden != nullptr);
    QCOMPARE(hidden->newValue.toBool(), true);

    // PanelsVertical=5 is not a valid orientation and is reported, not applied.
    QVERIFY(findChange(result.changes, QStringLiteral("layout/orientation")) == nullptr);
    QVERIFY(!result.warnings.isEmpty());
}

void TcSettingsImportTest::skipsPathsIntoTcInstallation()
{
    QTemporaryDir dir;
    QTemporaryDir outsideDir;
    QVERIFY(dir.isValid());
    QVERIFY(outsideDir.isValid());
    const QString outside = QDir::toNativeSeparators(outsideDir.filePath(QStringLiteral("viewer.exe")));
    const QString ini =
        writeFixture(dir, QStringLiteral("[Configuration]\n"
                                         "Editor=%%COMMANDER_PATH%%\\Programm\\ChoiceEditor\\CHOICEEDITOR.EXE\n"
                                         "Viewer=%1\n")
                              .arg(outside));
    QVERIFY(!ini.isEmpty());

    const fc::TcImportScanResult result = fc::TcSettingsImport::scan(ini);
    QVERIFY(findChange(result.changes, QStringLiteral("editor/command")) == nullptr);
    const fc::TcSettingChange* viewer = findChange(result.changes, QStringLiteral("preview/command"));
    QVERIFY(viewer != nullptr);
    QCOMPARE(viewer->newValue.toString(), outside);
    QVERIFY(result.warnings.join(QStringLiteral(" | ")).contains(QStringLiteral("Total Commander installation")));
}

void TcSettingsImportTest::reportsUnmappedKeys()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString ini = writeFixture(dir, QStringLiteral("[Configuration]\n"
                                                         "AlwaysToRoot=1\n"
                                                         "SingleClickStart=1\n"
                                                         "[Layout]\n"
                                                         "HistoryHotlistButtons=1\n"
                                                         "[ButtonbarCache]\n"
                                                         "IconDll_example.bar=\n"
                                                         "[1024x768 (8x16)]\n"
                                                         "FontName=Arial\n"));
    QVERIFY(!ini.isEmpty());

    const fc::TcImportScanResult result = fc::TcSettingsImport::scan(ini);
    QVERIFY(result.changes.isEmpty());
    QCOMPARE(result.unmapped.size(), 2);
    QVERIFY(result.unmapped.contains(QStringLiteral("[Configuration] AlwaysToRoot, SingleClickStart")));
    QVERIFY(result.unmapped.contains(QStringLiteral("[Layout] HistoryHotlistButtons")));
    const QString joined = result.unmapped.join(QStringLiteral("\n"));
    QVERIFY(!joined.contains(QStringLiteral("ButtonbarCache")));
    QVERIFY(!joined.contains(QStringLiteral("1024x768")));
    QVERIFY(!joined.contains(QStringLiteral("FontName")));
}

void TcSettingsImportTest::applySkipsUnchangedValues()
{
    fc::Settings& settings = fc::Settings::instance();
    settings.initialize();

    const QString hiddenKey = QStringLiteral("behavior/showHidden");
    const QString themeKey = QStringLiteral("appearance/theme");
    const QString singleKey = QStringLiteral("behavior/singleInstance");
    const QVariant oldHidden = settings.value(hiddenKey);
    const QVariant oldTheme = settings.value(themeKey);
    const QVariant oldSingle = settings.value(singleKey);

    settings.setValue(hiddenKey, false);
    settings.setValue(themeKey, QStringLiteral("dark"));
    settings.setValue(singleKey, false);

    QList<fc::TcSettingChange> changes;
    const auto addChange = [&changes](const QString& key, const QVariant& current, const QVariant& next) {
        fc::TcSettingChange change;
        change.fcKey = key;
        change.currentValue = current;
        change.newValue = next;
        changes.append(change);
    };
    addChange(hiddenKey, false, false);  // unchanged at scan time
    addChange(themeKey, QStringLiteral("dark"), QStringLiteral("dark"));
    addChange(themeKey, QStringLiteral("light"), QStringLiteral("dark"));  // live value already matches
    addChange(singleKey, false, true);                                     // the only real change

    QCOMPARE(fc::TcSettingsImport::apply(changes), 1);
    QCOMPARE(settings.value(singleKey).toBool(), true);

    if (oldHidden.isValid()) {
        settings.setValue(hiddenKey, oldHidden);
    } else {
        settings.remove(hiddenKey);
    }
    if (oldTheme.isValid()) {
        settings.setValue(themeKey, oldTheme);
    } else {
        settings.remove(themeKey);
    }
    if (oldSingle.isValid()) {
        settings.setValue(singleKey, oldSingle);
    } else {
        settings.remove(singleKey);
    }
    settings.sync();
}

QTEST_GUILESS_MAIN(TcSettingsImportTest)
#include "tst_tcsettingsimport.moc"
