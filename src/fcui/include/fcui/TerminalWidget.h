#pragma once

#include <QByteArray>
#include <QString>
#include <QWidget>

#include <atomic>
#include <thread>

class QEvent;
class QLineEdit;
class QPlainTextEdit;
class QResizeEvent;
class QShowEvent;

namespace fc {

// Embedded terminal hosting a real Windows pseudoconsole (ConPTY) session.
//
// MVP shape (deliberately simpler than a full terminal emulator): a
// read-only monospace display plus a single-line input at the bottom.
// Enter in the input writes the line to the pseudoconsole; echo comes from
// the shell/conhost itself, so typed text is not echoed locally. Escape
// sequences in the output are stripped (see TerminalWidget.cpp), so colours
// and cursor addressing are not rendered. Full keyboard forwarding (arrow
// keys, Tab completion inside the display, raw per-key input) is out of
// scope for this increment beyond Enter and Ctrl+C in the input line.
//
// Lifecycle: construct, add to a layout/dock, then call start() or
// startInDirectory() once. The destructor terminates the shell and joins
// the reader thread, so the widget never outlives its background thread.
// Windows only: start() returns false when ConPTY is unavailable
// (pre-1809 Windows or non-Windows).
//
// Directory tracking: ConPTY exposes no current-directory query, so the
// tracked directory is the one the shell was started in, updated by
// changeDirectory() and by `cd`/`chdir`/`Set-Location`/`sl`/`pushd` lines
// typed into the input line (see trackTypedCommand() in the .cpp). Every
// change is reported through directoryChanged(), so the host can follow
// the shell (e.g. sync a panel) without polling. The value is "best
// effort" for exotic shells; changeDirectory() is authoritative.
//
// Elevation: a pseudoconsole child always runs at the host process's
// integrity level -- Windows offers no way to elevate just the shell
// inside an existing ConPTY session from an unelevated host.
// startInDirectory(dir, admin=true) therefore only takes effect when the
// FileCommander process itself is already elevated (then
// isElevatedSession() is true); from an unelevated host the session
// starts unelevated and isElevatedSession() stays false. For a detached
// elevated shell (separate window, output not captured), use the static
// launchElevatedShell() ("runas" verb) instead.
//
// stop() terminates the session and releases the widget for a fresh
// start() (one running session per widget; start() after a natural exit
// without stop() still returns false, as before).
class TerminalWidget final : public QWidget
{
    Q_OBJECT

public:
    explicit TerminalWidget(QWidget* parent = nullptr);
    ~TerminalWidget() override;

    // Spawns the shell attached to a pseudoconsole sized to this widget
    // (fallback 120x30 before first show). shellCommand empty selects
    // %ComSpec% (cmd.exe); otherwise it is the executable to run, with no
    // arguments. workingDirectory empty/invalid falls back to the home
    // directory. Returns false if the session already started or could
    // not be created. Emits started() on success.
    bool start(const QString& workingDirectory = {}, const QString& shellCommand = {});

    // Convenience wrapper: start() in `directory` (empty/invalid falls
    // back to the home directory, like start()). When `admin` is true the
    // session is marked elevated if this process already runs elevated;
    // see the class comment for the ConPTY elevation limitation. On
    // success directoryChanged() is emitted with the effective directory
    // right after started().
    bool startInDirectory(const QString& directory, bool admin = false, const QString& shellCommand = {});

    // Terminates the running shell (if any) and joins the reader/exit
    // threads. Idempotent; safe to call when no session is running.
    // After stop() the widget accepts a new start(). Does not emit
    // processExited().
    void stop();

    // True while a shell session is running (started and not exited/stopped).
    [[nodiscard]] bool isRunning() const;

    // Tracked shell working directory (see class comment); empty before
    // the first successful start(). Kept after exit/stop as the last
    // known directory.
    [[nodiscard]] QString currentDirectory() const;

    // True when the current/last session was started with admin=true
    // while this process was elevated (see class comment).
    [[nodiscard]] bool isElevatedSession() const;

    // Sends a `cd` command for `directory` to the running shell and, on
    // success, updates the tracked directory (emitting
    // directoryChanged()). Relative directories resolve against the
    // tracked directory. Returns false when no shell is running, the
    // target is not a directory, or the input could not be written.
    bool changeDirectory(const QString& directory);

    // Writes raw bytes to the shell (public counterpart of the private
    // writeBytes()); false when no session is running.
    bool sendInput(const QByteArray& bytes);

    // Writes `commandLine` followed by CRLF (any trailing CR/LF in the
    // argument is stripped first). The command is also scanned for
    // `cd`-style directory changes.
    bool sendCommandLine(const QString& commandLine);

    // True when this process token is elevated (Windows only).
    static bool currentProcessIsElevated();

    // Launches a detached shell window elevated via ShellExecuteExW with
    // the "runas" verb (UAC prompt). The shell gets its own console
    // window; its output is NOT captured by this widget. Returns false
    // when elevation was declined or the shell could not be started.
    // Windows only; always false elsewhere.
    static bool launchElevatedShell(const QString& directory, const QString& shellCommand = {});

    // Internal callbacks posted from the reader thread via a queued
    // QMetaObject::invokeMethod; do not call directly from other threads.
    void appendOutput(const QString& text);
    void notifyProcessExited(int exitCode);

signals:
    void started();
    void processExited(int exitCode);
    // The tracked shell directory changed: emitted once after a
    // successful start (with the effective start directory) and on every
    // later changeDirectory()/typed-cd update.
    void directoryChanged(const QString& directory);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    bool writeBytes(const QByteArray& bytes);
    void consoleSize(int& columns, int& rows) const;
    void updateConsoleSize();
    void shutdownSession();
    // Scans a submitted input line for cd-style directory changes and
    // updates the tracked directory (see class comment).
    void trackTypedCommand(const QString& line);
    // Stores `directory` (cleaned) as the tracked directory and emits
    // directoryChanged() when it actually changed.
    void updateTrackedDirectory(const QString& directory);

    QPlainTextEdit* m_output = nullptr;
    QLineEdit* m_inputEdit = nullptr;
    std::thread m_readerThread;
    std::thread m_exitThread; // waits on the process handle (EOF can lag exit)

    // Win32 HANDLE/HPCON values kept as void* so this header stays free of
    // windows.h; they are only dereferenced in TerminalWidget.cpp.
    void* m_processHandle = nullptr; // HANDLE, child shell process
    void* m_threadHandle = nullptr; // HANDLE, child primary thread
    void* m_pseudoconsole = nullptr; // HPCON
    void* m_inputWriteHandle = nullptr; // HANDLE, write end of input pipe (ours)
    void* m_outputReadHandle = nullptr; // HANDLE, read end of output pipe (ours)

    std::atomic<bool> m_stopping{false};
    bool m_started = false;
    bool m_exitNotified = false;
    QString m_currentDirectory; // tracked shell cwd (cleaned); see class comment
    QString m_shellCommand;     // resolved shell executable of the session
    bool m_adminRequested = false;
    bool m_adminEffective = false;
    int m_consoleColumns = 0;
    int m_consoleRows = 0;
};

} // namespace fc
