#include "ViewerFindBar.h"
#include "ViewerSymbols.h"
#include "ViewerTextEdit.h"
#include "fcui/HexEditorView.h"
#include "fcui/ImageDecodeService.h"
#include "fcui/ViewerWindow.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QFile>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPair>
#include <QPlainTextEdit>
#include <QPoint>
#include <QRect>
#include <QShortcut>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextEdit>
#include <QTextLayout>
#include <QThreadPool>
#include <QToolButton>

namespace {

bool writeFile(const QString& path, const QByteArray& data)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == static_cast<qint64>(data.size());
}

QComboBox* findModeCombo(fc::ViewerWindow& viewer)
{
    for (QComboBox* combo : viewer.findChildren<QComboBox*>())
    {
        if (combo->count() == 6 && combo->findData(0) >= 0 && combo->findData(1) >= 0)
            return combo;
    }
    return nullptr;
}

QAction* findActionByText(QWidget* owner, const QString& text)
{
    for (QAction* action : owner->findChildren<QAction*>())
    {
        if (action->text() == text)
            return action;
    }
    return nullptr;
}

QShortcut* findKeyShortcut(QWidget* owner, const QKeySequence& key)
{
    for (QShortcut* shortcut : owner->findChildren<QShortcut*>())
    {
        if (shortcut->key() == key)
            return shortcut;
    }
    return nullptr;
}

bool hasExtraSelectionAt(const QPlainTextEdit& editor, int position)
{
    for (const QTextEdit::ExtraSelection& selection : editor.extraSelections())
    {
        if (!selection.cursor.isNull() && selection.cursor.hasSelection()
            && selection.cursor.selectionStart() == position)
            return true;
    }
    return false;
}

bool hasAnyFormat(const QTextBlock& block)
{
    if (!block.isValid() || block.layout() == nullptr)
        return false;
    return !block.layout()->formats().isEmpty();
}

bool hasFoldRegion(const fc::ViewerTextEdit& editor, int headerLine, fcsyntax::FoldRegion* region = nullptr)
{
    for (const fcsyntax::FoldRegion& candidate : editor.foldRegions())
    {
        if (candidate.headerLine == headerLine)
        {
            if (region != nullptr)
                *region = candidate;
            return true;
        }
    }
    return false;
}

QPoint characterCenter(fc::ViewerTextEdit& editor, int position)
{
    QTextCursor cursor(editor.document());
    cursor.setPosition(position);
    const QRect rect = editor.cursorRect(cursor);
    const QString text = editor.toPlainText();
    const QChar character = position >= 0 && position < text.size() ? text.at(position) : QChar(u' ');
    const int charWidth = editor.fontMetrics().horizontalAdvance(character);
    return QPoint(rect.left() + qMax(1, charWidth / 2), rect.center().y());
}

void requestContextMenu(fc::ViewerTextEdit* editor, const QPoint& point)
{
    QTest::mouseClick(editor->viewport(), Qt::RightButton, Qt::NoModifier, point);
    if (!QTest::qWaitFor([] { return qobject_cast<QMenu*>(QApplication::activePopupWidget()) != nullptr; }, 1000))
        editor->customContextMenuRequested(point);
}

QMenu* findSymbolMenu(QMenu* menu, const QString& name)
{
    for (QMenu* submenu : menu->findChildren<QMenu*>())
    {
        if (submenu->title().contains(name))
            return submenu;
    }
    return nullptr;
}

QAction* findMenuAction(QMenu* menu, const QString& text)
{
    for (QAction* action : menu->actions())
    {
        if (action->text() == text)
            return action;
    }
    return nullptr;
}

QByteArray utf16Bytes(const QString& text, bool littleEndian)
{
    QByteArray result;
    result.reserve(text.size() * 2);
    for (const QChar character : text)
    {
        const ushort code = character.unicode();
        const char low = static_cast<char>(code & 0xFFu);
        const char high = static_cast<char>((code >> 8) & 0xFFu);
        result.append(littleEndian ? low : high);
        result.append(littleEndian ? high : low);
    }
    return result;
}

bool imagesDiffer(const QImage& left, const QImage& right)
{
    return !left.isNull() && !right.isNull() && left.size() == right.size() && left != right;
}

} // namespace

class ViewerFeaturesTest : public QObject
{
    Q_OBJECT

private slots:
    void imageActionsFollowMode();
    void imageDecodeAdaptiveCacheBudget();
    void lineNumbersActionToggle();
    void foldingCollapseRevealAndHighlight();
    void indentGuidesAndBracketMatching();
    void textFindBarNavigation();
    void hexFindBarModes();
    void symbolAnalysisAndContextMenu();
};

void ViewerFeaturesTest::imageActionsFollowMode()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("sample.png"));
    {
        QImage image(32, 24, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(path, "PNG"));
    }

    fc::ViewerWindow viewer(path);
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));
    auto* stack = viewer.findChild<QStackedWidget*>();
    QVERIFY(stack != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(stack->currentIndex() == 2, 5000);

    QComboBox* modeCombo = findModeCombo(viewer);
    QVERIFY(modeCombo != nullptr);
    QAction* rotateRight = findActionByText(&viewer, QStringLiteral("Rotate Right"));
    QAction* flipHorizontal = findActionByText(&viewer, QStringLiteral("Flip Horizontal"));
    QAction* saveImage = findActionByText(&viewer, QStringLiteral("Save Image"));
    QAction* fitWindow = findActionByText(&viewer, QStringLiteral("Fit to Window"));
    QVERIFY(rotateRight != nullptr);
    QVERIFY(flipHorizontal != nullptr);
    QVERIFY(saveImage != nullptr);
    QVERIFY(fitWindow != nullptr);
    QVERIFY(rotateRight->isVisible());
    QVERIFY(flipHorizontal->isVisible());
    QVERIFY(saveImage->isVisible());
    QVERIFY(fitWindow->isVisible());
    QVERIFY(fitWindow->isEnabled());
    QVERIFY(!rotateRight->isEnabled());
    QVERIFY(!saveImage->isEnabled());

    modeCombo->setCurrentIndex(modeCombo->findData(0));
    QTRY_VERIFY_WITH_TIMEOUT(stack->currentIndex() == 0, 5000);
    QVERIFY(!rotateRight->isVisible());
    QVERIFY(!flipHorizontal->isVisible());
    QVERIFY(!saveImage->isVisible());
    QVERIFY(!fitWindow->isVisible());

    modeCombo->setCurrentIndex(modeCombo->findData(2));
    QTRY_VERIFY_WITH_TIMEOUT(stack->currentIndex() == 2, 5000);
    QVERIFY(rotateRight->isVisible());
    QVERIFY(flipHorizontal->isVisible());
    QVERIFY(saveImage->isVisible());
    QVERIFY(fitWindow->isVisible());
}

void ViewerFeaturesTest::imageDecodeAdaptiveCacheBudget()
{
    fc::ImageDecodeService service;
    QCOMPARE(service.configuredCacheBudgetMb(), 256);
    QCOMPARE(service.effectiveCacheBudgetMb(), 256);

    // A large frame shrinks the budget to a few frames, below the configured
    // cap, while still fitting at least two frames (one frame ~45 MiB here).
    service.setAdaptiveBudgetForImage(QSize(4000, 3000));
    const int largeBudget = service.effectiveCacheBudgetMb();
    const int frameMb = (4000 * 3000 * 4) / (1024 * 1024);
    QVERIFY(largeBudget < 256);
    QVERIFY(largeBudget >= frameMb * 2);
    QVERIFY(largeBudget >= 16);

    // dpr scales logical pixels: 2000x1500 @2x costs the same as 4000x3000.
    service.setAdaptiveBudgetForImage(QSize(2000, 1500), 2.0);
    QCOMPARE(service.effectiveCacheBudgetMb(), largeBudget);

    // Small images never drop below the minimum budget.
    service.setAdaptiveBudgetForImage(QSize(100, 100));
    QCOMPARE(service.effectiveCacheBudgetMb(), 16);

    // Invalid/empty size falls back to the configured limit.
    service.setAdaptiveBudgetForImage(QSize());
    QCOMPARE(service.effectiveCacheBudgetMb(), 256);

    // Changing the configured setting re-clamps the stored adaptive budget.
    service.setAdaptiveBudgetForImage(QSize(4000, 3000));
    service.setCacheBudgetMb(64);
    QCOMPARE(service.configuredCacheBudgetMb(), 64);
    QCOMPARE(service.effectiveCacheBudgetMb(), 64);
    service.setCacheBudgetMb(2048);
    QCOMPARE(service.configuredCacheBudgetMb(), 2048);
    QCOMPARE(service.effectiveCacheBudgetMb(), largeBudget);

    // The existing setting clamp stays 16..2048.
    service.setCacheBudgetMb(1);
    QCOMPARE(service.configuredCacheBudgetMb(), 16);
    QCOMPARE(service.effectiveCacheBudgetMb(), 16);
    service.setCacheBudgetMb(99999);
    QCOMPARE(service.configuredCacheBudgetMb(), 2048);
}

void ViewerFeaturesTest::lineNumbersActionToggle()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("lines.cpp"));
    QVERIFY(writeFile(path, QByteArray("int main() {\n    return 0;\n}\n")));

    fc::ViewerWindow viewer(path);
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));
    auto* text = viewer.findChild<fc::ViewerTextEdit*>();
    auto* stack = viewer.findChild<QStackedWidget*>();
    auto* action = viewer.findChild<QAction*>(QStringLiteral("viewerLineNumbersAction"));
    QVERIFY(text != nullptr);
    QVERIFY(stack != nullptr);
    QVERIFY(action != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(text->toPlainText().contains(QStringLiteral("int main")), 5000);
    QVERIFY(action->isVisible());
    QVERIFY(action->isCheckable());
    QVERIFY(action->isChecked());
    QVERIFY(text->lineNumbersVisible());

    action->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!text->lineNumbersVisible(), 2000);
    QVERIFY(!action->isChecked());
    action->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(text->lineNumbersVisible(), 2000);
    QVERIFY(action->isChecked());

    text->setLineNumbersVisible(false);
    QTRY_VERIFY_WITH_TIMEOUT(!action->isChecked(), 2000);
    text->setLineNumbersVisible(true);
    QTRY_VERIFY_WITH_TIMEOUT(action->isChecked(), 2000);

    QComboBox* modeCombo = findModeCombo(viewer);
    QVERIFY(modeCombo != nullptr);
    modeCombo->setCurrentIndex(modeCombo->findData(2));
    QTRY_VERIFY_WITH_TIMEOUT(stack->currentIndex() == 2, 5000);
    QVERIFY(!action->isVisible());
    modeCombo->setCurrentIndex(modeCombo->findData(0));
    QTRY_VERIFY_WITH_TIMEOUT(stack->currentIndex() == 0, 5000);
    QVERIFY(action->isVisible());
}

void ViewerFeaturesTest::foldingCollapseRevealAndHighlight()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("folding.cpp"));
    const QString content = QStringLiteral(
        "int compute(int value) {\n"
        "    if (value > 0) {\n"
        "        return value + 1;\n"
        "    }\n"
        "    return value;\n"
        "}\n"
        "\n"
        "int after(int x) {\n"
        "    return x * 2;\n"
        "}\n");
    QVERIFY(writeFile(path, content.toUtf8()));

    fc::ViewerWindow viewer(path);
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));
    auto* text = viewer.findChild<fc::ViewerTextEdit*>();
    QVERIFY(text != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(text->toPlainText() == content, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!text->foldRegions().isEmpty(), 5000);
    QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
    QCoreApplication::processEvents();

    fcsyntax::FoldRegion outer;
    fcsyntax::FoldRegion nested;
    QVERIFY(hasFoldRegion(*text, 0, &outer));
    QVERIFY(outer.lastLine >= 4);
    QVERIFY(hasFoldRegion(*text, 1, &nested));
    QVERIFY(nested.lastLine <= outer.lastLine);
    const QString original = text->toPlainText();
    const bool wasModified = text->document()->isModified();

    text->toggleFold(1);
    QVERIFY(text->isLineCollapsed(1));
    QVERIFY(!text->document()->findBlockByNumber(2).isVisible());
    QVERIFY(text->document()->findBlockByNumber(4).isVisible());
    QCOMPARE(text->toPlainText(), original);
    QCOMPARE(text->document()->isModified(), wasModified);
    text->toggleFold(1);
    QVERIFY(!text->isLineCollapsed(1));
    QVERIFY(text->document()->findBlockByNumber(2).isVisible());

    text->toggleFold(0);
    QVERIFY(text->isLineCollapsed(0));
    QVERIFY(!text->document()->findBlockByNumber(1).isVisible());
    QVERIFY(text->document()->findBlockByNumber(outer.lastLine + 2).isVisible());
    text->toggleFold(0);
    QVERIFY(!text->isLineCollapsed(0));
    QVERIFY(text->document()->findBlockByNumber(1).isVisible());

    // A nested fold stays collapsed when the outer region is expanded again.
    text->toggleFold(1);
    text->toggleFold(0);
    text->toggleFold(0);
    QVERIFY(!text->isLineCollapsed(0));
    QVERIFY(text->isLineCollapsed(1));
    QVERIFY(text->document()->findBlockByNumber(1).isVisible());
    QVERIFY(!text->document()->findBlockByNumber(2).isVisible());
    QVERIFY(text->document()->findBlockByNumber(4).isVisible());
    text->toggleFold(1);
    QVERIFY(text->document()->findBlockByNumber(2).isVisible());

    text->toggleFold(0);
    const QTextBlock hiddenBlock = text->document()->findBlockByNumber(3);
    QVERIFY(hiddenBlock.isValid());
    QVERIFY(!hiddenBlock.isVisible());
    text->revealPosition(hiddenBlock.position() + 4);
    QVERIFY(!text->isLineCollapsed(0));
    QVERIFY(text->document()->findBlockByNumber(3).isVisible());

    text->toggleFold(0);
    int targetBlock = outer.lastLine + 1;
    while (targetBlock < text->document()->blockCount())
    {
        const QTextBlock candidate = text->document()->findBlockByNumber(targetBlock);
        if (candidate.isValid() && candidate.isVisible() && !candidate.text().trimmed().isEmpty())
            break;
        ++targetBlock;
    }
    QVERIFY(targetBlock < text->document()->blockCount());
    QTRY_VERIFY_WITH_TIMEOUT(hasAnyFormat(text->document()->findBlockByNumber(targetBlock)), 5000);
    QCOMPARE(text->toPlainText(), original);
    QCOMPARE(text->document()->isModified(), wasModified);
}

void ViewerFeaturesTest::indentGuidesAndBracketMatching()
{
    fc::ViewerTextEdit editor;
    editor.resize(640, 420);
    editor.setCursorWidth(0);
    const QString indented = QStringLiteral(
        "root\n"
        "        level2\n"
        "            level3\n"
        "                level4\n");
    editor.setPlainText(indented);
    editor.document()->setModified(false);
    editor.show();
    QVERIFY(QTest::qWaitForWindowExposed(&editor));
    QVERIFY(editor.lineNumbersVisible());
    QVERIFY(editor.indentGuidesEnabled());
    const QString originalIndented = editor.toPlainText();
    const bool wasModified = editor.document()->isModified();

    editor.setIndentGuidesEnabled(true);
    QCoreApplication::processEvents();
    const QImage withGuides = editor.viewport()->grab().toImage();
    editor.setIndentGuidesEnabled(false);
    QVERIFY(!editor.indentGuidesEnabled());
    QCoreApplication::processEvents();
    const QImage withoutGuides = editor.viewport()->grab().toImage();
    editor.setIndentGuidesEnabled(true);
    QVERIFY(editor.indentGuidesEnabled());
    QCoreApplication::processEvents();
    if (!withGuides.isNull() && !withoutGuides.isNull() && withGuides.size() == withoutGuides.size())
        QVERIFY(imagesDiffer(withGuides, withoutGuides));
    QCOMPARE(editor.toPlainText(), originalIndented);
    QCOMPARE(editor.document()->isModified(), wasModified);

    const QString brackets = QStringLiteral("call(alpha, [beta, {gamma}]) + (delta);");
    editor.setPlainText(brackets);
    editor.document()->setModified(false);
    const int parenOpen = static_cast<int>(brackets.indexOf(QLatin1Char('(')));
    const int parenClose = static_cast<int>(brackets.indexOf(QLatin1Char(')'), parenOpen));
    const int squareOpen = static_cast<int>(brackets.indexOf(QLatin1Char('[')));
    const int squareClose = static_cast<int>(brackets.indexOf(QLatin1Char(']'), squareOpen));
    const int braceOpen = static_cast<int>(brackets.indexOf(QLatin1Char('{')));
    const int braceClose = static_cast<int>(brackets.indexOf(QLatin1Char('}'), braceOpen));
    const int innerOpen = static_cast<int>(brackets.indexOf(QLatin1Char('('), parenClose));
    const int innerClose = static_cast<int>(brackets.indexOf(QLatin1Char(')'), innerOpen));
    const QList<QPair<int, int>> pairs{{parenOpen, parenClose}, {squareOpen, squareClose},
                                       {braceOpen, braceClose}, {innerOpen, innerClose}};

    int open = -1;
    int close = -1;
    QVERIFY(!editor.matchBracketsAt(0, &open, &close));
    for (const auto& pair : pairs)
    {
        QVERIFY(editor.matchBracketsAt(pair.first, &open, &close));
        QCOMPARE(open, pair.first);
        QCOMPARE(close, pair.second);
        QVERIFY(editor.matchBracketsAt(pair.second, &open, &close));
        QCOMPARE(open, pair.first);
        QCOMPARE(close, pair.second);

        QTextCursor cursor(editor.document());
        cursor.setPosition(pair.first);
        editor.setTextCursor(cursor);
        QTRY_VERIFY_WITH_TIMEOUT(hasExtraSelectionAt(editor, pair.first)
                                     && hasExtraSelectionAt(editor, pair.second),
                                 2000);
    }

    QTextCursor away(editor.document());
    away.setPosition(0);
    editor.setTextCursor(away);
    QTRY_VERIFY_WITH_TIMEOUT(editor.extraSelections().isEmpty(), 2000);

    editor.viewport()->setMouseTracking(true);
    const QPoint hoverPoint = characterCenter(editor, parenOpen);
    QMouseEvent hoverMove(QEvent::MouseMove, QPointF(hoverPoint),
                          QPointF(editor.viewport()->mapToGlobal(hoverPoint)),
                          Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(editor.viewport(), &hoverMove);
    QVERIFY(hasExtraSelectionAt(editor, parenOpen)
            && hasExtraSelectionAt(editor, parenClose));
    QCOMPARE(editor.toPlainText(), brackets);
    QCOMPARE(editor.document()->isModified(), false);
}

void ViewerFeaturesTest::textFindBarNavigation()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("find.cpp"));
    const QString content = QStringLiteral(
        "int compute(int value) {\n"
        "    int first = value + value;\n"
        "    return first;\n"
        "}\n"
        "\n"
        "int later = value;\n");
    QVERIFY(writeFile(path, content.toUtf8()));

    fc::ViewerWindow viewer(path);
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));
    viewer.activateWindow();
    QCoreApplication::processEvents();
    auto* text = viewer.findChild<fc::ViewerTextEdit*>();
    QVERIFY(text != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(text->isVisible() && text->toPlainText() == content, 5000);
    const QString original = text->toPlainText();
    const bool wasModified = text->document()->isModified();
    QTextCursor start(text->document());
    start.setPosition(0);
    text->setTextCursor(start);

    auto* bar = viewer.findChild<fc::ViewerFindBar*>(QStringLiteral("viewerFindBar"));
    QVERIFY(bar != nullptr);
    auto* edit = bar->findChild<QLineEdit*>(QStringLiteral("viewerFindEdit"));
    auto* mode = bar->findChild<QComboBox*>(QStringLiteral("viewerFindMode"));
    auto* status = bar->findChild<QLabel*>(QStringLiteral("viewerFindStatus"));
    QVERIFY(edit != nullptr);
    QVERIFY(mode != nullptr);
    QVERIFY(status != nullptr);
    auto* nextButton = bar->findChild<QToolButton*>(QStringLiteral("viewerFindNext"));
    QVERIFY(nextButton != nullptr);
    QVERIFY(bar->findChild<QToolButton*>(QStringLiteral("viewerFindPrevious")) != nullptr);
    QVERIFY(bar->findChild<QToolButton*>(QStringLiteral("viewerFindClose")) != nullptr);
    const QKeySequence findKey(Qt::CTRL | Qt::Key_F);
    QShortcut* ctrlFShortcut = findKeyShortcut(text, findKey);
    QVERIFY(ctrlFShortcut != nullptr);
    text->setFocus();
    QTest::keyClick(text, Qt::Key_F, Qt::ControlModifier);
    if (!QTest::qWaitFor([bar] { return bar->isVisible(); }, 500))
        ctrlFShortcut->activated();
    QTRY_VERIFY_WITH_TIMEOUT(bar->isVisible(), 2000);
    QVERIFY(bar->kind() == fc::ViewerFindBar::Kind::Text);
    QVERIFY(!mode->isVisible());

    QList<int> matches;
    for (qsizetype from = 0;;)
    {
        const qsizetype position = original.indexOf(QStringLiteral("value"), from);
        if (position < 0)
            break;
        matches.append(static_cast<int>(position));
        from = position + 5;
    }
    QVERIFY(matches.size() >= 3);

    edit->setFocus();
    edit->selectAll();
    QTest::keyClicks(edit, QStringLiteral("value"));
    QTest::keyClick(edit, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(text->textCursor().selectedText() == QStringLiteral("value")
                                 && text->textCursor().selectionStart() == matches.at(0),
                             2000);
    QVERIFY(!text->extraSelections().isEmpty());
    QVERIFY(!status->text().isEmpty());

    QTest::keyClick(edit, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(text->textCursor().selectionStart() == matches.at(1), 2000);
    QVERIFY(status->text().contains(QString::number(2)));

    QTest::keyClick(edit, Qt::Key_Return, Qt::ShiftModifier);
    QTRY_VERIFY_WITH_TIMEOUT(text->textCursor().selectionStart() == matches.at(0), 2000);

    // Move away from the matched identifier so its closing ')' no longer
    // produces a legitimate brace-matching extra selection after Esc.
    const int neutralPosition = static_cast<int>(original.indexOf(QStringLiteral("int later")));
    QVERIFY(neutralPosition >= 0);
    const auto isBracketAt = [&original](int position) {
        return position >= 0 && position < static_cast<int>(original.size())
            && QStringLiteral("()[]{}").contains(original.at(position));
    };
    QVERIFY(!isBracketAt(neutralPosition - 1));
    QVERIFY(!isBracketAt(neutralPosition));
    QTextCursor neutralCursor(text->document());
    neutralCursor.setPosition(neutralPosition);
    text->setTextCursor(neutralCursor);
    QCOMPARE(text->textCursor().position(), neutralPosition);

    QTest::keyClick(edit, Qt::Key_Escape);
    QTRY_VERIFY_WITH_TIMEOUT(!bar->isVisible(), 2000);
    QVERIFY(viewer.isVisible());
    QTRY_VERIFY_WITH_TIMEOUT(text->extraSelections().isEmpty(), 2000);
    QCOMPARE(text->toPlainText(), original);
    QCOMPARE(text->document()->isModified(), wasModified);

    // F3 in the find field moves to the next match instead of closing the viewer.
    QTextCursor resetCursor(text->document());
    resetCursor.setPosition(0);
    text->setTextCursor(resetCursor);
    text->setFocus();
    QTest::keyClick(text, Qt::Key_F, Qt::ControlModifier);
    if (!QTest::qWaitFor([bar] { return bar->isVisible(); }, 500))
        ctrlFShortcut->activated();
    QTRY_VERIFY_WITH_TIMEOUT(bar->isVisible(), 2000);
    edit->setFocus();
    edit->selectAll();
    QTest::keyClicks(edit, QStringLiteral("value"));
    QTest::keyClick(edit, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(text->textCursor().selectionStart() == matches.at(0), 2000);
    QTest::keyClick(edit, Qt::Key_F3);
    QTRY_VERIFY_WITH_TIMEOUT(text->textCursor().selectionStart() == matches.at(1), 2000);
    QVERIFY(bar->isVisible());
    QVERIFY(viewer.isVisible());

    // Esc on a find-bar button closes the bar, not the viewer window.
    nextButton->setFocus();
    QTest::keyClick(nextButton, Qt::Key_Escape);
    QTRY_VERIFY_WITH_TIMEOUT(!bar->isVisible(), 2000);
    QVERIFY(viewer.isVisible());
    QCOMPARE(text->toPlainText(), original);
    QCOMPARE(text->document()->isModified(), wasModified);

    // A match hidden by a fold is revealed when Find selects it.
    QTRY_VERIFY_WITH_TIMEOUT(hasFoldRegion(*text, 0), 5000);
    QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
    QCoreApplication::processEvents();
    text->toggleFold(0);
    QVERIFY(text->isLineCollapsed(0));
    const QTextBlock hidden = text->document()->findBlockByNumber(1);
    QVERIFY(!hidden.isVisible());
    const int hiddenPos = hidden.position() + static_cast<int>(hidden.text().indexOf(QStringLiteral("first")));
    QVERIFY(hiddenPos >= hidden.position());
    text->setFocus();
    QTest::keyClick(text, Qt::Key_F, Qt::ControlModifier);
    if (!QTest::qWaitFor([bar] { return bar->isVisible(); }, 500))
        ctrlFShortcut->activated();
    QTRY_VERIFY_WITH_TIMEOUT(bar->isVisible(), 2000);
    edit->setFocus();
    edit->selectAll();
    QTest::keyClicks(edit, QStringLiteral("first"));
    QTest::keyClick(edit, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(text->textCursor().selectedText() == QStringLiteral("first"), 2000);
    QCOMPARE(text->textCursor().selectionStart(), hiddenPos);
    QVERIFY(!text->isLineCollapsed(0));
    QVERIFY(text->document()->findBlockByNumber(1).isVisible());
    QCOMPARE(text->toPlainText(), original);
    QCOMPARE(text->document()->isModified(), wasModified);
}

void ViewerFeaturesTest::hexFindBarModes()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("patterns.bin"));
    const QByteArray signature = QByteArray::fromHex("4D5A9000");
    const QByteArray magic("MAGIC");
    const QString unicodeText = QStringLiteral("ViewerUni");
    const QByteArray unicodeLE = utf16Bytes(unicodeText, true);
    const QByteArray unicodeBE = utf16Bytes(unicodeText, false);
    QByteArray data;
    data.append(QByteArray(13, static_cast<char>(0x01)));
    const qsizetype magicOffset = data.size();
    data.append(magic);
    data.append(QByteArray(7, static_cast<char>(0x02)));
    const qsizetype signatureOffset = data.size();
    data.append(signature);
    data.append(QByteArray(7, static_cast<char>(0x03)));
    const qsizetype unicodeLeOffset = data.size();
    data.append(unicodeLE);
    data.append(QByteArray(7, static_cast<char>(0x04)));
    const qsizetype unicodeBeOffset = data.size();
    data.append(unicodeBE);
    data.append(QByteArray(7, static_cast<char>(0x05)));
    QVERIFY(writeFile(path, data));

    fc::ViewerWindow viewer(path);
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));
    viewer.activateWindow();
    QCoreApplication::processEvents();
    auto* stack = viewer.findChild<QStackedWidget*>();
    auto* hex = viewer.findChild<fc::HexEditorView*>();
    QVERIFY(stack != nullptr);
    QVERIFY(hex != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(stack->currentIndex() == 1 && hex->data() == data, 5000);

    auto* bar = viewer.findChild<fc::ViewerFindBar*>(QStringLiteral("viewerFindBar"));
    QVERIFY(bar != nullptr);
    auto* edit = bar->findChild<QLineEdit*>(QStringLiteral("viewerFindEdit"));
    auto* mode = bar->findChild<QComboBox*>(QStringLiteral("viewerFindMode"));
    auto* status = bar->findChild<QLabel*>(QStringLiteral("viewerFindStatus"));
    QVERIFY(edit != nullptr);
    QVERIFY(mode != nullptr);
    QVERIFY(status != nullptr);
    QCOMPARE(mode->count(), 4);
    const QKeySequence findKey(Qt::CTRL | Qt::Key_F);
    QShortcut* ctrlFShortcut = findKeyShortcut(hex, findKey);
    QVERIFY(ctrlFShortcut != nullptr);
    hex->setFocus();
    QTest::keyClick(hex, Qt::Key_F, Qt::ControlModifier);
    if (!QTest::qWaitFor([bar] { return bar->isVisible(); }, 500))
        ctrlFShortcut->activated();
    QTRY_VERIFY_WITH_TIMEOUT(bar->isVisible(), 2000);
    QVERIFY(bar->kind() == fc::ViewerFindBar::Kind::Hex);
    QVERIFY(mode->isVisible());

    const auto search = [&](int modeIndex, const QString& query) {
        mode->setCurrentIndex(modeIndex);
        edit->setFocus();
        edit->setText(query);
        QTest::keyClick(edit, Qt::Key_Return);
    };

    search(0, QStringLiteral("4D 5A 90 00"));
    QTRY_VERIFY_WITH_TIMEOUT(hex->selectionBegin() == static_cast<qint64>(signatureOffset), 2000);
    QCOMPARE(hex->selectionEnd(), static_cast<qint64>(signatureOffset + signature.size()));
    QCOMPARE(hex->cursorOffset(), hex->selectionBegin());
    QVERIFY(hex->hasSelection());
    QVERIFY(status->text().contains(QStringLiteral("Found")));

    search(1, QStringLiteral("MAGIC"));
    QTRY_VERIFY_WITH_TIMEOUT(hex->selectionBegin() == static_cast<qint64>(magicOffset), 2000);
    QCOMPARE(hex->selectionEnd(), static_cast<qint64>(magicOffset + magic.size()));
    QVERIFY(status->text().contains(QStringLiteral("Found")));

    search(2, unicodeText);
    QTRY_VERIFY_WITH_TIMEOUT(hex->selectionBegin() == static_cast<qint64>(unicodeLeOffset), 2000);
    QCOMPARE(hex->selectionEnd(), static_cast<qint64>(unicodeLeOffset + unicodeLE.size()));
    QVERIFY(status->text().contains(QStringLiteral("Found")));

    search(3, unicodeText);
    QTRY_VERIFY_WITH_TIMEOUT(hex->selectionBegin() == static_cast<qint64>(unicodeBeOffset), 2000);
    QCOMPARE(hex->selectionEnd(), static_cast<qint64>(unicodeBeOffset + unicodeBE.size()));
    QVERIFY(status->text().contains(QStringLiteral("Found")));

    const qint64 cursorBeforeInvalid = hex->cursorOffset();
    const qint64 beginBeforeInvalid = hex->selectionBegin();
    const qint64 endBeforeInvalid = hex->selectionEnd();
    search(0, QStringLiteral("4D 5"));
    QTRY_VERIFY_WITH_TIMEOUT(!status->text().isEmpty(), 2000);
    QCOMPARE(hex->cursorOffset(), cursorBeforeInvalid);
    QCOMPARE(hex->selectionBegin(), beginBeforeInvalid);
    QCOMPARE(hex->selectionEnd(), endBeforeInvalid);

    search(1, QString(QChar(0x0100)));
    QTRY_VERIFY_WITH_TIMEOUT(!status->text().isEmpty(), 2000);
    QCOMPARE(hex->cursorOffset(), cursorBeforeInvalid);
    QCOMPARE(hex->selectionBegin(), beginBeforeInvalid);

    search(0, QStringLiteral("DE AD BE EF"));
    QTRY_VERIFY_WITH_TIMEOUT(status->text().contains(QStringLiteral("Not found")), 2000);
    QVERIFY(!hex->findNext(QByteArray::fromHex("DEADBEEF")));
    QVERIFY(!hex->findNext(QByteArray()));
    QVERIFY(!hex->findNext(QByteArray(data.size() + 1, '\0')));
    QCOMPARE(hex->cursorOffset(), cursorBeforeInvalid);
    QCOMPARE(hex->selectionBegin(), beginBeforeInvalid);
    QCOMPARE(hex->selectionEnd(), endBeforeInvalid);

    edit->setFocus();
    QTest::keyClick(edit, Qt::Key_Escape);
    QTRY_VERIFY_WITH_TIMEOUT(!bar->isVisible(), 2000);
    QVERIFY(viewer.isVisible());
}

void ViewerFeaturesTest::symbolAnalysisAndContextMenu()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("symbols.cpp"));
    const QString code = QStringLiteral(
        "int compute(int value) {\n"
        "    // compute value in comment\n"
        "    const char* label = \"compute value\";\n"
        "    return value + 1;\n"
        "}\n"
        "\n"
        "int result = compute(41);\n"
        "return result;\n");
    QVERIFY(writeFile(path, code.toUtf8()));

    const int computeDecl = static_cast<int>(code.indexOf(QStringLiteral("compute")));
    const int computeUse = static_cast<int>(code.indexOf(QStringLiteral("compute(41)")));
    const int resultDecl = static_cast<int>(code.indexOf(QStringLiteral("result")));
    const int resultUse = static_cast<int>(code.lastIndexOf(QStringLiteral("result")));
    const int valueDecl = static_cast<int>(code.indexOf(QStringLiteral("value")));
    const int valueUse = static_cast<int>(code.indexOf(QStringLiteral("value + 1")));
    QVERIFY(computeDecl >= 0 && computeUse > computeDecl);
    QVERIFY(resultDecl >= 0 && resultUse > resultDecl);
    QVERIFY(valueDecl >= 0 && valueUse > valueDecl);

    const auto text = code;
    const fcsyntax::SymbolAnalysis compute = fcsyntax::analyzeSymbolAt(text, computeUse);
    QCOMPARE(compute.name, QStringLiteral("compute"));
    QCOMPARE(compute.declarations.size(), 1);
    QCOMPARE(compute.declarations.first(), computeDecl);
    QCOMPARE(compute.usages.size(), 1);
    QCOMPARE(compute.usages.first(), computeUse);
    const fcsyntax::SymbolAnalysis result = fcsyntax::analyzeSymbolAt(text, resultUse);
    QCOMPARE(result.name, QStringLiteral("result"));
    QCOMPARE(result.declarations.size(), 1);
    QCOMPARE(result.declarations.first(), resultDecl);
    QCOMPARE(result.usages.size(), 1);
    QCOMPARE(result.usages.first(), resultUse);
    const fcsyntax::SymbolAnalysis value = fcsyntax::analyzeSymbolAt(text, valueUse);
    QCOMPARE(value.name, QStringLiteral("value"));
    QCOMPARE(value.declarations.size(), 1);
    QCOMPARE(value.declarations.first(), valueDecl);
    QCOMPARE(value.usages.size(), 1);
    QCOMPARE(value.usages.first(), valueUse);

    const QString python = QStringLiteral(
        "# compute stays in a comment\n"
        "def compute():\n"
        "    text = \"compute\"\n"
        "    return text\n"
        "result = compute()\n");
    const int pyDecl = static_cast<int>(python.indexOf(QStringLiteral("def compute"))) + 4;
    const int pyUse = static_cast<int>(python.indexOf(QStringLiteral("compute()"), pyDecl + 1));
    const fcsyntax::SymbolAnalysis pyCompute = fcsyntax::analyzeSymbolAt(python, pyDecl);
    QCOMPARE(pyCompute.name, QStringLiteral("compute"));
    QCOMPARE(pyCompute.declarations.size(), 1);
    QCOMPARE(pyCompute.declarations.first(), pyDecl);
    QCOMPARE(pyCompute.usages.size(), 1);
    QCOMPARE(pyCompute.usages.first(), pyUse);
    const int pyResultDecl = static_cast<int>(python.indexOf(QStringLiteral("result =")));
    const fcsyntax::SymbolAnalysis pyResult = fcsyntax::analyzeSymbolAt(python, pyResultDecl);
    QCOMPARE(pyResult.name, QStringLiteral("result"));
    QCOMPARE(pyResult.declarations.size(), 1);
    QCOMPARE(pyResult.declarations.first(), pyResultDecl);

    const QString javascript = QStringLiteral(
        "// compute stays in a comment\n"
        "function compute() {\n"
        "    const text = \"compute\";\n"
        "    return text;\n"
        "}\n"
        "let result = compute();\n");
    const int jsDecl = static_cast<int>(javascript.indexOf(QStringLiteral("function compute"))) + 9;
    const int jsUse = static_cast<int>(javascript.indexOf(QStringLiteral("compute()"), jsDecl + 1));
    const fcsyntax::SymbolAnalysis jsCompute = fcsyntax::analyzeSymbolAt(javascript, jsDecl);
    QCOMPARE(jsCompute.name, QStringLiteral("compute"));
    QCOMPARE(jsCompute.declarations.size(), 1);
    QCOMPARE(jsCompute.declarations.first(), jsDecl);
    QCOMPARE(jsCompute.usages.size(), 1);
    QCOMPARE(jsCompute.usages.first(), jsUse);
    const int jsResultDecl = static_cast<int>(javascript.indexOf(QStringLiteral("result =")));
    const fcsyntax::SymbolAnalysis jsResult = fcsyntax::analyzeSymbolAt(javascript, jsResultDecl);
    QCOMPARE(jsResult.name, QStringLiteral("result"));
    QCOMPARE(jsResult.declarations.size(), 1);
    QCOMPARE(jsResult.declarations.first(), jsResultDecl);

    fc::ViewerWindow viewer(path);
    viewer.show();
    QVERIFY(QTest::qWaitForWindowExposed(&viewer));
    viewer.activateWindow();
    QCoreApplication::processEvents();
    auto* editor = viewer.findChild<fc::ViewerTextEdit*>();
    QVERIFY(editor != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(editor->toPlainText() == code, 5000);

    requestContextMenu(editor, characterCenter(*editor, computeUse));
    QTRY_VERIFY_WITH_TIMEOUT(qobject_cast<QMenu*>(QApplication::activePopupWidget()) != nullptr, 2000);
    QMenu* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
    QVERIFY(menu != nullptr);
    QMenu* symbolMenu = findSymbolMenu(menu, QStringLiteral("compute"));
    QVERIFY(symbolMenu != nullptr);
    QAction* showDeclaration = findMenuAction(symbolMenu, QStringLiteral("Show declaration"));
    QAction* showUsages = findMenuAction(symbolMenu, QStringLiteral("Show usages in current file"));
    QVERIFY(showDeclaration != nullptr);
    QVERIFY(showUsages != nullptr);
    showUsages->trigger();
    menu->close();
    QTRY_VERIFY_WITH_TIMEOUT(QApplication::activePopupWidget() == nullptr, 2000);
    QTRY_VERIFY_WITH_TIMEOUT(viewer.statusBar()->currentMessage().contains(QStringLiteral("usages")), 2000);
    QVERIFY(viewer.statusBar()->currentMessage().contains(QString::number(compute.usages.size())));
    for (const int position : compute.usages)
        QVERIFY(hasExtraSelectionAt(*editor, position));
    QVERIFY(hasExtraSelectionAt(*editor, compute.declarations.first()));
    QVERIFY(editor->textCursor().hasSelection());
    QCOMPARE(editor->textCursor().selectionStart(), compute.usages.first());
    QCOMPARE(editor->textCursor().selectedText(), QStringLiteral("compute"));

    requestContextMenu(editor, characterCenter(*editor, computeDecl));
    QTRY_VERIFY_WITH_TIMEOUT(qobject_cast<QMenu*>(QApplication::activePopupWidget()) != nullptr, 2000);
    menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
    QVERIFY(menu != nullptr);
    symbolMenu = findSymbolMenu(menu, QStringLiteral("compute"));
    QVERIFY(symbolMenu != nullptr);
    showDeclaration = findMenuAction(symbolMenu, QStringLiteral("Show declaration"));
    QVERIFY(showDeclaration != nullptr);
    showDeclaration->trigger();
    menu->close();
    QTRY_VERIFY_WITH_TIMEOUT(QApplication::activePopupWidget() == nullptr, 2000);
    QTRY_VERIFY_WITH_TIMEOUT(viewer.statusBar()->currentMessage().contains(QStringLiteral("Declaration")), 2000);
    QVERIFY(editor->textCursor().hasSelection());
    QCOMPARE(editor->textCursor().selectionStart(), compute.declarations.first());
    QCOMPARE(editor->textCursor().selectedText(), QStringLiteral("compute"));
    QVERIFY(hasExtraSelectionAt(*editor, compute.declarations.first()));
    QCOMPARE(editor->toPlainText(), code);
    QVERIFY(!editor->document()->isModified());
}

QTEST_MAIN(ViewerFeaturesTest)
#include "tst_viewerfeatures.moc"
