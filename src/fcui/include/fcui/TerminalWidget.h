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
// Lifecycle: construct, add to a layout/dock, then call start() once.
// The destructor terminates the shell and joins the reader thread, so the
// widget never outlives its background thread. Windows only: start()
// returns false when ConPTY is unavailable (pre-1809 Windows or non-Windows).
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

    // Internal callbacks posted from the reader thread via a queued
    // QMetaObject::invokeMethod; do not call directly from other threads.
    void appendOutput(const QString& text);
    void notifyProcessExited(int exitCode);

signals:
    void started();
    void processExited(int exitCode);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    bool writeBytes(const QByteArray& bytes);
    void consoleSize(int& columns, int& rows) const;
    void updateConsoleSize();
    void shutdownSession();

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
    int m_consoleColumns = 0;
    int m_consoleRows = 0;
};

} // namespace fc
