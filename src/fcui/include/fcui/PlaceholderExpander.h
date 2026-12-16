#pragma once

#include <QString>
#include <QStringList>
#include <QList>

class QWidget;

namespace fc::placeholders {

// Unified placeholder expansion and program launching for toolbar Program
// buttons and custom context-menu items.
//
// Sources selectable by a one-letter panel suffix ([lrstbp]) after a
// variable letter:
//   s (or no suffix) active panel, t other/inactive panel,
//   l left panel, r right panel,
//   b both panels left-then-right, p both panels active-then-inactive.
// The effective file list of a panel is its selected paths, or its cursor
// path as a one-item list when nothing is selected, or empty.
//
// Double Commander '%' variables (the indicator can be switched to '#'
// with %# ... #% tokens; in '#' mode the same grammar applies and '##'
// is a literal '#'):
//   FC legacy, preserved exactly: %p active directory, %t other
//   directory, %f first effective file, %n space-joined double-quoted
//   effective files (embedded quotes escaped as \"), %% literal '%';
//   %P/%T/%N are aliases of %p/%t/%n.
//   DC additions: %d directory of the effective file (or source panel
//   directory), %z last component of that directory, %o file name
//   without extension, %e extension WITHOUT a dot (per Double
//   Commander ufile.pas, which stores the text after the last dot),
//   %v path relative to the source panel directory, %D source panel
//   directory, %Z last component of it, %a full path of the effective
//   file (locally the same as DC's address+path) and %A source panel
//   directory (locally the same as %D).
//   DIVERGENCE FROM DOUBLE COMMANDER (deliberate, FC legacy wins):
//   in DC %p is path+name of the file and %t/%t0/%t1 are terminal
//   toggles; here %p keeps the FC meaning "active directory" and %t
//   keeps "other directory" (digits after them are ignored). A panel
//   suffix still overrides the default panel, e.g. %pr is the right
//   panel directory.
//   Digits after an optional panel suffix select the Nth effective file
//   (1-based; 0 = file under cursor); out of range expands to empty.
//   Digits are ignored for the directory variables %D/%Z/%p/%t (and the
//   list variables %F/%L/%R, which always list everything).
//   %{prefix}{postfix} wrapping is applied per expanded value (per item
//   before joining for %n and the list variables); only the first group
//   is the prefix and the second, if present, the postfix.
//   A file variable without a digit expands the first effective file
//   (the cursor file when nothing is selected); %n and the list
//   variables expand the whole effective list. %? strips the token and
//   sets ExpansionResult::confirm. %[message] expands to the (expanded)
//   message inline and %[prompt;default] to the expanded default;
//   launch() replaces both with real dialog interaction before
//   expanding. %<command> is left literally by expand(); launch()
//   executes it and substitutes a temp file with its captured output.
//   %"0/%"1 toggle quoting (default quoted) for %n items and the list
//   file path token only -- single-file and directory values are never
//   auto-quoted, preserving FC legacy behaviour. %/0/%/1 toggle a
//   trailing backslash on directory values. %NAME% (NAME is at least
//   two [A-Za-z0-9_] characters with a closing indicator) expands an
//   environment variable and is recognised before single-letter
//   variables. Unknown tokens pass through unchanged.
//   %F/%L/%R create a temp file (names only / full paths /
//   relative paths) and are replaced by its path; trailing [UWQ]
//   characters after the letter select UTF-8, UTF-16LE-with-BOM and
//   per-line quoting (default encoding is the local 8-bit encoding).
//   Both-panel suffixes separate the two panels with a blank line.
//
// Salamander $(...) variables are always active, independent of the
// indicator: $(Name) $(FullName) $(Path) $(Drive) $(DOSName) $(DOSPath)
// $(DOSFullName) $(DOSFullPath) $(DOSWinDir) $(DOSSysDir) $(WinDir)
// $(SysDir) $(SalDir) (this executable's directory) $(NamePart)
// $(ExtPart) (without dot) $(DOSNamePart) $(DOSExtPart)
// $(FullPath)(=active directory) $(FullPathActive) $(FullPathInactive)
// $(FullPathLeft) $(FullPathRight) $(ListOfSelectedNames)
// $(ListOfSelectedFullNames) (space-joined; items containing spaces
// are quoted) and the compare variables $(FileToCompareLeft|Right|
// Active|Inactive), $(DirToCompare...) and $(FileOrDirToCompare...)
// (same file name as the active cursor file in that panel's directory,
// empty when there is no cursor file/file name). $(Var:N) left-justifies
// the value padded with spaces to width N. DOS names use
// GetShortPathNameW with fallback to the long name. $[NAME] expands an
// environment variable (empty when missing).
//
// expand() is pure except for creating the %F/%L/%R list files (their
// paths are returned in ExpansionResult::tempFiles for the caller to
// remove). expand(..., true) creates no files and uses stable markers instead.
// Aliases: {filepath}, {file}, {file|noext}, {ext}, {allfilepath},
// {filelist}, {filelist|name}, {sourcepath}, {destpath}.
// Launch planning expands list-file tokens to raw paths; each argument
// template remains one argv value, including empty strings and spaces.

struct Context
{
    QString activeDirectory;
    QString otherDirectory;
    QString leftDirectory;
    QString rightDirectory;
    QStringList selectedPaths;        // active panel selection (may be empty)
    QStringList otherSelectedPaths;   // inactive panel selection
    QStringList leftSelectedPaths;
    QStringList rightSelectedPaths;
    QString cursorPath;               // active panel cursor item (may be empty)
    QString otherCursorPath;
    QString leftCursorPath;
    QString rightCursorPath;
};

struct ExpansionResult
{
    QString text;
    QStringList tempFiles;
    bool confirm = false;
    QString error; // temporary-file creation/write failure; empty on success
};

[[nodiscard]] ExpansionResult expand(const QString& text, const Context& ctx);
[[nodiscard]] ExpansionResult expand(const QString& text, const Context& ctx, bool dryRun);

// True when any template varies per file: DC per-file letters
// f/d/z/o/e/v/a after the indicator, or Salamander per-file variables
// (Name, FullName, Path, DOSName, DOSPath, DOSFullName, DOSFullPath,
// NamePart, ExtPart, DOSNamePart, DOSExtPart). Group-only tokens
// (%p/%t/%D/%Z/%A, %n, %F/%L/%R, $(ListOf...), compare variables,
// panel/directory/system variables) do not trigger this.
[[nodiscard]] bool containsPerItemVariables(const QStringList& texts);

enum class LoopMode { Auto, PerFile, Once };

struct LaunchOptions
{
    QString workingDirectory; // template, may contain placeholders; empty = activeDirectory
    int runMode = 0;          // 0 normal, 1 terminal stay-open, 2 terminal close-after, 3 hidden, 4 elevated (runas)
    bool waitForExit = false; // terminal modes bypass wt; waiting overrides stay-open
    bool throughShell = false; // Salamander-style generated .bat, one call per invocation
    bool closeShell = true;    // throughShell: /C close vs /K stay
    QWidget* parent = nullptr; // dialogs (confirm/prompt/message)
    LoopMode loopMode = LoopMode::Auto;
    QStringList directives;    // with or without leading '@'; applied before textual directives
};

struct PreviewInvocation
{
    QString command;
    QStringList arguments;
    QString workingDirectory;
};

struct PreviewResult
{
    QList<PreviewInvocation> invocations;
    int invocationCount = 0;
    bool preserveSelection = false;
    QString error;
};

struct LaunchResult
{
    bool success = false; // all launches succeeded (and exited zero when waited)
    bool started = false; // at least one process started, even if it exited nonzero
    bool cancelled = false;
    bool preserveSelection = false;
    int invocationCount = 0;
    QString error;
};

[[nodiscard]] PreviewResult previewLaunch(const QString& commandTemplate, const QStringList& argumentTemplates,
                                          const LaunchOptions& options, const Context& ctx);
[[nodiscard]] LaunchResult launchDetailed(const QString& commandTemplate, const QStringList& argumentTemplates,
                                          const LaunchOptions& options, const Context& ctx);

// Call once at application startup; also initialized lazily by real launches.
void initializeTemporaryFileCleanup();

// Launches commandTemplate with argumentTemplates expanded against ctx.
// %? asks for confirmation with a preview, %[prompt;default] asks via
// input dialog (cancel aborts), %[message] shows an information dialog
// and %<shell command> is replaced by a temp file holding its captured
// stdout. Auto loops only for single-item macros without batch macros;
// PerFile loops over the effective selection, Once always plans one call.
// throughShell builds one generated .bat in the
// temp directory. Direct modes use QProcess (mode 0), ShellExecuteExW
// (modes 3/4) or Windows Terminal/cmd.exe (modes 1/2). Temp files from
// expansion remain alive until process completion plus a launcher grace
// period (or TTL when no process handle is available). On failure *error is
// set (when given) and false is returned; declining a %? confirmation
// returns true without launching.
bool launch(const QString& commandTemplate, const QStringList& argumentTemplates,
            const LaunchOptions& options, const Context& ctx, QString* error = nullptr);

} // namespace fc::placeholders
