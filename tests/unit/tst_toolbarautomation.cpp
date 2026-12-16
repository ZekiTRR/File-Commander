#include "fcui/LuaScriptEngine.h"
#include "fcui/PlaceholderExpander.h"

#include <QApplication>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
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

class ScopedEnvironmentVariable final
{
public:
    explicit ScopedEnvironmentVariable(QByteArray name)
        : name_(name), wasSet_(qEnvironmentVariableIsSet(name_.constData())), value_(qgetenv(name_.constData()))
    {
    }

    ~ScopedEnvironmentVariable()
    {
        if (wasSet_)
            qputenv(name_.constData(), value_);
        else
            qunsetenv(name_.constData());
    }

    bool set(const QByteArray& value) { return qputenv(name_.constData(), value); }

private:
    QByteArray name_;
    bool wasSet_;
    QByteArray value_;
};

fc::placeholders::Context placeholderContext(const QString& root)
{
    fc::placeholders::Context context;
    context.activeDirectory = QDir::toNativeSeparators(root + QStringLiteral("/source"));
    context.otherDirectory = QDir::toNativeSeparators(root + QStringLiteral("/destination"));
    context.selectedPaths = {context.activeDirectory + QDir::separator() + QStringLiteral("one file.txt"),
                             context.activeDirectory + QDir::separator() + QStringLiteral("two.log")};
    context.cursorPath = context.selectedPaths.first();
    return context;
}

QString expectedHash(const QByteArray& data, QCryptographicHash::Algorithm algorithm)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, algorithm).toHex());
}

} // namespace

class ToolbarAutomationTest final : public QObject
{
    Q_OBJECT

private slots:
    void previewPlansAliasesLoopsAndDirectivesWithoutLaunching();
    void previewPlanningRegressionCasesPreserveLoopAndArgumentSemantics();
    void dryRunFileListUsesStableMarkerAndDoesNotCreateFiles();
    void inlineAndFileScriptsReceiveContextAndArguments();
    void inlineHashScenarioUsesClipboardAndNotification();
    void batchMarkdownScenarioWritesDestinationAndClosesProgress();
    void folderMoveScenarioHandlesUnicodeAndRefusesOverwrite();
    void progressCancellationIsObservableToLua();
};

void ToolbarAutomationTest::previewPlansAliasesLoopsAndDirectivesWithoutLaunching()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const auto context = placeholderContext(temp.path());
    using namespace fc::placeholders;

    LaunchOptions options;
    options.loopMode = LoopMode::Auto;
    options.directives = {QStringLiteral("nodeselect")};
    const PreviewResult automatic = previewLaunch(QStringLiteral("do-not-run-sentinel"),
        {QStringLiteral("--path"), QStringLiteral("{filepath}")}, options, context);
    QCOMPARE(automatic.invocationCount, 2);
    QCOMPARE(automatic.invocations.size(), 2);
    QCOMPARE(automatic.invocations.at(0).command, QStringLiteral("do-not-run-sentinel"));
    QCOMPARE(automatic.invocations.at(0).arguments.at(1), context.selectedPaths.at(0));
    QCOMPARE(automatic.invocations.at(1).arguments.at(1), context.selectedPaths.at(1));
    QVERIFY(automatic.preserveSelection);
    QVERIFY(automatic.error.isEmpty());

    QCOMPARE(expand(QStringLiteral("{filepath}"), context, true).text, context.selectedPaths.first());
    QCOMPARE(expand(QStringLiteral("{file}"), context, true).text, QStringLiteral("one file.txt"));
    QCOMPARE(expand(QStringLiteral("{file|noext}"), context, true).text, QStringLiteral("one file"));
    QCOMPARE(expand(QStringLiteral("{ext}"), context, true).text, QStringLiteral("txt"));
    QCOMPARE(expand(QStringLiteral("{sourcepath}"), context, true).text,
             context.activeDirectory + QDir::separator());
    QCOMPARE(expand(QStringLiteral("{destpath}"), context, true).text,
             context.otherDirectory + QDir::separator());
    const QString allPaths = expand(QStringLiteral("{allfilepath}"), context, true).text;
    QVERIFY(allPaths.contains(context.selectedPaths.first()));
    QVERIFY(allPaths.contains(context.selectedPaths.last()));

    options.loopMode = LoopMode::Once;
    const PreviewResult once = previewLaunch(QStringLiteral("do-not-run-sentinel"),
        {QStringLiteral("one scalar argument with spaces"), QStringLiteral("{allfilepath}")}, options, context);
    QCOMPARE(once.invocationCount, 1);
    QCOMPARE(once.invocations.first().arguments.size(), 2);
    QCOMPARE(once.invocations.first().arguments.first(), QStringLiteral("one scalar argument with spaces"));
    QVERIFY(once.invocations.first().arguments.last().contains(context.selectedPaths.first()));
    QVERIFY(once.invocations.first().arguments.last().contains(context.selectedPaths.last()));

    options.loopMode = LoopMode::Auto;
    const PreviewResult autoBatch = previewLaunch(QStringLiteral("do-not-run-sentinel"),
        {QStringLiteral("{allfilepath}")}, options, context);
    QCOMPARE(autoBatch.invocationCount, 1);

    options.loopMode = LoopMode::PerFile;
    const PreviewResult forcedPerFile = previewLaunch(QStringLiteral("do-not-run-sentinel"),
        {QStringLiteral("plain argument")}, options, context);
    QCOMPARE(forcedPerFile.invocationCount, 2);

    options.loopMode = LoopMode::Once;
    const PreviewResult textOverridesStored = previewLaunch(QStringLiteral("@perfile do-not-run-sentinel"),
        {QStringLiteral("@once {filepath}")}, options, context);
    // The last textual loop directive wins; command-level @perfile follows option and
    // argument-level @once follows it, so the final plan is a single launch.
    QCOMPARE(textOverridesStored.invocationCount, 1);
    QVERIFY(!textOverridesStored.invocations.first().command.contains(QStringLiteral("@perfile")));
    QCOMPARE(textOverridesStored.invocations.first().arguments.first(), context.selectedPaths.first());

    Context emptyContext;
    options.loopMode = LoopMode::PerFile;
    const PreviewResult noFiles = previewLaunch(QStringLiteral("do-not-run-sentinel"), {QStringLiteral("plain")},
                                                 options, emptyContext);
    QCOMPARE(noFiles.invocationCount, 0);
}

void ToolbarAutomationTest::previewPlanningRegressionCasesPreserveLoopAndArgumentSemantics()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const auto context = placeholderContext(temp.path());
    using namespace fc::placeholders;

    LaunchOptions options;
    options.loopMode = LoopMode::Auto;
    const PreviewResult singleAndBatch = previewLaunch(QStringLiteral("do-not-run-sentinel"),
        {QStringLiteral("%f"), QStringLiteral("%n")}, options, context);
    QCOMPARE(singleAndBatch.invocationCount, 1);
    QCOMPARE(singleAndBatch.invocations.first().arguments.size(), 2);
    QCOMPARE(singleAndBatch.invocations.first().arguments.at(0), context.selectedPaths.first());
    QCOMPARE(singleAndBatch.invocations.first().arguments.at(1),
             QStringLiteral("\"%1\" \"%2\"").arg(context.selectedPaths.at(0), context.selectedPaths.at(1)));

    const PreviewResult itemAndEnvironment = previewLaunch(QStringLiteral("do-not-run-sentinel"),
        {QStringLiteral("%f"), QStringLiteral("%NUMBER_OF_PROCESSORS%")}, options, context);
    QCOMPARE(itemAndEnvironment.invocationCount, 2);
    for (qsizetype i = 0; i < itemAndEnvironment.invocations.size(); ++i)
    {
        const auto& invocation = itemAndEnvironment.invocations.at(i);
        QCOMPARE(invocation.arguments.size(), 2);
        QCOMPARE(invocation.arguments.at(0), context.selectedPaths.at(i));
        QCOMPARE(invocation.arguments.at(1), QStringLiteral("<env:NUMBER_OF_PROCESSORS>"));
    }

    const PreviewResult salamanderSingleAndBatch = previewLaunch(QStringLiteral("do-not-run-sentinel"),
        {QStringLiteral("$(Name)"), QStringLiteral("$(ListOfSelectedFullNames)")}, options, context);
    QCOMPARE(salamanderSingleAndBatch.invocationCount, 1);
    QCOMPARE(salamanderSingleAndBatch.invocations.first().arguments.size(), 2);
    QCOMPARE(salamanderSingleAndBatch.invocations.first().arguments.at(0), QStringLiteral("one file.txt"));
    QCOMPARE(salamanderSingleAndBatch.invocations.first().arguments.at(1),
             QStringLiteral("\"%1\" %2").arg(context.selectedPaths.at(0), context.selectedPaths.at(1)));

    options.loopMode = LoopMode::PerFile;
    const PreviewResult explicitPerFileBatch = previewLaunch(QStringLiteral("do-not-run-sentinel"),
        {QStringLiteral("%n")}, options, context);
    QCOMPARE(explicitPerFileBatch.invocationCount, 2);
    QCOMPARE(explicitPerFileBatch.invocations.at(0).arguments,
             (QStringList{QStringLiteral("\"%1\"").arg(context.selectedPaths.at(0))}));
    QCOMPARE(explicitPerFileBatch.invocations.at(1).arguments,
             (QStringList{QStringLiteral("\"%1\"").arg(context.selectedPaths.at(1))}));

    options.loopMode = LoopMode::Once;
    options.directives.clear();
    const PreviewResult textualPerFileOverridesOnce = previewLaunch(QStringLiteral("do-not-run-sentinel"),
        {QStringLiteral("@perfile %f")}, options, context);
    QCOMPARE(textualPerFileOverridesOnce.invocationCount, 2);
    options.loopMode = LoopMode::PerFile;
    const PreviewResult textualOnceOverridesPerFile = previewLaunch(QStringLiteral("@once do-not-run-sentinel"),
        {QStringLiteral("%f")}, options, context);
    QCOMPARE(textualOnceOverridesPerFile.invocationCount, 1);

    options.loopMode = LoopMode::PerFile;
    const PreviewResult lastTextualOnceWins = previewLaunch(QStringLiteral("@perfile do-not-run-sentinel"),
        {QStringLiteral("@once %f")}, options, context);
    QCOMPARE(lastTextualOnceWins.invocationCount, 1);
    options.loopMode = LoopMode::Once;
    const PreviewResult lastTextualPerFileWins = previewLaunch(QStringLiteral("@once do-not-run-sentinel"),
        {QStringLiteral("@perfile %f")}, options, context);
    QCOMPARE(lastTextualPerFileWins.invocationCount, 2);

    options.loopMode = LoopMode::Auto;
    const QStringList argumentTemplates{QStringLiteral("one argument with spaces"), QString{}, QStringLiteral("trailing\\")};
    const PreviewResult argumentBoundaries = previewLaunch(QStringLiteral("do-not-run-sentinel"),
        argumentTemplates, options, context);
    QCOMPARE(argumentBoundaries.invocationCount, 1);
    QCOMPARE(argumentBoundaries.invocations.first().arguments, argumentTemplates);
}

void ToolbarAutomationTest::dryRunFileListUsesStableMarkerAndDoesNotCreateFiles()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const auto context = placeholderContext(temp.path());
    const auto first = fc::placeholders::expand(QStringLiteral("{filelist}"), context, true);
    const auto second = fc::placeholders::expand(QStringLiteral("{filelist}"), context, true);
    QCOMPARE(first.text, second.text);
    QVERIFY(first.text.startsWith(QStringLiteral("<fc-list-")));
    QVERIFY(first.tempFiles.isEmpty());

    const auto names = fc::placeholders::expand(QStringLiteral("{filelist|name}"), context, true);
    QVERIFY(names.text.startsWith(QStringLiteral("<fc-list-F")));
    QVERIFY(names.text.contains(QStringLiteral("-utf8")));
    QVERIFY(names.tempFiles.isEmpty());

    ScopedEnvironmentVariable tempEnvironment("TEMP");
    ScopedEnvironmentVariable tmpEnvironment("TMP");
    ScopedEnvironmentVariable tmpdirEnvironment("TMPDIR");
    const QByteArray tempPath = QDir::toNativeSeparators(temp.path()).toLocal8Bit();
    QVERIFY(tempEnvironment.set(tempPath));
    QVERIFY(tmpEnvironment.set(tempPath));
    QVERIFY(tmpdirEnvironment.set(tempPath));
    const QStringList filesBeforePreview = QDir(QDir::tempPath()).entryList(
        QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
    const fc::placeholders::PreviewResult preview = fc::placeholders::previewLaunch(QStringLiteral("do-not-run-sentinel"),
        {QStringLiteral("{filelist}"), QStringLiteral("argument remains one value")},
        fc::placeholders::LaunchOptions{}, context);
    QCOMPARE(preview.invocationCount, 1);
    QCOMPARE(preview.invocations.first().arguments.size(), 2);
    const QString listArgument = preview.invocations.first().arguments.first();
    QVERIFY(listArgument.startsWith(QStringLiteral("<fc-list-L")));
    QVERIFY(listArgument.endsWith(u'>'));
    QVERIFY(!listArgument.startsWith(u'"'));
    QVERIFY(!listArgument.endsWith(u'"'));
    QCOMPARE(preview.invocations.first().arguments.last(), QStringLiteral("argument remains one value"));
    QCOMPARE(QDir(QDir::tempPath()).entryList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name), filesBeforePreview);
}

void ToolbarAutomationTest::inlineAndFileScriptsReceiveContextAndArguments()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = temp.filePath(QStringLiteral("source"));
    const QString destDir = temp.filePath(QStringLiteral("destination"));
    QVERIFY(QDir().mkpath(sourceDir));
    QVERIFY(QDir().mkpath(destDir));
    const QString selectedA = QDir(sourceDir).filePath(QStringLiteral("alpha one.txt"));
    const QString selectedB = QDir(sourceDir).filePath(QStringLiteral("beta.txt"));
    const QString focused = QDir(sourceDir).filePath(QStringLiteral("cursor.txt"));

    QStringList selected;
    QString focusedFile = focused;
    QString notifiedTitle;
    QString notifiedText;
    QStringList selectedViaLua;
    QStringList refreshedPanels;
    bool keepExistingSelection = false;
    fc::lua::ScriptContext context;
    context.panelPath = [sourceDir, destDir](bool active) {
        return QDir::toNativeSeparators(active ? sourceDir : destDir);
    };
    context.selectedFiles = [&selected](bool) { return selected; };
    context.cursorFile = [&focusedFile](bool) { return focusedFile; };
    context.toolbarArguments = QStringLiteral("one arg\ntwo args");
    context.selectFiles = [&selectedViaLua, &keepExistingSelection](const QStringList& paths, bool keepExisting) {
        selectedViaLua = paths;
        keepExistingSelection = keepExisting;
        return true;
    };
    context.refreshPanels = [&refreshedPanels](fc::lua::ScriptPanel panel) {
        if (panel == fc::lua::ScriptPanel::Both)
            refreshedPanels.append(QStringLiteral("both"));
    };
    context.notify = [&notifiedTitle, &notifiedText](const QString& title, const QString& text) {
        notifiedTitle = title;
        notifiedText = text;
    };

    const QString inlineSource = QStringLiteral(
        "local a, b = ...\n"
        "local files = fc.selection()\n"
        "assert(fc.select({'chosen.txt'}, true))\n"
        "fc.refresh('both')\n"
        "fc.ui.notify(a .. '|' .. b, table.concat(files, ';') .. '|' .. tostring(fc.focused()) .. '|' .. "
        "fc.source_path() .. '|' .. fc.dest_path() .. '|' .. fc.args)");
    QString error;
    QVERIFY2(fc::lua::executeInlineScript(inlineSource, QStringLiteral("toolbar:inline"), temp.path(),
        {QStringLiteral("arg A"), QStringLiteral("arg B")}, context, &error), qPrintable(error));
    QCOMPARE(notifiedTitle, QStringLiteral("arg A|arg B"));
    QCOMPARE(selectedViaLua, (QStringList{QDir::toNativeSeparators(QDir(temp.path()).filePath(QStringLiteral("chosen.txt")))}));
    QVERIFY(keepExistingSelection);
    QCOMPARE(refreshedPanels, (QStringList{QStringLiteral("both")}));
    QCOMPARE(notifiedText, focused + QLatin1Char('|') + focused + QLatin1Char('|')
             + QDir::toNativeSeparators(sourceDir) + QDir::separator() + QLatin1Char('|')
             + QDir::toNativeSeparators(destDir) + QDir::separator() + QLatin1Char('|')
             + QStringLiteral("arg A\narg B"));

    selected = {selectedA, selectedB};
    notifiedTitle.clear();
    notifiedText.clear();
    QVERIFY2(fc::lua::executeInlineScript(inlineSource, QStringLiteral("toolbar:inline"), temp.path(),
        {QStringLiteral("first"), QStringLiteral("second")}, context, &error), qPrintable(error));
    QCOMPARE(notifiedTitle, QStringLiteral("first|second"));
    QCOMPARE(selectedViaLua, (QStringList{QDir::toNativeSeparators(QDir(temp.path()).filePath(QStringLiteral("chosen.txt")))}));
    QCOMPARE(refreshedPanels, (QStringList{QStringLiteral("both"), QStringLiteral("both")}));
    QCOMPARE(notifiedText, selectedA + QLatin1Char(';') + selectedB + QLatin1Char('|') + focused + QLatin1Char('|')
             + QDir::toNativeSeparators(sourceDir) + QDir::separator() + QLatin1Char('|')
             + QDir::toNativeSeparators(destDir) + QDir::separator() + QLatin1Char('|')
             + QStringLiteral("first\nsecond"));

    const QString scriptPath = temp.filePath(QStringLiteral("file-script.lua"));
    QVERIFY(writeFile(scriptPath, QByteArrayLiteral("local a, b = ...; fc.ui.notify(a, b .. '|' .. fc.args)")));
    notifiedTitle.clear();
    notifiedText.clear();
    QVERIFY2(fc::lua::executeScript(scriptPath, {QStringLiteral("file arg"), QStringLiteral("another")}, context, &error),
             qPrintable(error));
    QCOMPARE(notifiedTitle, QStringLiteral("file arg"));
    QCOMPARE(notifiedText, QStringLiteral("another|file arg\nanother"));
}

void ToolbarAutomationTest::inlineHashScenarioUsesClipboardAndNotification()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString filePath = temp.filePath(QStringLiteral("résumé.txt"));
    QVERIFY(writeFile(filePath, QByteArrayLiteral("abc")));

    QString notificationTitle;
    QString notificationText;
    fc::lua::ScriptContext context;
    context.cursorFile = [filePath](bool) { return filePath; };
    context.selectedFiles = [](bool) { return QStringList{}; };
    context.panelPath = [path = temp.path()](bool) { return path; };
    context.notify = [&notificationTitle, &notificationText](const QString& title, const QString& text) {
        notificationTitle = title;
        notificationText = text;
    };

    const QString source = QStringLiteral(
        "local file = fc.focused()\n"
        "assert(file and not fc.fs.is_dir(file))\n"
        "local hashes = {}\n"
        "for _, algo in ipairs({'md5', 'sha1', 'sha256', 'sha512', 'crc32'}) do\n"
        "  table.insert(hashes, fc.hash(file, algo))\n"
        "end\n"
        "fc.clipboard.set(hashes[3])\n"
        "fc.ui.notify('SHA256 copied', table.concat(hashes, '|') .. '|' .. fc.clipboard.get())");
    QString error;
    QVERIFY2(fc::lua::executeInlineScript(source, QStringLiteral("toolbar:sha256"), temp.path(), {}, context, &error),
             qPrintable(error));
    const QString expected = expectedHash(QByteArrayLiteral("abc"), QCryptographicHash::Sha256);
    const QString expectedHashes = QStringList{
        expectedHash(QByteArrayLiteral("abc"), QCryptographicHash::Md5),
        expectedHash(QByteArrayLiteral("abc"), QCryptographicHash::Sha1),
        expected,
        expectedHash(QByteArrayLiteral("abc"), QCryptographicHash::Sha512),
        QStringLiteral("352441c2")
    }.join(QLatin1Char('|'));
    QCOMPARE(QGuiApplication::clipboard()->text(), expected);
    QCOMPARE(notificationTitle, QStringLiteral("SHA256 copied"));
    QCOMPARE(notificationText, expectedHashes + QLatin1Char('|') + expected);
}

void ToolbarAutomationTest::batchMarkdownScenarioWritesDestinationAndClosesProgress()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = temp.filePath(QStringLiteral("source"));
    const QString destDir = temp.filePath(QStringLiteral("destination"));
    QVERIFY(QDir().mkpath(sourceDir));
    QVERIFY(QDir().mkpath(destDir));
    const QString first = QDir(sourceDir).filePath(QStringLiteral("первый файл.txt"));
    const QString second = QDir(sourceDir).filePath(QStringLiteral("second.bin"));
    const QByteArray firstBytes = QByteArrayLiteral("first bytes");
    const QByteArray secondBytes = QByteArrayLiteral("second bytes\0x");
    QVERIFY(writeFile(first, firstBytes));
    QVERIFY(writeFile(second, secondBytes));

    QStringList refreshes;
    QStringList steps;
    QString notificationTitle;
    QString notificationText;
    QString progressTitle;
    int progressMaximum = -1;
    bool closed = false;
    auto callbacks = std::make_shared<fc::lua::ProgressCallbacks>();
    callbacks->step = [&steps](const QString& text) { steps.append(text); };
    callbacks->isCanceled = [] { return false; };
    callbacks->close = [&closed] { closed = true; };

    fc::lua::ScriptContext context;
    context.selectedFiles = [=](bool active) { return active ? QStringList{first, second} : QStringList{}; };
    context.cursorFile = [first](bool) { return first; };
    context.panelPath = [sourceDir, destDir](bool active) { return active ? sourceDir : destDir; };
    context.refreshPanels = [&refreshes](fc::lua::ScriptPanel panel) {
        if (panel == fc::lua::ScriptPanel::Dest)
            refreshes.append(QStringLiteral("dest"));
        else if (panel == fc::lua::ScriptPanel::Source)
            refreshes.append(QStringLiteral("source"));
        else
            refreshes.append(QStringLiteral("both"));
    };
    context.notify = [&notificationTitle, &notificationText](const QString& title, const QString& text) {
        notificationTitle = title;
        notificationText = text;
    };
    context.createProgress = [&callbacks, &progressTitle, &progressMaximum](const QString& title, int maximum) {
        progressTitle = title;
        progressMaximum = maximum;
        return callbacks;
    };

    const QString source = QStringLiteral(
        "local files = fc.selection()\n"
        "if #files == 0 then return end\n"
        "local prog = fc.ui.progress('Hashing files', #files)\n"
        "local lines = { '| File | Size (bytes) | SHA256 |', '| :--- | ---: | :--- |' }\n"
        "for _, path in ipairs(files) do\n"
        "  if not fc.fs.is_dir(path) then\n"
        "    if prog:is_canceled() then break end\n"
        "    local name = fc.path.name(path)\n"
        "    local size = fc.fs.size(path)\n"
        "    local hash = fc.hash(path, 'sha256')\n"
        "    table.insert(lines, string.format('| %s | %d | `%s` |', name, size, hash))\n"
        "    prog:step(name)\n"
        "  end\n"
        "end\n"
        "prog:close()\n"
        "local out_file = fc.path.join(fc.dest_path(), 'hashes.md')\n"
        "fc.fs.write_text(out_file, table.concat(lines, '\\n'))\n"
        "fc.refresh('dest')\n"
        "fc.ui.notify('Done', out_file)");

    QString error;
    QVERIFY2(fc::lua::executeInlineScript(source, QStringLiteral("toolbar:hash-report"), temp.path(), {}, context, &error),
             qPrintable(error));

    const QString outputPath = QDir(destDir).filePath(QStringLiteral("hashes.md"));
    const QString report = QString::fromUtf8(readFile(outputPath));
    QVERIFY(report.contains(QStringLiteral("| первый файл.txt | %1 | `%2` |")
        .arg(firstBytes.size()).arg(expectedHash(firstBytes, QCryptographicHash::Sha256))));
    QVERIFY(report.contains(QStringLiteral("| second.bin | %1 | `%2` |")
        .arg(secondBytes.size()).arg(expectedHash(secondBytes, QCryptographicHash::Sha256))));
    QCOMPARE(progressMaximum, 2);
    QCOMPARE(progressTitle, QStringLiteral("Hashing files"));
    QCOMPARE(steps, (QStringList{QStringLiteral("первый файл.txt"), QStringLiteral("second.bin")}));
    QVERIFY(closed);
    QCOMPARE(refreshes, (QStringList{QStringLiteral("dest")}));
    QCOMPARE(notificationTitle, QStringLiteral("Done"));
    QCOMPARE(QFileInfo(notificationText).fileName(), QStringLiteral("hashes.md"));
}

void ToolbarAutomationTest::folderMoveScenarioHandlesUnicodeAndRefusesOverwrite()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = temp.filePath(QStringLiteral("source"));
    QVERIFY(QDir().mkpath(sourceDir));
    const QString first = QDir(sourceDir).filePath(QStringLiteral("résumé final.txt"));
    const QString second = QDir(sourceDir).filePath(QStringLiteral("архив.tar.gz"));
    QVERIFY(writeFile(first, QByteArrayLiteral("first")));
    QVERIFY(writeFile(second, QByteArrayLiteral("second")));

    fc::lua::ScriptContext context;
    context.selectedFiles = [first, second](bool) { return QStringList{first, second}; };
    context.cursorFile = [first](bool) { return first; };
    context.panelPath = [sourceDir](bool) { return sourceDir; };
    QStringList refreshed;
    context.refreshPanels = [&refreshed](fc::lua::ScriptPanel panel) {
        if (panel == fc::lua::ScriptPanel::Source)
            refreshed.append(QStringLiteral("source"));
    };

    const QString source = QStringLiteral(
        "for _, path in ipairs(fc.selection()) do\n"
        "  if not fc.fs.is_dir(path) then\n"
        "    local target_dir = fc.path.join(fc.path.dir(path), fc.path.stem(path))\n"
        "    fc.fs.mkdir(target_dir)\n"
        "    fc.fs.move(path, fc.path.join(target_dir, fc.path.name(path)))\n"
        "  end\n"
        "end\n"
        "fc.refresh('source')");
    QString error;
    QVERIFY2(fc::lua::executeInlineScript(source, QStringLiteral("toolbar:organize"), temp.path(), {}, context, &error),
             qPrintable(error));
    const QString movedFirst = QDir(sourceDir).filePath(QStringLiteral("résumé final/résumé final.txt"));
    const QString movedSecond = QDir(sourceDir).filePath(QStringLiteral("архив.tar/архив.tar.gz"));
    QCOMPARE(readFile(movedFirst), QByteArrayLiteral("first"));
    QCOMPARE(readFile(movedSecond), QByteArrayLiteral("second"));
    QVERIFY(!QFileInfo::exists(first));
    QVERIFY(!QFileInfo::exists(second));
    QCOMPARE(refreshed, (QStringList{QStringLiteral("source")}));

    const QString collisionSource = QDir(sourceDir).filePath(QStringLiteral("collision.txt"));
    const QString collisionTarget = QDir(sourceDir).filePath(QStringLiteral("already-there.txt"));
    QVERIFY(writeFile(collisionSource, QByteArrayLiteral("source remains")));
    QVERIFY(writeFile(collisionTarget, QByteArrayLiteral("target remains")));
    const QString collisionScript = QStringLiteral("fc.fs.move(...)");
    error.clear();
    QVERIFY(!fc::lua::executeInlineScript(collisionScript, QStringLiteral("toolbar:collision"), temp.path(),
        {collisionSource, collisionTarget}, context, &error));
    QVERIFY(error.contains(QStringLiteral("target already exists")));
    QCOMPARE(readFile(collisionSource), QByteArrayLiteral("source remains"));
    QCOMPARE(readFile(collisionTarget), QByteArrayLiteral("target remains"));

    error.clear();
    QVERIFY(!fc::lua::executeInlineScript(QStringLiteral("fc.fs.copy(...)"),
        QStringLiteral("toolbar:copy-collision"), temp.path(), {collisionSource, collisionTarget}, context, &error));
    QVERIFY(error.contains(QStringLiteral("Cannot create")));
    QCOMPARE(readFile(collisionSource), QByteArrayLiteral("source remains"));
    QCOMPARE(readFile(collisionTarget), QByteArrayLiteral("target remains"));
}

void ToolbarAutomationTest::progressCancellationIsObservableToLua()
{
    bool wasClosed = false;
    QStringList steps;
    auto callbacks = std::make_shared<fc::lua::ProgressCallbacks>();
    callbacks->step = [&steps](const QString& text) { steps.append(text); };
    callbacks->isCanceled = [] { return true; };
    callbacks->close = [&wasClosed] { wasClosed = true; };

    fc::lua::ScriptContext context;
    context.createProgress = [&callbacks](const QString&, int maximum) {
        if (maximum != 1)
            return std::shared_ptr<fc::lua::ProgressCallbacks>{};
        return callbacks;
    };
    QString notified;
    context.notify = [&notified](const QString&, const QString& text) { notified = text; };

    const QString source = QStringLiteral(
        "local progress = fc.ui.progress('Cancel test', 1)\n"
        "if progress:is_canceled() then\n"
        "  progress:step('cancel observed')\n"
        "  progress:close()\n"
        "  fc.ui.notify('Status', 'cancelled')\n"
        "end");
    QString error;
    QVERIFY2(fc::lua::executeInlineScript(source, QStringLiteral("toolbar:cancel"), QString(), {}, context, &error),
             qPrintable(error));
    QCOMPARE(steps, (QStringList{QStringLiteral("cancel observed")}));
    QVERIFY(wasClosed);
    QCOMPARE(notified, QStringLiteral("cancelled"));
}

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QApplication app(argc, argv);
    Q_UNUSED(app);
    ToolbarAutomationTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_toolbarautomation.moc"
