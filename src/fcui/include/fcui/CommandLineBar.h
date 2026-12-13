#pragma once

#include <QString>
#include <QStringList>
#include <QWidget>

class QEvent;
class QLineEdit;
class QToolButton;

namespace fc {

// A one-line command bar (Total Commander-style) meant to sit under the
// panels. It is a standalone widget: the owner feeds it the current panel
// context and executes whatever it reports.
//
// Context and substitutions: the owner pushes the current state with
// setContextPaths(leftPath, rightPath, selectedFiles, cursorFile) and
// setActiveIsLeft(bool) whenever they change (active panel switch,
// navigation, selection change). selectedFiles and cursorFile are the
// ACTIVE panel's selection and cursor item (PanelWidget::selectedPaths()
// / currentItemPath() of the active panel). Enter expands the typed text
// with expandCommand() and emits commandEntered() with the EXPANDED
// text; the raw typed text (placeholders intact) is what goes into the
// history. Expansions (lowercase only), aligned with
// placeholders::expand() for the tokens supported here:
//   %f  effective files: selectedFiles space-joined, each quoted when it
//       contains a space, tab or quote; when nothing is selected,
//       cursorFile as a one-item list (the PlaceholderExpander effective
//       list rule); empty when neither is set
//   %p  active panel path, %t inactive (other) panel path -- the active
//       panel is the left one while activeIsLeft() is true (the default)
//       and the right one otherwise (quoted the same way when needed;
//       an empty path expands to "")
//   %d  directory of the first effective file; falls back to the active
//       panel path when there is no effective file, or the file path has
//       no directory component (PlaceholderExpander %d semantics)
//   %a  full path of the first effective file (the cursor file when
//       nothing is selected; "" when there is none)
//   %%  a literal '%'
// Unknown %x sequences and a trailing '%' pass through unchanged. This
// is deliberately simpler than placeholders::expand() (no panel suffixes
// like %pr, no %n/%F/%L/%R list files, no %<...> shell snippets, no
// %{...} wrapping or quoting toggles) and -- unlike PlaceholderExpander,
// which never auto-quotes single/directory values -- values containing
// spaces are quoted here, because the result is a raw command line.
//
// History: up to kMaxHistoryEntries entries, most recent first, kept in
// Settings under "commandLine/historyV1" (exe-local INI, portable; the
// widget tolerates Settings not being initialized yet -- history then
// lives in memory only). Invoking the same command again moves it to the
// front instead of duplicating it. Plain Up/Down walk the history (the
// in-progress line is kept as a draft and restored past the newest
// entry); typing cancels browsing. Esc clears the line. The history
// button opens a menu of past commands (picking one fills the line, it
// does not run it) plus a "Clear History" action; it is disabled while
// the history is empty.
//
// Integrator wiring (MainWindow, not done here):
//   * place the bar under the panel splitter, spanning the width;
//   * connect commandEntered(const QString&) to the command runner
//     (the text is already expanded -- do NOT expand it again);
//   * call setContextPaths() and setActiveIsLeft() on every active-panel
//     / path / selection / cursor change (PanelWidget::pathChanged,
//     currentPanelChanged and selection signals are the natural
//     sources);
//   * focusCommandLine() (or setFocus()) when the user presses the
//     command-line hotkey.
class CommandLineBar final : public QWidget
{
    Q_OBJECT

public:
    static constexpr int kMaxHistoryEntries = 30;

    explicit CommandLineBar(QWidget* parent = nullptr);
    ~CommandLineBar() override = default;

    // cursorFile is optional (empty = none): it feeds %a/%d and the %f
    // fallback when selectedFiles is empty. Existing 3-argument callers
    // keep compiling and behave as before.
    void setContextPaths(const QString& leftPath, const QString& rightPath, const QStringList& selectedFiles,
                         const QString& cursorFile = {});
    // Which panel is active: true (the default) makes %p the left path
    // and %t the right one; false swaps them (%p = right, %t = left),
    // matching placeholders::expand() active/other semantics.
    void setActiveIsLeft(bool activeIsLeft);
    [[nodiscard]] bool activeIsLeft() const;
    [[nodiscard]] QString leftPath() const;
    [[nodiscard]] QString rightPath() const;
    [[nodiscard]] QStringList selectedFiles() const;
    [[nodiscard]] QString cursorFile() const;

    // The raw line content exactly as typed (placeholders unexpanded).
    [[nodiscard]] QString text() const;
    // text() expanded against the current context.
    [[nodiscard]] QString expandedText() const;
    void setText(const QString& text);
    void clear();

    // Most recent first, as stored (raw, unexpanded).
    [[nodiscard]] QStringList history() const;
    void clearHistory();

    // Pure expansion of text against an explicit context (see the class
    // documentation for the substitution and quoting rules). The last
    // two parameters default to the pre-active/cursor behaviour
    // (active = left, no cursor file), so existing 4-argument callers
    // keep compiling and expanding exactly as before.
    [[nodiscard]] static QString expandCommand(const QString& text, const QString& leftPath,
                                                 const QString& rightPath, const QStringList& selectedFiles,
                                                 bool activeIsLeft = true, const QString& cursorFile = {});
    // The substitution tokens understood by expandCommand(), for help UI.
    [[nodiscard]] static QStringList supportedPlaceholders();

public slots:
    void focusLine();

signals:
    // Emitted on Enter with the expanded command (never empty after
    // trimming; an all-whitespace line just clears). The line is already
    // cleared and the raw text already in the history when this fires.
    void commandEntered(const QString& expandedText);
    // The raw line content changed (typing, history browsing, setText).
    void textChanged(const QString& text);

private:
    bool eventFilter(QObject* watched, QEvent* event) override;

    void addToHistory(const QString& rawCommand);
    void saveHistory() const;
    // step < 0: older entry (Up); step > 0: newer entry (Down).
    void navigateHistory(int step);
    void showHistoryMenu();
    // Programmatic text set that does not cancel history browsing.
    void setLineText(const QString& text);
    void updateContextToolTips();
    void updateHistoryButtonState();

    QLineEdit* m_edit = nullptr; // NOLINT: Qt-parented widget
    QToolButton* m_historyButton = nullptr; // NOLINT: Qt-parented widget
    QString m_leftPath;
    QString m_rightPath;
    QStringList m_selectedFiles;
    QString m_cursorFile;
    bool m_activeIsLeft = true;
    QStringList m_history; // most recent first, capped at kMaxHistoryEntries
    int m_historyIndex = -1; // -1 = not browsing; otherwise index into m_history
    QString m_draft;         // in-progress line kept while browsing history
    bool m_settingText = false;
};

} // namespace fc
