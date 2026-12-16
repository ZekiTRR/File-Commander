#include "fcui/ToolbarDefinitions.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

namespace {

bool writeFile(const QString& path, const QByteArray& contents)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(contents) == contents.size();
}

QByteArray readFile(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}

fc::ToolbarButtonDef scriptButton(const QString& uid, fc::ToolbarScriptMode mode)
{
    fc::ToolbarButtonDef button;
    button.uid = uid;
    button.type = fc::ToolbarButtonType::Script;
    button.label = QStringLiteral("Toolbar script");
    button.scriptMode = mode;
    button.scriptPath = QStringLiteral("scripts/not-installed.lua");
    button.inlineCode = QStringLiteral("fc.ui.notify('hello', 'from inline')\n");
    button.loopMode = fc::ToolbarLoopMode::Once;
    button.directives = {QStringLiteral("nodeselect"), QStringLiteral("hidden")};
    button.arguments = {QStringLiteral("one argument"), QStringLiteral("two")};
    button.workingDirectory = QStringLiteral("%P");
    return button;
}

fc::ToolbarButtonDef separatorButton()
{
    fc::ToolbarButtonDef button;
    button.uid = QStringLiteral("separator");
    button.type = fc::ToolbarButtonType::Separator;
    return button;
}

fc::ToolbarButtonDef submenuWithChildren(int childCount)
{
    fc::ToolbarButtonDef submenu;
    submenu.uid = QStringLiteral("submenu");
    submenu.type = fc::ToolbarButtonType::Submenu;
    for (int index = 0; index < childCount; ++index) {
        submenu.children.append(separatorButton());
    }
    return submenu;
}

fc::ToolbarButtonDef buttonChain(int depth)
{
    fc::ToolbarButtonDef button = separatorButton();
    for (int index = 0; index < depth; ++index) {
        fc::ToolbarButtonDef parent = submenuWithChildren(0);
        parent.children.append(button);
        button = parent;
    }
    return button;
}

int treeSize(const fc::ToolbarButtonDef& button)
{
    int size = 1;
    for (const fc::ToolbarButtonDef& child : button.children) {
        size += treeSize(child);
    }
    return size;
}

// The dimensions are toolbar count, top-level button count, child count,
// and nesting depth, respectively. Root buttons have depth zero.
QList<fc::ToolbarDef> configurationAtLimit(int dimension, bool overLimit)
{
    const int extra = overLimit ? 1 : 0;
    fc::ToolbarDef toolbar;
    toolbar.name = QStringLiteral("Boundary toolbar");
    QList<fc::ToolbarDef> defs;
    if (dimension == 0) {
        for (int index = 0; index < 256 + extra; ++index) {
            defs.append(toolbar);
        }
        return defs;
    }
    if (dimension == 1) {
        for (int index = 0; index < 4096 + extra; ++index) {
            toolbar.buttons.append(separatorButton());
        }
    } else if (dimension == 2) {
        toolbar.buttons.append(submenuWithChildren(4096 + extra));
    } else {
        toolbar.buttons.append(buttonChain(32 + extra));
    }
    return {toolbar};
}

QJsonObject minimalButtonJson(const fc::ToolbarButtonDef& button)
{
    // Small JSON fixtures isolate node/depth rejection from the 1 MiB byte cap.
    QJsonObject object;
    object.insert(QStringLiteral("id"), button.uid);
    object.insert(QStringLiteral("type"), button.type == fc::ToolbarButtonType::Submenu
                                             ? QStringLiteral("submenu")
                                             : QStringLiteral("separator"));
    if (!button.children.isEmpty()) {
        QJsonArray children;
        for (const fc::ToolbarButtonDef& child : button.children) {
            children.append(minimalButtonJson(child));
        }
        object.insert(QStringLiteral("children"), children);
    }
    return object;
}

QJsonObject clipboardEnvelope(const QJsonObject& button)
{
    QJsonObject root;
    root.insert(QStringLiteral("format"), QStringLiteral("FileCommander.ToolbarButton"));
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("button"), button);
    return root;
}

} // namespace

class ToolbarFormatsTest final : public QObject
{
    Q_OBJECT

private slots:
    void jsonPersistenceKeepsFileAndInlineScripts();
    void missingJsonReportsLoadError();
    void corruptJsonWithoutBackupReportsLoadError();
    void emptyJsonClearsStaleLoadError();
    void preservesValidBackupAfterSavingRecoveredJson();
    void clipboardEnvelopeRejectsUnknownAndMalformedData();
    void legacyXmlCanBeExportedWithoutChangingTheSource();
    void roundTripsInlineScriptLargerThanOneMiB();
    void rejectsOversizedConfigWithoutReplacingDestination();
    void configurationCountBoundaries_data();
    void configurationCountBoundaries();
    void rejectsOverLimitXmlWithoutTruncatedSuccess_data();
    void rejectsOverLimitXmlWithoutTruncatedSuccess();
    void clipboardCountsAllNodesIncludingSubmenus();
    void clipboardDepthBoundaryIsSymmetric();
};

void ToolbarFormatsTest::jsonPersistenceKeepsFileAndInlineScripts()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    fc::ToolbarDef toolbar;
    toolbar.name = QStringLiteral("Automation");
    toolbar.position = QStringLiteral("bottom");
    toolbar.buttons.append(scriptButton(QStringLiteral("file-script"), fc::ToolbarScriptMode::File));
    toolbar.buttons.append(scriptButton(QStringLiteral("inline-script"), fc::ToolbarScriptMode::Inline));

    fc::ToolbarButtonDef submenu;
    submenu.uid = QStringLiteral("tools-menu");
    submenu.type = fc::ToolbarButtonType::Submenu;
    submenu.submenuMode = fc::ToolbarSubmenuMode::Subbar;
    submenu.label = QStringLiteral("Tools");
    submenu.children.append(toolbar.buttons.at(1));
    toolbar.buttons.append(submenu);

    const QString jsonPath = temp.filePath(QStringLiteral("toolbars.json"));
    QString error;
    QVERIFY2(fc::ToolbarDefinitions::saveToFile(jsonPath, {toolbar}, &error), qPrintable(error));

    const QList<fc::ToolbarDef> loaded = fc::ToolbarDefinitions::loadFromFile(jsonPath, &error);
    QVERIFY2(!loaded.isEmpty(), qPrintable(error));
    QCOMPARE(loaded.size(), 1);
    QCOMPARE(loaded.first().name, toolbar.name);
    QCOMPARE(loaded.first().position, toolbar.position);
    QCOMPARE(loaded.first().buttons.size(), 3);

    const fc::ToolbarButtonDef& fileButton = loaded.first().buttons.at(0);
    QCOMPARE(fileButton.type, fc::ToolbarButtonType::Script);
    QCOMPARE(fileButton.uid, QStringLiteral("file-script"));
    QCOMPARE(fileButton.scriptMode, fc::ToolbarScriptMode::File);
    QCOMPARE(fileButton.scriptPath, QStringLiteral("scripts/not-installed.lua"));
    QCOMPARE(fileButton.arguments, (QStringList{QStringLiteral("one argument"), QStringLiteral("two")}));
    QCOMPARE(fileButton.loopMode, fc::ToolbarLoopMode::Once);
    QCOMPARE(fileButton.directives, (QStringList{QStringLiteral("nodeselect"), QStringLiteral("hidden")}));

    const fc::ToolbarButtonDef& inlineButton = loaded.first().buttons.at(1);
    QCOMPARE(inlineButton.scriptMode, fc::ToolbarScriptMode::Inline);
    QCOMPARE(inlineButton.inlineCode, QStringLiteral("fc.ui.notify('hello', 'from inline')\n"));

    const fc::ToolbarButtonDef& loadedSubmenu = loaded.first().buttons.at(2);
    QCOMPARE(loadedSubmenu.submenuMode, fc::ToolbarSubmenuMode::Subbar);
    QCOMPARE(loadedSubmenu.children.size(), 1);
    QCOMPARE(loadedSubmenu.children.first().scriptMode, fc::ToolbarScriptMode::Inline);
    QCOMPARE(loadedSubmenu.children.first().inlineCode, inlineButton.inlineCode);
}

void ToolbarFormatsTest::missingJsonReportsLoadError()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    const QString path = temp.filePath(QStringLiteral("missing-toolbars.json"));
    QVERIFY(!QFile::exists(path));
    QVERIFY(!QFile::exists(path + QStringLiteral(".bak")));

    QString error;
    const QList<fc::ToolbarDef> loaded = fc::ToolbarDefinitions::loadFromFile(path, &error);
    QVERIFY(loaded.isEmpty());
    QVERIFY(!error.isEmpty());
}

void ToolbarFormatsTest::corruptJsonWithoutBackupReportsLoadError()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    const QString path = temp.filePath(QStringLiteral("corrupt-toolbars.json"));
    QVERIFY(writeFile(path, QByteArrayLiteral("{not valid JSON")));
    QVERIFY(!QFile::exists(path + QStringLiteral(".bak")));

    QString error;
    const QList<fc::ToolbarDef> loaded = fc::ToolbarDefinitions::loadFromFile(path, &error);
    QVERIFY(loaded.isEmpty());
    QVERIFY(!error.isEmpty());
}

void ToolbarFormatsTest::emptyJsonClearsStaleLoadError()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    const QString path = temp.filePath(QStringLiteral("empty-toolbars.json"));
    QString error;
    QVERIFY2(fc::ToolbarDefinitions::saveToFile(path, QList<fc::ToolbarDef>{}, &error), qPrintable(error));

    error = QStringLiteral("stale load error");
    const QList<fc::ToolbarDef> loaded = fc::ToolbarDefinitions::loadFromFile(path, &error);
    QVERIFY(loaded.isEmpty());
    QVERIFY2(error.isEmpty(), qPrintable(error));
}

void ToolbarFormatsTest::preservesValidBackupAfterSavingRecoveredJson()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    fc::ToolbarDef original;
    original.name = QStringLiteral("Recovered toolbar");
    original.buttons.append(scriptButton(QStringLiteral("recovered-script"), fc::ToolbarScriptMode::Inline));

    const QString path = temp.filePath(QStringLiteral("toolbars.json"));
    const QString backupPath = path + QStringLiteral(".bak");
    QString error;
    QVERIFY2(fc::ToolbarDefinitions::saveToFile(path, {original}, &error), qPrintable(error));
    QVERIFY(QFile::copy(path, backupPath));

    const QByteArray corruptJson = QByteArrayLiteral("{not valid JSON");
    QVERIFY(writeFile(path, corruptJson));
    const QList<fc::ToolbarDef> recovered = fc::ToolbarDefinitions::loadFromFile(path, &error);
    QVERIFY2(!recovered.isEmpty(), qPrintable(error));
    QCOMPARE(recovered.size(), 1);
    QCOMPARE(recovered.first().name, original.name);
    QCOMPARE(recovered.first().buttons.size(), 1);
    QCOMPARE(recovered.first().buttons.first().inlineCode, original.buttons.first().inlineCode);
    QCOMPARE(readFile(path), corruptJson);

    fc::ToolbarDef updated = recovered.first();
    updated.name = QStringLiteral("Updated toolbar");
    updated.buttons.first().inlineCode = QStringLiteral("return 'updated'");
    QVERIFY2(fc::ToolbarDefinitions::saveToFile(path, {updated}, &error), qPrintable(error));

    const QList<fc::ToolbarDef> saved = fc::ToolbarDefinitions::loadFromFile(path, &error);
    QVERIFY2(!saved.isEmpty(), qPrintable(error));
    QCOMPARE(saved.size(), 1);
    QCOMPARE(saved.first().name, updated.name);
    QCOMPARE(saved.first().buttons.size(), 1);
    QCOMPARE(saved.first().buttons.first().inlineCode, updated.buttons.first().inlineCode);

    // Force another recovery to prove the save preserved the valid backup.
    QVERIFY(writeFile(path, corruptJson));
    const QList<fc::ToolbarDef> recoveredAgain = fc::ToolbarDefinitions::loadFromFile(path, &error);
    QVERIFY2(!recoveredAgain.isEmpty(), qPrintable(error));
    QCOMPARE(recoveredAgain.size(), 1);
    QCOMPARE(recoveredAgain.first().name, original.name);
    QCOMPARE(recoveredAgain.first().buttons.size(), 1);
    QCOMPARE(recoveredAgain.first().buttons.first().uid, original.buttons.first().uid);
    QCOMPARE(recoveredAgain.first().buttons.first().inlineCode, original.buttons.first().inlineCode);
}

void ToolbarFormatsTest::clipboardEnvelopeRejectsUnknownAndMalformedData()
{
    fc::ToolbarButtonDef original = scriptButton(QStringLiteral("clipboard-script"), fc::ToolbarScriptMode::Inline);
    original.inlineCode = QStringLiteral("return fc.args");
    const QByteArray encoded = fc::serializeToolbarButton(original);
    QVERIFY(!encoded.isEmpty());
    QVERIFY(encoded.contains("FileCommander.ToolbarButton"));

    fc::ToolbarButtonDef decoded;
    QString error;
    QVERIFY2(fc::deserializeToolbarButton(encoded, &decoded, &error), qPrintable(error));
    QCOMPARE(decoded.uid, original.uid);
    QCOMPARE(decoded.scriptMode, fc::ToolbarScriptMode::Inline);
    QCOMPARE(decoded.inlineCode, original.inlineCode);

    const QJsonDocument validEnvelope = QJsonDocument::fromJson(encoded);
    QVERIFY(validEnvelope.isObject());
    QJsonObject unsupportedVersion = validEnvelope.object();
    unsupportedVersion.insert(QStringLiteral("version"), 999);

    fc::ToolbarButtonDef unchanged = scriptButton(QStringLiteral("keep-me"), fc::ToolbarScriptMode::File);
    const QString preservedUid = unchanged.uid;
    QVERIFY(!fc::deserializeToolbarButton(QJsonDocument(unsupportedVersion).toJson(), &unchanged, &error));
    QCOMPARE(unchanged.uid, preservedUid);

    QByteArray unknownSchema = encoded;
    unknownSchema.replace("FileCommander.ToolbarButton", "FileCommander.UnknownButton");
    QVERIFY(!fc::deserializeToolbarButton(unknownSchema, &unchanged, &error));
    QCOMPARE(unchanged.uid, preservedUid);

    QVERIFY(!fc::deserializeToolbarButton(QByteArrayLiteral("{not valid JSON"), &unchanged, &error));
    QCOMPARE(unchanged.uid, preservedUid);

    QJsonObject unknownButton;
    unknownButton.insert(QStringLiteral("type"), QStringLiteral("future-button-kind"));
    unchanged.uid = preservedUid;
    QVERIFY(!fc::toolbarButtonFromJson(unknownButton, &unchanged, &error));
    QCOMPARE(unchanged.uid, preservedUid);
}

void ToolbarFormatsTest::legacyXmlCanBeExportedWithoutChangingTheSource()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString xmlPath = temp.filePath(QStringLiteral("toolbars.xml"));
    const QByteArray xml = QByteArrayLiteral(
        "<?xml version=\"1.0\"?><toolbars version=\"2\"><toolbar name=\"Legacy\" position=\"top\">"
        "<button type=\"script\" label=\"Unavailable script\" command=\"scripts/missing.lua\">"
        "<args><arg>--preserve spaces</arg></args></button>"
        "<button type=\"action\" id=\"copy\" label=\"Copy\"/>"
        "</toolbar></toolbars>");
    QVERIFY(writeFile(xmlPath, xml));

    QString error;
    const QList<fc::ToolbarDef> legacy = fc::ToolbarDefinitions::loadFromFile(xmlPath, &error);
    QVERIFY2(!legacy.isEmpty(), qPrintable(error));
    QCOMPARE(legacy.size(), 1);
    QCOMPARE(legacy.first().buttons.size(), 2);
    QCOMPARE(legacy.first().buttons.first().type, fc::ToolbarButtonType::Script);
    const auto scriptLocation = [](const fc::ToolbarButtonDef& button) {
        return button.scriptPath.isEmpty() ? button.command : button.scriptPath;
    };
    QCOMPARE(scriptLocation(legacy.first().buttons.first()), QStringLiteral("scripts/missing.lua"));
    QCOMPARE(legacy.first().buttons.first().arguments, (QStringList{QStringLiteral("--preserve spaces")}));

    const QString migratedPath = temp.filePath(QStringLiteral("migrated.json"));
    QVERIFY2(fc::ToolbarDefinitions::saveToFile(migratedPath, legacy, &error), qPrintable(error));
    const QList<fc::ToolbarDef> migrated = fc::ToolbarDefinitions::loadFromFile(migratedPath, &error);
    QVERIFY2(!migrated.isEmpty(), qPrintable(error));
    QCOMPARE(migrated.first().buttons.size(), 2);
    QCOMPARE(migrated.first().buttons.first().type, fc::ToolbarButtonType::Script);
    QCOMPARE(scriptLocation(migrated.first().buttons.first()), QStringLiteral("scripts/missing.lua"));
    QCOMPARE(readFile(xmlPath), xml);
}

void ToolbarFormatsTest::roundTripsInlineScriptLargerThanOneMiB()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    fc::ToolbarButtonDef button;
    button.uid = QStringLiteral("large-inline-script");
    button.type = fc::ToolbarButtonType::Script;
    button.scriptMode = fc::ToolbarScriptMode::Inline;
    button.inlineCode = QStringLiteral("-- Unicode: 雪\n-- ")
        + QString(2 * 1024 * 1024, QLatin1Char('x'))
        + QStringLiteral("\n-- конец\n");
    QVERIFY(button.inlineCode.size() > 1024 * 1024);

    fc::ToolbarDef toolbar;
    toolbar.name = QStringLiteral("Large script");
    toolbar.buttons.append(button);

    QString error;
    for (const QString& suffix : {QStringLiteral("json"), QStringLiteral("xml")})
    {
        const QString path = temp.filePath(QStringLiteral("large-toolbars.%1").arg(suffix));
        QVERIFY2(fc::ToolbarDefinitions::saveToFile(path, {toolbar}, &error), qPrintable(error));
        const QList<fc::ToolbarDef> loaded = fc::ToolbarDefinitions::loadFromFile(path, &error);
        QVERIFY2(!loaded.isEmpty(), qPrintable(error));
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(loaded.first().buttons.size(), 1);
        QCOMPARE(loaded.first().buttons.first().scriptMode, fc::ToolbarScriptMode::Inline);
        QCOMPARE(loaded.first().buttons.first().inlineCode, button.inlineCode);
    }
}

void ToolbarFormatsTest::rejectsOversizedConfigWithoutReplacingDestination()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    fc::ToolbarButtonDef button;
    button.uid = QStringLiteral("oversized-inline-script");
    button.type = fc::ToolbarButtonType::Script;
    button.scriptMode = fc::ToolbarScriptMode::Inline;
    button.inlineCode = QStringLiteral("-- ") + QString(16 * 1024 * 1024, QLatin1Char('x'));

    fc::ToolbarDef toolbar;
    toolbar.name = QStringLiteral("Oversized config");
    toolbar.buttons.append(button);

    const QString path = temp.filePath(QStringLiteral("toolbars.json"));
    const QByteArray sentinel = QByteArrayLiteral("existing configuration must survive\n");
    QVERIFY(writeFile(path, sentinel));

    QString error;
    QVERIFY(!fc::ToolbarDefinitions::saveToFile(path, {toolbar}, &error));
    // The error text is an implementation detail of the public error channel;
    // the stable contract is rejection of the over-limit payload and atomic
    // preservation of the existing destination.
    QVERIFY(!error.isEmpty());
    QCOMPARE(readFile(path), sentinel);
}

void ToolbarFormatsTest::configurationCountBoundaries_data()
{
    QTest::addColumn<QString>("suffix");
    QTest::addColumn<int>("dimension");
    for (const QString& suffix : {QStringLiteral("xml"), QStringLiteral("json")}) {
        for (int dimension = 0; dimension < 4; ++dimension) {
            const QByteArray name = suffix.toLatin1() + '-' + QByteArray::number(dimension);
            QTest::newRow(name.constData()) << suffix << dimension;
        }
    }
}

void ToolbarFormatsTest::configurationCountBoundaries()
{
    QFETCH(QString, suffix);
    QFETCH(int, dimension);
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("toolbars.%1").arg(suffix));
    const QString backupPath = path + QStringLiteral(".bak");
    const QList<fc::ToolbarDef> valid = configurationAtLimit(dimension, false);
    QString error;
    QVERIFY2(fc::ToolbarDefinitions::saveToFile(path, valid, &error), qPrintable(error));
    const QList<fc::ToolbarDef> loaded = fc::ToolbarDefinitions::loadFromFile(path, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(loaded.size(), valid.size());
    for (int toolbar = 0; toolbar < valid.size(); ++toolbar) {
        QCOMPARE(loaded.at(toolbar).buttons.size(), valid.at(toolbar).buttons.size());
        for (int button = 0; button < valid.at(toolbar).buttons.size(); ++button) {
            QCOMPARE(treeSize(loaded.at(toolbar).buttons.at(button)),
                     treeSize(valid.at(toolbar).buttons.at(button)));
        }
    }

    const QByteArray primarySentinel = QByteArrayLiteral("preserve existing primary\n");
    const QByteArray backupSentinel = QByteArrayLiteral("preserve existing backup\n");
    QVERIFY(writeFile(path, primarySentinel));
    QVERIFY(writeFile(backupPath, backupSentinel));
    QVERIFY(!fc::ToolbarDefinitions::saveToFile(path, configurationAtLimit(dimension, true), &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(readFile(path), primarySentinel);
    QCOMPARE(readFile(backupPath), backupSentinel);
}

void ToolbarFormatsTest::rejectsOverLimitXmlWithoutTruncatedSuccess_data()
{
    QTest::addColumn<int>("dimension");
    QTest::newRow("toolbars") << 0;
    QTest::newRow("buttons") << 1;
    QTest::newRow("children") << 2;
    QTest::newRow("depth") << 3;
}

void ToolbarFormatsTest::rejectsOverLimitXmlWithoutTruncatedSuccess()
{
    QFETCH(int, dimension);
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("toolbars.xml"));
    QByteArray xml = QByteArrayLiteral("<toolbars>");
    if (dimension == 0) {
        xml += QByteArrayLiteral("<toolbar name=\"Boundary\"/>").repeated(257);
    } else {
        xml += QByteArrayLiteral("<toolbar name=\"Boundary\">");
        if (dimension == 1) {
            xml += QByteArrayLiteral("<button type=\"separator\"/>").repeated(4097);
        } else if (dimension == 2) {
            xml += QByteArrayLiteral("<button type=\"submenu\">");
            xml += QByteArrayLiteral("<button type=\"separator\"/>").repeated(4097);
            xml += QByteArrayLiteral("</button>");
        } else {
            xml += QByteArrayLiteral("<button type=\"submenu\">").repeated(33);
            xml += QByteArrayLiteral("<button type=\"separator\"/>");
            xml += QByteArrayLiteral("</button>").repeated(33);
        }
        xml += QByteArrayLiteral("</toolbar>");
    }
    xml += QByteArrayLiteral("</toolbars>");
    QVERIFY(writeFile(path, xml));
    QVERIFY(!QFile::exists(path + QStringLiteral(".bak")));
    QString error;
    const QList<fc::ToolbarDef> loaded = fc::ToolbarDefinitions::loadFromFile(path, &error);
    QVERIFY(loaded.isEmpty());
    QVERIFY(!error.isEmpty());
    QCOMPARE(readFile(path), xml);
}

void ToolbarFormatsTest::clipboardCountsAllNodesIncludingSubmenus()
{
    fc::ToolbarButtonDef boundary = submenuWithChildren(0);
    boundary.children.append(submenuWithChildren(4094));
    QCOMPARE(treeSize(boundary), 4096);
    const QJsonObject minimal = minimalButtonJson(boundary);
    const QByteArray compact = QJsonDocument(clipboardEnvelope(minimal)).toJson(QJsonDocument::Compact);
    QVERIFY(compact.size() < 1024 * 1024);
    QString error;
    fc::ToolbarButtonDef decoded;
    QVERIFY2(fc::toolbarButtonFromJson(minimal, &decoded, &error), qPrintable(error));
    QCOMPARE(treeSize(decoded), 4096);
    QVERIFY2(fc::deserializeToolbarButton(compact, &decoded, &error), qPrintable(error));
    QCOMPARE(treeSize(decoded), 4096);

    // Full serialization writes all optional fields, so 4096 nodes exceed the
    // byte cap. The object APIs test the exact count boundary independently.
    const QJsonObject full = fc::toolbarButtonToJson(boundary);
    QVERIFY(!full.isEmpty());
    QVERIFY(QJsonDocument(clipboardEnvelope(full)).toJson(QJsonDocument::Indented).size() > 1024 * 1024);
    QVERIFY(fc::serializeToolbarButton(boundary).isEmpty());

    fc::ToolbarButtonDef small = submenuWithChildren(0);
    small.children.append(submenuWithChildren(8));
    const QByteArray encoded = fc::serializeToolbarButton(small);
    QVERIFY(!encoded.isEmpty());
    QVERIFY2(fc::deserializeToolbarButton(encoded, &decoded, &error), qPrintable(error));
    QCOMPARE(treeSize(decoded), treeSize(small));

    fc::ToolbarButtonDef nestedOverLimit = boundary;
    nestedOverLimit.children.first().children.append(separatorButton());
    // Both a wide root and nested submenus must count the root as one node.
    for (const fc::ToolbarButtonDef& oversized : {submenuWithChildren(4096), nestedOverLimit}) {
        QCOMPARE(treeSize(oversized), 4097);
        const QJsonObject object = minimalButtonJson(oversized);
        const QByteArray bytes = QJsonDocument(clipboardEnvelope(object)).toJson(QJsonDocument::Compact);
        QVERIFY(bytes.size() < 1024 * 1024);
        QVERIFY(fc::toolbarButtonToJson(oversized).isEmpty());
        QVERIFY(fc::serializeToolbarButton(oversized).isEmpty());
        decoded.uid = QStringLiteral("preserved");
        QVERIFY(!fc::toolbarButtonFromJson(object, &decoded, &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(decoded.uid, QStringLiteral("preserved"));
        QVERIFY(!fc::deserializeToolbarButton(bytes, &decoded, &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(decoded.uid, QStringLiteral("preserved"));
    }
}

void ToolbarFormatsTest::clipboardDepthBoundaryIsSymmetric()
{
    const fc::ToolbarButtonDef boundary = buttonChain(32);
    const QByteArray encoded = fc::serializeToolbarButton(boundary);
    QVERIFY(!encoded.isEmpty());
    fc::ToolbarButtonDef decoded;
    QString error;
    QVERIFY2(fc::deserializeToolbarButton(encoded, &decoded, &error), qPrintable(error));
    QCOMPARE(treeSize(decoded), 33);

    const fc::ToolbarButtonDef oversized = buttonChain(33);
    const QByteArray bytes = QJsonDocument(clipboardEnvelope(minimalButtonJson(oversized)))
                                 .toJson(QJsonDocument::Compact);
    QVERIFY(bytes.size() < 1024 * 1024);
    QVERIFY(fc::serializeToolbarButton(oversized).isEmpty());
    QVERIFY(!fc::deserializeToolbarButton(bytes, &decoded, &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(treeSize(decoded), 33);
}

QTEST_GUILESS_MAIN(ToolbarFormatsTest)
#include "tst_toolbarformats.moc"
