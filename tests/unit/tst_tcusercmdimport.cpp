#include "fcui/TcUsercmdImport.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>

namespace {

QString writeTextFile(const QTemporaryDir& dir, const QString& name, const QByteArray& bytes)
{
    const QString path = dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return {};
    }
    file.write(bytes);
    file.close();
    return path;
}

QByteArray utf16LeWithBom(const QString& text)
{
    QByteArray bytes;
    bytes.append(static_cast<char>(0xFF));
    bytes.append(static_cast<char>(0xFE));
    const ushort* units = text.utf16();
    for (qsizetype i = 0; i < text.size(); ++i) {
        const ushort unit = units[i];
        bytes.append(static_cast<char>(unit & 0xFF));
        bytes.append(static_cast<char>((unit >> 8) & 0xFF));
    }
    return bytes;
}

bool hasWarning(const QStringList& warnings, const QString& fragment)
{
    for (const QString& warning : warnings) {
        if (warning.contains(fragment)) {
            return true;
        }
    }
    return false;
}

}  // namespace

class TcUsercmdImportTest final : public QObject
{
    Q_OBJECT

private slots:
    void importsProgramAndActionCommands();
    void keepsValuesLiteralInUtf16File();
    void warnsForMissingFile();
};

void TcUsercmdImportTest::importsProgramAndActionCommands()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString content = QStringLiteral("; TC user commands\n"
                                           "[em_FirstProgram]\n"
                                           "cmd=%COMMANDER_PATH%\\Tools\\doit.exe\n"
                                           "param=--mode \"two words\" %S plain\n"
                                           "menu=Run It\n"
                                           "tooltip=Does things\n"
                                           "path=%COMMANDER_PATH%\\Tools\n"
                                           "button=\n"
                                           "iconic=0\n"
                                           "\n"
                                           "[em_Copy]\n"
                                           "cmd=cm_Copy\n"
                                           "menu=Copy Files\n"
                                           "\n"
                                           "[em_Unknown]\n"
                                           "cmd=cm_NoSuchCommand\n"
                                           "menu=Unknown\n"
                                           "\n"
                                           "[em_Empty]\n"
                                           "cmd=\n"
                                           "menu=Empty\n");
    const QString path = writeTextFile(dir, QStringLiteral("Usercmd.ini"), content.toUtf8());
    QVERIFY(!path.isEmpty());

    const fc::TcUsercmdImportResult result = fc::importTcUsercmdFile(path, QStringLiteral("My Commands"));
    QCOMPARE(result.toolbars.size(), 1);
    const fc::ToolbarDef toolbar = result.toolbars.first();
    QCOMPARE(toolbar.name, QStringLiteral("My Commands"));
    QCOMPARE(toolbar.buttons.size(), 2);
    QCOMPARE(result.importedCommands, 2);
    QCOMPARE(result.importedActions, 1);
    QCOMPARE(result.skipped, 2);

    const fc::ToolbarButtonDef program = toolbar.buttons.at(0);
    QCOMPARE(program.type, fc::ToolbarButtonType::Program);
    QCOMPARE(program.label, QStringLiteral("Run It"));
    QCOMPARE(program.tooltip, QStringLiteral("Does things"));
    QCOMPARE(program.command, QStringLiteral("%COMMANDER_PATH%\\Tools\\doit.exe"));
    QCOMPARE(program.arguments, (QStringList{QStringLiteral("--mode"), QStringLiteral("two words"),
                                             QStringLiteral("%S"), QStringLiteral("plain")}));
    QCOMPARE(program.workingDirectory, QStringLiteral("%COMMANDER_PATH%\\Tools"));

    const fc::ToolbarButtonDef action = toolbar.buttons.at(1);
    QCOMPARE(action.type, fc::ToolbarButtonType::Action);
    QCOMPARE(action.id, QStringLiteral("copy"));
    QCOMPARE(action.label, QStringLiteral("Copy Files"));

    QVERIFY(hasWarning(result.warnings, QStringLiteral("[em_Empty]")));
    QVERIFY(hasWarning(result.warnings, QStringLiteral("cm_NoSuchCommand")));
    QVERIFY(hasWarning(result.warnings, QStringLiteral("%S")));
    QVERIFY(hasWarning(result.warnings, QStringLiteral("%COMMANDER_PATH%")));
}

void TcUsercmdImportTest::keepsValuesLiteralInUtf16File()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString content = QStringLiteral("[em_Utf16]\r\n"
                                           "cmd=\"C:\\Tools\\app.exe\"\r\n"
                                           "param=/a,b \"c d\"\r\n");
    const QString path = writeTextFile(dir, QStringLiteral("Usercmd.ini"), utf16LeWithBom(content));
    QVERIFY(!path.isEmpty());

    const fc::TcUsercmdImportResult result = fc::importTcUsercmdFile(path);
    QCOMPARE(result.toolbars.size(), 1);
    const fc::ToolbarDef toolbar = result.toolbars.first();
    QCOMPARE(toolbar.name, QStringLiteral("TC User Commands"));
    QCOMPARE(toolbar.buttons.size(), 1);
    const fc::ToolbarButtonDef button = toolbar.buttons.first();
    QCOMPARE(button.type, fc::ToolbarButtonType::Program);
    QCOMPARE(button.label, QStringLiteral("em_Utf16"));
    QCOMPARE(button.command, QStringLiteral("C:\\Tools\\app.exe"));
    QCOMPARE(button.arguments, (QStringList{QStringLiteral("/a,b"), QStringLiteral("c d")}));
    QVERIFY(result.warnings.isEmpty());
}

void TcUsercmdImportTest::warnsForMissingFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const fc::TcUsercmdImportResult result = fc::importTcUsercmdFile(dir.filePath(QStringLiteral("missing.ini")));
    QVERIFY(result.toolbars.isEmpty());
    QCOMPARE(result.warnings.size(), 1);
    QVERIFY(result.warnings.first().contains(QStringLiteral("does not exist")));
    QCOMPARE(result.importedCommands, 0);
    QCOMPARE(result.importedActions, 0);
    QCOMPARE(result.skipped, 0);
}

QTEST_GUILESS_MAIN(TcUsercmdImportTest)
#include "tst_tcusercmdimport.moc"
