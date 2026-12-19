#include "fcui/MultiRenameEngine.h"

#include <QTest>

namespace {

fc::MultiRenameItem makeItem(const QString& name,
                             const QDateTime& modified = QDateTime(QDate(2024, 3, 5), QTime(9, 7, 3)))
{
    fc::MultiRenameItem item;
    item.path = QStringLiteral("C:/Users/test/") + name;
    item.name = name;
    item.modified = modified;
    return item;
}

QString compute(const fc::MultiRenameItem& item, const fc::MultiRenamePreset& preset, int index = 0)
{
    fc::MultiRenameContext context;
    const fc::MultiRenameEngine::Result result = fc::MultiRenameEngine::computeName(item, index, preset, context);
    return result.ok() ? result.newName : QStringLiteral("ERROR:") + result.error;
}

} // namespace

class MultiRenameEngineTest final : public QObject
{
    Q_OBJECT

private slots:
    void identityByDefault();
    void dcRanges();
    void counterTokens();
    void legacyPercentAliases();
    void findReplaceModes();
    void caseStyles();
    void dateTokens();
    void pathToken();
    void variableToken();
    void fileFunctionToken();
    void invalidNamesRejected();
    void presetJsonRoundTrip();
};

void MultiRenameEngineTest::identityByDefault()
{
    const fc::MultiRenamePreset preset;
    QCOMPARE(compute(makeItem(QStringLiteral("photo.jpg")), preset), QStringLiteral("photo.jpg"));
    QCOMPARE(compute(makeItem(QStringLiteral("README")), preset), QStringLiteral("README"));
    QCOMPARE(compute(makeItem(QStringLiteral(".gitignore")), preset), QStringLiteral(".gitignore"));
}

void MultiRenameEngineTest::dcRanges()
{
    fc::MultiRenamePreset preset;
    preset.nameMask = QStringLiteral("[N2]_[N2,3]_[N1:3]_[N-2]_[N3:1]");
    preset.extMask = QStringLiteral("[E1,2]");
    // b | bcd | abc | e (single char from the end) | abc ([N3:1] swaps to
    // [N1:3] in DC), extension "tx"
    QCOMPARE(compute(makeItem(QStringLiteral("abcdef.txt")), preset),
             QStringLiteral("b_bcd_abc_e_abc.tx"));

    // DC-literal clamp behaviour: index 0 and hopeless negative ranges
    // yields an empty slice instead of a shortened one.
    preset.nameMask = QStringLiteral("[N0]");
    preset.extMask = QStringLiteral("[E]");
    QCOMPARE(compute(makeItem(QStringLiteral("abcdef.txt")), preset), QStringLiteral(".txt"));
    preset.nameMask = QStringLiteral("[N-100,2]");
    QCOMPARE(compute(makeItem(QStringLiteral("abcdef.txt")), preset), QStringLiteral(".txt"));

    // TC hyphen ranges: [N2-5] bcde, [N2-] bcdef, [N-3-] def (3rd-last..
    // end), [N2--2] bcde (2nd..2nd-last), [N-5-] bcdef (5th-last..end).
    preset.nameMask = QStringLiteral("[N2-5]_[N2-]_[N-3-]_[N2--2]_[N-5-]");
    preset.extMask = QStringLiteral("[E1-2]");
    QCOMPARE(compute(makeItem(QStringLiteral("abcdef.txt")), preset),
             QStringLiteral("bcde_bcdef_def_bcde_bcdef.tx"));

    // [A] is the full path with bad characters replaced by '.' (DC default).
    preset.nameMask = QStringLiteral("[A]");
    preset.extMask.clear();
    QCOMPARE(compute(makeItem(QStringLiteral("photo.jpg")), preset),
             QStringLiteral("C..Users.test.photo.jpg"));
}

void MultiRenameEngineTest::counterTokens()
{
    fc::MultiRenamePreset preset;
    preset.counterStart = 5;
    preset.counterInterval = 2;
    preset.counterWidth = 3;
    preset.nameMask = QStringLiteral("[N]_[C]");
    QCOMPARE(compute(makeItem(QStringLiteral("a.txt")), preset, 2), QStringLiteral("a_009.txt"));

    preset.nameMask = QStringLiteral("[C100]");
    preset.counterWidth = 0;
    QCOMPARE(compute(makeItem(QStringLiteral("a.txt")), preset, 1), QStringLiteral("102.txt"));
}

void MultiRenameEngineTest::legacyPercentAliases()
{
    fc::MultiRenamePreset preset;
    preset.nameMask = QStringLiteral("%n_%c");
    preset.extMask = QStringLiteral("%e");
    preset.counterStart = 1;
    QCOMPARE(compute(makeItem(QStringLiteral("photo.jpg")), preset, 0), QStringLiteral("photo_1.jpg"));
    QCOMPARE(compute(makeItem(QStringLiteral("photo.jpg")), preset, 1), QStringLiteral("photo_2.jpg"));

    preset.nameMask = QStringLiteral("100%%_done");
    preset.extMask.clear();
    QCOMPARE(compute(makeItem(QStringLiteral("photo.jpg")), preset), QStringLiteral("100%_done"));
}

void MultiRenameEngineTest::findReplaceModes()
{
    fc::MultiRenamePreset preset;

    // Plain, case-insensitive by default, name only.
    preset.replaceExtension = false;
    preset.find = QStringLiteral("A");
    preset.replace = QStringLiteral("x");
    QCOMPARE(compute(makeItem(QStringLiteral("banana.txt")), preset), QStringLiteral("bxnxnx.txt"));

    // With extension included the dot-separated extension is rewritten too.
    preset.replaceExtension = true;
    QCOMPARE(compute(makeItem(QStringLiteral("banana.txt")), preset), QStringLiteral("bxnxnx.txt"));
    preset.find = QStringLiteral("a");
    preset.replace = QStringLiteral("o");
    QCOMPARE(compute(makeItem(QStringLiteral("a.cat")), preset), QStringLiteral("o.cot"));

    // Only the first occurrence.
    preset.onlyFirst = true;
    preset.replaceExtension = false;
    QCOMPARE(compute(makeItem(QStringLiteral("banana.txt")), preset), QStringLiteral("bonana.txt"));

    // Case-sensitive: uppercase A does not match lowercase a.
    preset.onlyFirst = false;
    preset.caseSensitive = true;
    preset.find = QStringLiteral("A");
    QCOMPARE(compute(makeItem(QStringLiteral("banana.txt")), preset), QStringLiteral("banana.txt"));

    // Multiple pairs split by '|', applied sequentially.
    preset.caseSensitive = false;
    preset.find = QStringLiteral("a|n");
    preset.replace = QStringLiteral("o|m");
    QCOMPARE(compute(makeItem(QStringLiteral("banana.txt")), preset), QStringLiteral("bomomo.txt"));

    // Regex with group substitutions.
    preset.regExp = true;
    preset.useSubstitutions = true;
    preset.find = QStringLiteral("(a)(n)");
    preset.replace = QStringLiteral("$2$1");
    QCOMPARE(compute(makeItem(QStringLiteral("banana.txt")), preset), QStringLiteral("bnanaa.txt"));

    // Regex without substitutions inserts the replacement literally.
    preset.useSubstitutions = false;
    preset.replace = QStringLiteral("X");
    QCOMPARE(compute(makeItem(QStringLiteral("banana.txt")), preset), QStringLiteral("bXXa.txt"));

    // DC/TRegExpr has no \1 backreferences: backslash escapes the digit.
    preset.useSubstitutions = true;
    preset.find = QStringLiteral("(a)");
    preset.replace = QStringLiteral("\\1");
    QCOMPARE(compute(makeItem(QStringLiteral("banana.txt")), preset), QStringLiteral("b1n1n1.txt"));
}

void MultiRenameEngineTest::caseStyles()
{
    QCOMPARE(fc::MultiRenameEngine::applyStyle(QStringLiteral("hELLO wORLD"), 0), QStringLiteral("hELLO wORLD"));
    QCOMPARE(fc::MultiRenameEngine::applyStyle(QStringLiteral("hELLO"), 1), QStringLiteral("HELLO"));
    QCOMPARE(fc::MultiRenameEngine::applyStyle(QStringLiteral("hELLO"), 2), QStringLiteral("hello"));
    QCOMPARE(fc::MultiRenameEngine::applyStyle(QStringLiteral("hELLO wORLD"), 3), QStringLiteral("Hello world"));
    QCOMPARE(fc::MultiRenameEngine::applyStyle(QStringLiteral("hELLO wORLD"), 4), QStringLiteral("Hello World"));

    fc::MultiRenamePreset preset;
    preset.nameStyle = 4;
    preset.extStyle = 1;
    QCOMPARE(compute(makeItem(QStringLiteral("hello world.txt")), preset), QStringLiteral("Hello World.TXT"));
}

void MultiRenameEngineTest::dateTokens()
{
    fc::MultiRenamePreset preset;
    preset.nameMask = QStringLiteral("[yyyy]-[MM]-[dd]_[hh][nn][ss]");
    preset.extMask.clear();
    QCOMPARE(compute(makeItem(QStringLiteral("photo.jpg")), preset), QStringLiteral("2024-03-05_090703"));

    preset.nameMask = QStringLiteral("[h].[n]");
    QCOMPARE(compute(makeItem(QStringLiteral("photo.jpg")), preset), QStringLiteral("9.7"));

    preset.nameMask = QStringLiteral("[yy][M][s]");
    QCOMPARE(compute(makeItem(QStringLiteral("photo.jpg")), preset), QStringLiteral("2433"));

    preset.nameMask = QStringLiteral("[Y][MMM]");
    QCOMPARE(compute(makeItem(QStringLiteral("photo.jpg")), preset), QStringLiteral("24Mar"));
}

void MultiRenameEngineTest::pathToken()
{
    fc::MultiRenamePreset preset;
    preset.extMask.clear();
    preset.nameMask = QStringLiteral("[P-1]");
    QCOMPARE(compute(makeItem(QStringLiteral("photo.jpg")), preset), QStringLiteral("test"));
    preset.nameMask = QStringLiteral("[P-2]");
    QCOMPARE(compute(makeItem(QStringLiteral("photo.jpg")), preset), QStringLiteral("Users"));
    // [P0] is the drive designator "C:" - not a valid file name component.
    preset.nameMask = QStringLiteral("[P0]");
    QVERIFY(compute(makeItem(QStringLiteral("photo.jpg")), preset).startsWith(QStringLiteral("ERROR:")));
}

void MultiRenameEngineTest::variableToken()
{
    fc::MultiRenamePreset preset;
    preset.nameMask = QStringLiteral("[V:Project]_[N]");
    preset.extMask = QStringLiteral("[E]");

    fc::MultiRenameContext context;
    int prompts = 0;
    context.promptVariable = [&prompts](const QString& name) -> std::optional<QString> {
        ++prompts;
        return name == QStringLiteral("Project") ? std::optional<QString>(QStringLiteral("MyVar"))
                                                  : std::nullopt;
    };
    const auto first = fc::MultiRenameEngine::computeName(makeItem(QStringLiteral("photo.jpg")), 0, preset, context);
    QVERIFY(first.ok());
    QCOMPARE(first.newName, QStringLiteral("MyVar_photo.jpg"));
    const auto second = fc::MultiRenameEngine::computeName(makeItem(QStringLiteral("other.jpg")), 1, preset, context);
    QVERIFY(second.ok());
    QCOMPARE(second.newName, QStringLiteral("MyVar_other.jpg"));
    QCOMPARE(prompts, 1); // asked once, then reused for the whole batch
}

void MultiRenameEngineTest::fileFunctionToken()
{
    fc::MultiRenamePreset preset;
    preset.nameMask = QStringLiteral("[=exif.make]_[N]");
    fc::MultiRenameContext context;
    context.fileFunction = [](const QString& path, const QString& expr) {
        return expr == QStringLiteral("exif.make") && path.endsWith(QStringLiteral("photo.jpg"))
                   ? QStringLiteral("Canon")
                   : QString{};
    };
    const auto result = fc::MultiRenameEngine::computeName(makeItem(QStringLiteral("photo.jpg")), 0, preset, context);
    QVERIFY(result.ok());
    QCOMPARE(result.newName, QStringLiteral("Canon_photo.jpg"));

    // DC() built-in functions are handled by the engine itself.
    fc::MultiRenameItem item = makeItem(QStringLiteral("photo.jpg"));
    item.size = 2048;
    preset.nameMask = QStringLiteral("[=DC().GETFILESIZE{BYTE}]_[=DC().GETFILENAME{}]");
    preset.extMask.clear();
    const auto dcResult = fc::MultiRenameEngine::computeName(item, 0, preset, context);
    QVERIFY(dcResult.ok());
    QCOMPARE(dcResult.newName, QStringLiteral("2048_photo.jpg"));

    // Plugin(<Exif>).Width{} is normalized to "plugin:exif.Width" for the
    // caller's provider registry.
    preset.nameMask = QStringLiteral("[=Plugin(<Exif>).Width{}]_[N]");
    preset.extMask = QStringLiteral("[E]");
    context.fileFunction = [](const QString&, const QString& expr) {
        return expr == QStringLiteral("plugin:exif.Width") ? QStringLiteral("4000") : QString{};
    };
    const auto pluginResult = fc::MultiRenameEngine::computeName(item, 0, preset, context);
    QVERIFY(pluginResult.ok());
    QCOMPARE(pluginResult.newName, QStringLiteral("4000_photo.jpg"));

    // A non-empty "{unit}" parameter is forwarded as a suffix for the
    // provider registry; without a parameter no suffix is appended.
    context.fileFunction = [](const QString&, const QString& expr) {
        if (expr == QStringLiteral("plugin:test.Field{2}"))
        {
            return QStringLiteral("unit2");
        }
        if (expr == QStringLiteral("plugin:test.Field"))
        {
            return QStringLiteral("nounit");
        }
        return QString{};
    };
    preset.nameMask = QStringLiteral("[=Plugin(Test).Field{2}]_[N]");
    const auto unitResult = fc::MultiRenameEngine::computeName(item, 0, preset, context);
    QVERIFY(unitResult.ok());
    QCOMPARE(unitResult.newName, QStringLiteral("unit2_photo.jpg"));

    preset.nameMask = QStringLiteral("[=Plugin(Test).Field]_[N]");
    const auto plainResult = fc::MultiRenameEngine::computeName(item, 0, preset, context);
    QVERIFY(plainResult.ok());
    QCOMPARE(plainResult.newName, QStringLiteral("nounit_photo.jpg"));
}

void MultiRenameEngineTest::invalidNamesRejected()
{
    fc::MultiRenamePreset preset;
    preset.nameMask = QStringLiteral("bad<name");
    preset.extMask.clear();
    const fc::MultiRenameItem item = makeItem(QStringLiteral("photo.jpg"));
    fc::MultiRenameContext context;
    const auto result = fc::MultiRenameEngine::computeName(item, 0, preset, context);
    QVERIFY(!result.ok());

    preset.nameMask = QStringLiteral("CON");
    preset.extMask = QStringLiteral("txt");
    const auto reserved = fc::MultiRenameEngine::computeName(item, 0, preset, context);
    QVERIFY(!reserved.ok());
}

void MultiRenameEngineTest::presetJsonRoundTrip()
{
    fc::MultiRenamePreset preset;
    preset.name = QStringLiteral("Photos");
    preset.nameMask = QStringLiteral("[yyyy]-[N]");
    preset.extMask = QStringLiteral("[E]");
    preset.nameStyle = 3;
    preset.extStyle = 1;
    preset.find = QStringLiteral("IMG");
    preset.replace = QStringLiteral("photo");
    preset.replaceExtension = false;
    preset.regExp = true;
    preset.useSubstitutions = false;
    preset.caseSensitive = true;
    preset.onlyFirst = true;
    preset.counterStart = 42;
    preset.counterInterval = 3;
    preset.counterWidth = 4;
    preset.logEnabled = true;
    preset.logFile = QStringLiteral("rename.log");
    preset.logAppend = true;

    QCOMPARE(fc::MultiRenamePreset::fromJson(preset.toJson()), preset);
}

QTEST_MAIN(MultiRenameEngineTest)
#include "tst_multirename.moc"
