#include "ViewerLex.h"
#include "fcui/ViewerWindow.h"

#include <ILexer.h>
#include <Lexilla.h>

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <QThreadPool>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <ctime>
#endif

namespace {

double processCpuMs()
{
#ifdef Q_OS_WIN
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
        return -1.0;
    const auto ticks = [](FILETIME time) {
        return (static_cast<quint64>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
    };
    return static_cast<double>(ticks(kernel) + ticks(user)) / 10000.0;
#else
    const auto ticks = std::clock();
    return ticks == std::clock_t(-1) ? -1.0 : 1000.0 * static_cast<double>(ticks) / CLOCKS_PER_SEC;
#endif
}

bool writeFile(const QString& path, const QByteArray& data)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

bool highlightedAtStart(const QTextBlock& block)
{
    if (!block.isValid() || !block.layout())
        return false;
    const auto formats = block.layout()->formats();
    for (const auto& range : formats)
    {
        if (range.start == 0 && range.length > 0 && range.format.foreground().style() != Qt::NoBrush)
            return true;
    }
    return false;
}

bool settleViewer()
{
    // Allow the 24 ms debounce and any trailing check queued by the watcher to run.
    auto* pool = QThreadPool::globalInstance();
    for (int pass = 0; pass < 2; ++pass)
    {
        QTest::qWait(60);
        if (!pool->waitForDone(5000))
            return false;
        QCoreApplication::processEvents();
    }
    return pool->activeThreadCount() == 0;
}

class PaintProbe final : public QObject
{
public:
    PaintProbe(QPlainTextEdit* editor, int blocks, const QElapsedTimer& timer)
        : m_document(editor->document()), m_blocks(blocks), m_timer(timer)
    {
        editor->viewport()->installEventFilter(this);
    }

    qint64 textMs = -1;
    qint64 highlightMs = -1;

private:
    bool eventFilter(QObject*, QEvent* event) override
    {
        // Timestamp entry into the viewport paint event, before pixels are presented.
        if (event->type() == QEvent::Paint && m_document->blockCount() == m_blocks)
        {
            const auto elapsed = m_timer.elapsed();
            if (textMs < 0)
                textMs = elapsed;
            if (highlightMs < 0 && highlightedAtStart(m_document->firstBlock()))
                highlightMs = elapsed;
        }
        return false;
    }

    QTextDocument* m_document;
    int m_blocks;
    const QElapsedTimer& m_timer;
};

} // namespace

class ViewerSyntaxTest : public QObject
{
    Q_OBJECT

private slots:
    void allLexers_data();
    void allLexers();
    void lexillaExamples();
    void commentRoles_data();
    void commentRoles();
    void languageProfiles();
    void utf16MultilineComment();
    void visibleHighlightingAndPathChange();
    void scrollLargeDocument();
    void viewerBenchmark_data();
    void viewerBenchmark();
};

void ViewerSyntaxTest::allLexers_data()
{
    QTest::addColumn<QByteArray>("name");
    QStringList names = fcsyntax::lexerNames();
    QCOMPARE(names.size(), 139);
    QCOMPARE(names.removeDuplicates(), 0);
    for (const QString& entry : names)
    {
        const QByteArray name = entry.toUtf8();
        QVERIFY(!name.isEmpty());
        QTest::newRow(name.constData()) << name;
    }
}

void ViewerSyntaxTest::allLexers()
{
    QFETCH(QByteArray, name);
    auto* lexer = CreateLexer(name.constData());
    QVERIFY(lexer);
    lexer->Release();
    const auto profile = fcsyntax::profileFor(QStringLiteral("forced.cpp"), {}, name);
    QCOMPARE(profile.lexer, name);
    const QString text = QStringLiteral("hello = 42\n");
    const auto spans = fcsyntax::lex(text, profile);
    for (const auto& span : spans)
    {
        QVERIFY(span.start >= 0);
        QVERIFY(span.length > 0);
        QVERIFY(span.length <= text.size() - span.start);
    }
}

void ViewerSyntaxTest::lexillaExamples()
{
    const QString path = qEnvironmentVariable("FC_LEXILLA_EXAMPLES");
    if (path.isEmpty())
        return;
    const QDir root(path);
    QVERIFY2(root.exists(), qPrintable(path));

    QStringList required{QStringLiteral("json/AllStyles.json"), QStringLiteral("lua/AllStyles.lua"),
                         QStringLiteral("vhdl/x.vhd")};
    QStringList missing;
    QStringList uncolored;
    QStringList uncoloredModules;
    int modules = 0;
    int colored = 0;
    const auto names = fcsyntax::lexerNames();
    for (const QString& name : names)
    {
        if (name == QStringLiteral("indent") || name == QStringLiteral("null"))
            continue;
        ++modules;
        QString folder = name.toLower();
        if (folder == QStringLiteral("abl") && !root.exists(folder))
            folder = QStringLiteral("progress");
        else if (folder == QStringLiteral("progress") && !root.exists(folder))
            folder = QStringLiteral("abl");
        const QDir dir(root.filePath(folder));
        auto pairs = dir.entryList({QStringLiteral("*.styled")}, QDir::Files, QDir::Name);
        // Always try the mandatory sample before stopping at the first success.
        for (qsizetype i = 0; i < pairs.size(); ++i)
        {
            if (required.contains(folder + u'/' + pairs.at(i).chopped(7)))
            {
                pairs.move(i, 0);
                break;
            }
        }
        int attempts = 0;
        bool moduleColored = false;
        for (const QString& pair : pairs)
        {
            const QString fileName = pair.chopped(7); // Strip .styled to read the original source.
            QFile file(dir.filePath(fileName));
            if (!file.open(QIODevice::ReadOnly))
                continue;
            ++attempts;
            const QString sample = folder + u'/' + fileName;
            const QString text = QString::fromUtf8(file.read(64 * 1024));
            const auto profile = fcsyntax::profileFor(fileName, text.section(u'\n', 0, 0), name.toUtf8());
            if (!fcsyntax::lex(text, profile).isEmpty())
            {
                required.removeAll(sample);
                ++colored;
                moduleColored = true;
                break;
            }
            uncolored.append(sample);
            if (attempts == 3)
                break;
        }
        if (!attempts)
            missing.append(name);
        else if (!moduleColored)
            uncoloredModules.append(name);
    }
    qInfo() << "Lexilla modules with colors" << colored << "of" << modules;
    qInfo() << "No readable example pairs" << missing;
    qInfo() << "Samples without colors" << uncolored;
    qInfo() << "Modules without colors" << uncoloredModules;
    QStringList failures = required + uncoloredModules;
    QVERIFY2(failures.isEmpty(), qPrintable(QStringLiteral("Missing or uncolored: ") + failures.join(QStringLiteral(", "))));
}

void ViewerSyntaxTest::commentRoles_data()
{
    QTest::addColumn<QString>("path");
    QTest::addColumn<QString>("text");
    QTest::newRow("lua") << QStringLiteral("test.lua") << QStringLiteral("--comment");
    QTest::newRow("erlang") << QStringLiteral("test.erl") << QStringLiteral("%comment");
    QTest::newRow("fortran") << QStringLiteral("test.f90") << QStringLiteral("!comment");
    QTest::newRow("vhdl") << QStringLiteral("test.vhd") << QStringLiteral("--comment");
}

void ViewerSyntaxTest::commentRoles()
{
    QFETCH(QString, path);
    QFETCH(QString, text);
    const auto spans = fcsyntax::lex(text + u'\n', fcsyntax::profileFor(path));
    QVERIFY(!spans.isEmpty());
    QCOMPARE(spans.first().role, fcsyntax::Role::Comment);
    QCOMPARE(spans.first().start, 0);
    QCOMPARE(spans.first().length, text.size());
}

void ViewerSyntaxTest::languageProfiles()
{
    const auto dialects = fcsyntax::dialects();
    QVERIFY(!dialects.isEmpty());
    const auto names = fcsyntax::lexerNames();
    for (const auto& [title, key] : dialects)
    {
        QVERIFY2(key.startsWith('@') && key.size() > 1, qPrintable(title));
        const auto profile = fcsyntax::profileFor({}, {}, key);
        QVERIFY2(!profile.lexer.isEmpty() && names.contains(QString::fromUtf8(profile.lexer)), qPrintable(title));
    }

    QCOMPARE(fcsyntax::profileFor(QStringLiteral("main.cpp")).lexer, QByteArray("cpp"));
    QCOMPARE(fcsyntax::profileFor(QStringLiteral("script.py")).lexer, QByteArray("python"));
    QCOMPARE(fcsyntax::profileFor(QStringLiteral("page.html")).lexer, QByteArray("hypertext"));
    QCOMPARE(fcsyntax::profileFor(QStringLiteral("style.css")).lexer, QByteArray("css"));
    QCOMPARE(fcsyntax::profileFor(QStringLiteral("data.json")).lexer, QByteArray("json"));
    QCOMPARE(fcsyntax::profileFor(QStringLiteral("query.sql")).lexer, QByteArray("sql"));
    const auto unknown = fcsyntax::profileFor(QStringLiteral("notes.fcunknown"));
    QVERIFY(unknown.lexer.isEmpty());
    QVERIFY(fcsyntax::lex(QStringLiteral("return 42;"), unknown).isEmpty());
}

void ViewerSyntaxTest::utf16MultilineComment()
{
    const QString text = QStringLiteral("/* \U0001F642\n\u043F\u0440\u0438\u0432\u0435\u0442 */ return 42;");
    const auto spans = fcsyntax::lex(text, fcsyntax::profileFor(QStringLiteral("sample.cpp")));
    const auto roleAt = [&spans](qsizetype position) {
        for (const auto& span : spans)
        {
            if (span.start <= position && position < span.start + span.length)
                return span.role;
        }
        return fcsyntax::Role::Plain;
    };
    QCOMPARE(roleAt(3), fcsyntax::Role::Comment);
    QCOMPARE(roleAt(4), fcsyntax::Role::Comment);
    QCOMPARE(roleAt(text.indexOf(u'\n') + 1), fcsyntax::Role::Comment);
    const qsizetype keyword = text.indexOf(QStringLiteral("return"));
    QCOMPARE(roleAt(keyword - 2), fcsyntax::Role::Comment);
    QCOMPARE(roleAt(keyword - 1), fcsyntax::Role::Plain);
    QCOMPARE(roleAt(keyword), fcsyntax::Role::Keyword);
    QCOMPARE(roleAt(keyword + 5), fcsyntax::Role::Keyword);
    QCOMPARE(roleAt(keyword + 6), fcsyntax::Role::Plain);
}

void ViewerSyntaxTest::visibleHighlightingAndPathChange()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString source = temp.filePath(QStringLiteral("sample.cpp"));
    const QString plain = temp.filePath(QStringLiteral("notes.fcunknown"));
    QVERIFY(writeFile(source, QByteArray("return 42;")));
    QVERIFY(writeFile(plain, QByteArray("return 17;")));

    fc::ViewerWindow viewer(source);
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));
    auto* stack = viewer.findChild<QStackedWidget*>();
    QVERIFY(stack);
    auto* editor = qobject_cast<QPlainTextEdit*>(stack->widget(0));
    QVERIFY(editor);
    QTRY_VERIFY(editor->isVisible() && editor->toPlainText() == QStringLiteral("return 42;"));
    QTRY_VERIFY(highlightedAtStart(editor->document()->firstBlock()));
    QVERIFY(!editor->document()->isModified());

    viewer.setPath(plain);
    QTRY_COMPARE(editor->toPlainText(), QStringLiteral("return 17;"));
    QVERIFY(settleViewer());
    QCOMPARE(editor->toPlainText(), QStringLiteral("return 17;"));
    const auto* layout = editor->document()->firstBlock().layout();
    QVERIFY(layout && layout->formats().isEmpty());
    QVERIFY(!editor->document()->isModified());

    viewer.setPath(source);
    QTRY_COMPARE(editor->toPlainText(), QStringLiteral("return 42;"));
    QTRY_VERIFY(highlightedAtStart(editor->document()->firstBlock()));
    QVERIFY(!editor->document()->isModified());

    const QString minified = temp.filePath(QStringLiteral("minified.json"));
    const QString prefix = QStringLiteral("{\"id\":1,\"short\":\"abc\",\"data\":\"");
    const QString json = prefix + QString(25000, u'7') + QStringLiteral("\"}");
    QVERIFY(writeFile(minified, json.toUtf8()));
    viewer.setPath(minified);
    QTRY_COMPARE(editor->toPlainText(), json);
    editor->setLineWrapMode(QPlainTextEdit::NoWrap);
    const auto colorAt = [editor](qsizetype position) -> QColor {
        const auto* layout = editor->document()->firstBlock().layout();
        if (!layout)
            return {};
        const auto formats = layout->formats();
        for (const auto& range : formats)
        {
            if (range.start <= position && position < range.start + range.length
                && range.format.foreground().style() != Qt::NoBrush)
                return range.format.foreground().color();
        }
        return {};
    };
    const auto shortPos = prefix.indexOf(QStringLiteral("abc"));
    const auto numberPos = prefix.indexOf(u'1');
    QTRY_VERIFY(colorAt(shortPos).isValid() && colorAt(numberPos).isValid());
    const QColor stringColor = colorAt(shortPos);
    QVERIFY(stringColor != colorAt(numberPos));

    // Only the current slice may retain formats after a horizontal scroll.
    auto* horizontal = editor->horizontalScrollBar();
    QTRY_VERIFY(horizontal->maximum() > 0);
    horizontal->setValue(horizontal->maximum() / 2);
    QTRY_COMPARE(colorAt(prefix.size() + 12500), stringColor);
    horizontal->setValue(horizontal->maximum());
    QTRY_COMPARE(colorAt(json.size() - 3), stringColor);
    QCOMPARE(editor->toPlainText(), json);
    QVERIFY(!editor->document()->isModified());
}

void ViewerSyntaxTest::scrollLargeDocument()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("large.cpp"));
    const QByteArray content = QByteArray("// line\n").repeated(20000) + "return 42;";
    QVERIFY(writeFile(path, content));

    fc::ViewerWindow viewer(path);
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));
    auto* stack = viewer.findChild<QStackedWidget*>();
    QVERIFY(stack);
    auto* editor = qobject_cast<QPlainTextEdit*>(stack->widget(0));
    QVERIFY(editor);
    QTRY_COMPARE(editor->blockCount(), 20001);
    QTRY_VERIFY(highlightedAtStart(editor->document()->firstBlock()));
    auto* scroll = editor->verticalScrollBar();
    QTRY_VERIFY(scroll->maximum() > 0);
    scroll->setValue(scroll->maximum());
    QTRY_VERIFY(scroll->value() > 0);
    QTRY_VERIFY(highlightedAtStart(editor->document()->lastBlock()));
    QVERIFY(!editor->document()->isModified());
}

void ViewerSyntaxTest::viewerBenchmark_data()
{
    QTest::addColumn<bool>("highlight");
    QTest::newRow("plain") << false;
    QTest::newRow("cpp") << true;
}

void ViewerSyntaxTest::viewerBenchmark()
{
    if (qgetenv("FC_VIEWER_BENCH") != "1")
        return;
    QFETCH(bool, highlight);
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(highlight ? QStringLiteral("sample.cpp") : QStringLiteral("sample.txt"));
    const QByteArray line("return value * 2 + 1; // compute the next value\n");
    const int lines = static_cast<int>((1024 * 1024) / line.size());
    QVERIFY(writeFile(path, line.repeated(lines)));

    QElapsedTimer timer;
    timer.start();
    fc::ViewerWindow viewer(path);
    auto* stack = viewer.findChild<QStackedWidget*>();
    QVERIFY(stack);
    auto* editor = qobject_cast<QPlainTextEdit*>(stack->widget(0));
    QVERIFY(editor);
    PaintProbe probe(editor, lines + 1, timer);
    viewer.show();
    QVERIFY(QTest::qWaitFor([&] { return probe.textMs >= 0 && (!highlight || probe.highlightMs >= 0); }, 30000));
    // Let the 180 ms fold debounce start its worker before settleViewer checks
    // the pool; otherwise the fold task can start after that check.
    QTest::qWait(250);
    QVERIFY(settleViewer());
    editor->viewport()->removeEventFilter(&probe);

    // Fold runs after a 180 ms debounce and then on the global thread pool.
    // Let both finish before sampling so fold work is not counted as idle CPU.
    QTest::qWait(250);
    QVERIFY(QThreadPool::globalInstance()->waitForDone(30000));
    QCoreApplication::processEvents();

    const double before = processCpuMs();
    QTest::qWait(500);
    const double after = processCpuMs();
    if (!highlight)
        QVERIFY(!highlightedAtStart(editor->document()->firstBlock()));
    const QString cpuMs = before < 0 || after < 0 ? QStringLiteral("n/a") : QString::number(after - before, 'f', 3);
    const QString highlightMs = highlight ? QString::number(probe.highlightMs) : QStringLiteral("n/a");
    qInfo("viewerBenchmark:%s bytes=%lld text_paint_begin_ms=%lld highlight_paint_begin_ms=%s idle_cpu_ms_500ms=%s",
          QTest::currentDataTag(), static_cast<long long>(line.size() * lines), static_cast<long long>(probe.textMs),
          qPrintable(highlightMs), qPrintable(cpuMs));
}

QTEST_MAIN(ViewerSyntaxTest)
#include "tst_viewersyntax.moc"
