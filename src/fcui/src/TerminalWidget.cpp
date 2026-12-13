#include "fcui/TerminalWidget.h"

#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QResizeEvent>
#include <QScrollBar>
#include <QShowEvent>
#include <QStringDecoder>
#include <QTextCursor>
#include <QVBoxLayout>

#include <algorithm>
#include <string>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace fc {
namespace {

#ifdef Q_OS_WIN
// Tiny state machine that strips ANSI/VT escape sequences from shell
// output before it reaches the plain-text display: CSI sequences
// (ESC [ ... final byte), OSC sequences (ESC ] ... terminated by BEL or
// ST) and the remaining two/three byte ESC sequences used by cmd.exe and
// friends. State persists across chunks, so a sequence split between two
// pipe reads is still consumed correctly. Other C0 controls except \t and
// \n are dropped -- notably \r, which would otherwise only duplicate the
// CRLF line endings conhost emits; bare-\r progress redraws therefore
// appear as concatenated text. Colours, cursor addressing and any other
// terminal rendering are lost by design in this MVP.
class AnsiStripper final
{
public:
    QString feed(const QString& text)
    {
        QString result;
        result.reserve(text.size());
        for (const QChar ch : text)
        {
            const auto code = static_cast<quint32>(ch.unicode());
            switch (m_state)
            {
            case State::Ground:
                if (code == 0x1B)
                {
                    m_state = State::Escape;
                }
                else if (ch == u'\n' || ch == u'\t')
                {
                    result.append(ch);
                }
                else if (code >= 0x20 && code != 0x7F)
                {
                    result.append(ch);
                }
                break;
            case State::Escape:
                if (ch == u'[')
                {
                    m_state = State::Csi;
                }
                else if (ch == u']')
                {
                    m_state = State::Osc;
                }
                else if (ch == u'(' || ch == u')' || ch == u'#')
                {
                    m_state = State::EscapeIntermediate;
                }
                else if (code == 0x1B)
                {
                    m_state = State::Escape;
                }
                else
                {
                    m_state = State::Ground; // consumed a two-byte sequence
                }
                break;
            case State::Csi:
                if (code == 0x1B)
                {
                    m_state = State::Escape;
                }
                else if (code >= 0x40 && code <= 0x7E)
                {
                    m_state = State::Ground; // final byte of the sequence
                }
                break;
            case State::Osc:
                if (code == 0x07)
                {
                    m_state = State::Ground; // BEL terminates OSC
                }
                else if (code == 0x1B)
                {
                    m_state = State::OscEscape;
                }
                break;
            case State::OscEscape:
                if (ch == u'\\')
                {
                    m_state = State::Ground; // ST terminates OSC
                }
                else if (ch == u'[')
                {
                    m_state = State::Csi;
                }
                else if (ch == u']')
                {
                    m_state = State::Osc;
                }
                else if (code != 0x1B)
                {
                    m_state = State::Ground;
                }
                break;
            case State::EscapeIntermediate:
                m_state = State::Ground; // consumed the sequence's last byte
                break;
            }
        }
        return result;
    }

private:
    enum class State
    {
        Ground,
        Escape,
        Csi,
        Osc,
        OscEscape,
        EscapeIntermediate,
    };

    State m_state = State::Ground;
};

template <typename Handle>
void closeHandle(Handle& handle) noexcept
{
    if (handle != nullptr)
    {
        CloseHandle(reinterpret_cast<HANDLE>(handle));
        handle = nullptr;
    }
}

// True when the current process token is elevated (an administrator
// token). Used for the admin-session bookkeeping on TerminalWidget;
// elevation of just the shell inside ConPTY is not possible (see the
// header comment).
bool currentProcessElevatedWin()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
    {
        return false;
    }
    TOKEN_ELEVATION elevation{};
    DWORD returned = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &returned);
    CloseHandle(token);
    return ok != FALSE && elevation.TokenIsElevated != 0;
}
#endif // Q_OS_WIN

} // namespace

TerminalWidget::TerminalWidget(QWidget* parent)
    : QWidget(parent)
    , m_output(new QPlainTextEdit(this))
    , m_inputEdit(new QLineEdit(this))
{
    const QFont monoFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    m_output->setFont(monoFont);
    m_output->setReadOnly(true);
    m_output->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_output->setMaximumBlockCount(10000); // bound scrollback memory
    m_output->setPlaceholderText(tr("Terminal output"));

    m_inputEdit->setFont(monoFont);
    m_inputEdit->setPlaceholderText(tr("Type a command and press Enter"));
    m_inputEdit->setEnabled(false); // enabled by start() once a shell runs
    m_inputEdit->installEventFilter(this);
    connect(m_inputEdit, &QLineEdit::returnPressed, this, [this] {
        const QString text = m_inputEdit->text();
        QByteArray line = text.toUtf8();
        line.append("\r\n");
        m_inputEdit->clear();
        trackTypedCommand(text); // keep the tracked cwd in sync (cd lines)
        writeBytes(line);
    });

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_output, 1);
    layout->addWidget(m_inputEdit);
}

TerminalWidget::~TerminalWidget()
{
    shutdownSession();
}

bool TerminalWidget::start(const QString& workingDirectory, const QString& shellCommand)
{
#ifdef Q_OS_WIN
    if (m_started)
    {
        return false; // one session per widget (see header)
    }

    QString shellPath = shellCommand.trimmed();
    if (shellPath.isEmpty())
    {
        shellPath = qEnvironmentVariable("ComSpec");
        if (shellPath.isEmpty())
        {
            shellPath = QStringLiteral("cmd.exe");
        }
    }

    QString effectiveDirectory = QDir::homePath();
    if (!workingDirectory.isEmpty())
    {
        const QString absolute = QFileInfo(workingDirectory).absoluteFilePath();
        if (QFileInfo(absolute).isDir())
        {
            effectiveDirectory = absolute;
        }
    }

    int columns = 120;
    int rows = 30;
    consoleSize(columns, rows);
    const COORD size{static_cast<SHORT>(columns), static_cast<SHORT>(rows)};

    // Pipes between us and the pseudoconsole: we write inputWrite, the
    // pseudoconsole reads inputRead; mirrored for output. Non-inheritable:
    // CreatePseudoConsole duplicates the child ends into conhost, and the
    // shell must never inherit the raw pipe ends directly (they are not
    // console handles; see the startup-info comment below).
    SECURITY_ATTRIBUTES security{};
    security.nLength = static_cast<DWORD>(sizeof(security));
    security.bInheritHandle = FALSE;

    HANDLE inputRead = nullptr;
    HANDLE inputWrite = nullptr;
    HANDLE outputRead = nullptr;
    HANDLE outputWrite = nullptr;
    if (!CreatePipe(&inputRead, &inputWrite, &security, 0) ||
        !CreatePipe(&outputRead, &outputWrite, &security, 0))
    {
        closeHandle(inputRead);
        closeHandle(inputWrite);
        closeHandle(outputRead);
        closeHandle(outputWrite);
        return false;
    }

    HPCON pseudoconsole = nullptr;
    const HRESULT ptyResult = CreatePseudoConsole(size, inputRead, outputWrite, 0, &pseudoconsole);
    if (FAILED(ptyResult) || pseudoconsole == nullptr)
    {
        closeHandle(inputRead);
        closeHandle(inputWrite);
        closeHandle(outputRead);
        closeHandle(outputWrite);
        return false;
    }

    // Startup info for the pseudoconsole child. STARTF_USESTDHANDLES is set
    // but all three standard handles are deliberately left null: the flag
    // stops the child duplicating this process's standard handles (which
    // may be redirected pipes/files, and the kernel only substitutes
    // inherited *console* handles for a pseudoconsole), while the
    // PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE attribute below makes conhost
    // supply real console handles as the child's stdin/stdout/stderr.
    // Pointing the standard handles at the raw pipe ends instead would
    // give the shell a plain pipe as stdin: GetConsoleMode fails on it,
    // cmd.exe treats its input as redirected, and the shell and conhost
    // race each other reading the same input pipe, so typed lines are
    // consumed by conhost's console input buffer but never executed.
    STARTUPINFOEXW startupInfoEx{};
    startupInfoEx.StartupInfo.cb = static_cast<DWORD>(sizeof(startupInfoEx));
    startupInfoEx.StartupInfo.dwFlags |= STARTF_USESTDHANDLES;

    bool attributesOk = false;
    bool attributeListInitialized = false;
    SIZE_T attributeListSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeListSize);
    if (attributeListSize > 0)
    {
        startupInfoEx.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(
            HeapAlloc(GetProcessHeap(), 0, attributeListSize));
        if (startupInfoEx.lpAttributeList != nullptr &&
            InitializeProcThreadAttributeList(startupInfoEx.lpAttributeList, 1, 0, &attributeListSize))
        {
            attributeListInitialized = true;
            // Pseudoconsole attribute only: no HANDLE_LIST. The child must
            // not inherit the pipe ends; conhost hands it console handles
            // for the pseudoconsole session instead.
            attributesOk = UpdateProcThreadAttribute(startupInfoEx.lpAttributeList, 0,
                                                     PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, pseudoconsole,
                                                     sizeof(pseudoconsole), nullptr, nullptr);
        }
    }

    // No arguments (see header): the command line is just the quoted shell.
    const std::wstring applicationName = QDir::toNativeSeparators(shellPath).toStdWString();
    std::wstring commandLine = applicationName;
    if (commandLine.find(L' ') != std::wstring::npos)
    {
        commandLine = L"\"" + commandLine + L"\"";
    }
    const std::wstring currentDirectory = QDir::toNativeSeparators(effectiveDirectory).toStdWString();

    PROCESS_INFORMATION processInfo{};
    bool created = false;
    if (attributesOk)
    {
        // bInheritHandles FALSE (as in Microsoft's pseudoconsole sample):
        // nothing is inherited; the null standard handles above plus the
        // pseudoconsole attribute give the child fresh console handles.
        // The parent closes its copies of the child ends right after.
        created = CreateProcessW(applicationName.c_str(), commandLine.data(), nullptr, nullptr, FALSE,
                                 EXTENDED_STARTUPINFO_PRESENT, nullptr, currentDirectory.c_str(),
                                 &startupInfoEx.StartupInfo, &processInfo);
    }

    if (startupInfoEx.lpAttributeList != nullptr)
    {
        if (attributeListInitialized)
        {
            DeleteProcThreadAttributeList(startupInfoEx.lpAttributeList);
        }
        HeapFree(GetProcessHeap(), 0, startupInfoEx.lpAttributeList);
        startupInfoEx.lpAttributeList = nullptr;
    }

    // The pseudoconsole owns its duplicates of the child pipe ends now;
    // ours must go or the output pipe never reaches EOF.
    CloseHandle(inputRead);
    CloseHandle(outputWrite);

    if (!created)
    {
        ClosePseudoConsole(pseudoconsole);
        closeHandle(inputWrite);
        closeHandle(outputRead);
        return false;
    }

    m_pseudoconsole = pseudoconsole;
    m_inputWriteHandle = inputWrite;
    m_outputReadHandle = outputRead;
    m_processHandle = processInfo.hProcess;
    m_threadHandle = processInfo.hThread;
    m_consoleColumns = columns;
    m_consoleRows = rows;
    m_currentDirectory = QDir::cleanPath(effectiveDirectory);
    m_shellCommand = shellPath;
    m_stopping.store(false, std::memory_order_relaxed);
    m_exitNotified = false;
    m_started = true;
    m_inputEdit->setEnabled(true);
    if (isVisible())
    {
        m_inputEdit->setFocus();
    }

    // Reader thread: blocking ReadFile on the output pipe, never touching
    // widgets directly. Decoded/filtered text is posted back queued behind
    // a QPointer guard. The destructor terminates the process and closes
    // the pseudoconsole before joining, which unblocks the read; the
    // member atomic is therefore alive for the thread's whole life.
    const QPointer<TerminalWidget> guard(this);
    const HANDLE outputReadHandle = outputRead;
    const HANDLE processHandle = processInfo.hProcess;
    std::atomic<bool>* stopping = &m_stopping;
    try
    {
        m_readerThread = std::thread([guard, outputReadHandle, processHandle, stopping] {
            AnsiStripper stripper;
            QStringDecoder decoder(QStringDecoder::Utf8);
            char buffer[4096];
            while (!stopping->load(std::memory_order_relaxed))
            {
                DWORD bytesRead = 0;
                if (!ReadFile(outputReadHandle, buffer, sizeof(buffer), &bytesRead, nullptr) ||
                    bytesRead == 0)
                {
                    break; // EOF (or broken pipe during shutdown)
                }
                const QString decoded =
                    decoder.decode(QByteArray(buffer, static_cast<qsizetype>(bytesRead)));
                const QString filtered = stripper.feed(decoded);
                if (!guard)
                {
                    break;
                }
                if (filtered.isEmpty())
                {
                    continue;
                }
                QMetaObject::invokeMethod(
                    guard.data(),
                    [guard, filtered] {
                        if (guard)
                        {
                            guard->appendOutput(filtered);
                        }
                    },
                    Qt::QueuedConnection);
            }

            // EOF normally follows shell exit; waiting here cannot hang
            // shutdown because the destructor terminates the process
            // before joining this thread.
            DWORD exitCode = 0;
            if (processHandle != nullptr)
            {
                WaitForSingleObject(processHandle, INFINITE);
                if (!GetExitCodeProcess(processHandle, &exitCode))
                {
                    exitCode = 0;
                }
            }
            if (stopping->load(std::memory_order_relaxed) || !guard)
            {
                return; // shutting down (or widget gone): stay silent
            }
            QMetaObject::invokeMethod(
                guard.data(),
                [guard, exitCode] {
                    if (guard)
                    {
                        guard->notifyProcessExited(static_cast<int>(exitCode));
                    }
                },
                Qt::QueuedConnection);
        });

        // The output pipe may never reach EOF promptly after the shell
        // exits (conhost can keep it open), so watch the process handle
        // directly and report exit from there; notifyProcessExited is
        // idempotent against the reader thread's own notification.
        m_exitThread = std::thread([guard, processHandle, stopping] {
            if (processHandle == nullptr)
            {
                return;
            }
            WaitForSingleObject(processHandle, INFINITE);
            DWORD exitCode = 0;
            GetExitCodeProcess(processHandle, &exitCode);
            if (stopping->load(std::memory_order_relaxed) || !guard)
            {
                return;
            }
            QMetaObject::invokeMethod(
                guard.data(),
                [guard, exitCode] {
                    if (guard)
                    {
                        guard->notifyProcessExited(static_cast<int>(exitCode));
                    }
                },
                Qt::QueuedConnection);
        });
    }
    catch (...)
    {
        shutdownSession();
        return false;
    }

    emit started();
    emit directoryChanged(m_currentDirectory);
    return true;
#else
    Q_UNUSED(workingDirectory);
    Q_UNUSED(shellCommand);
    return false;
#endif
}

bool TerminalWidget::startInDirectory(const QString& directory, bool admin, const QString& shellCommand)
{
    // Set before start() so started() handlers already observe the final
    // elevation state; shutdownSession() resets them, and a failed start
    // clears them again below. True elevation of just the shell is
    // impossible from an unelevated host (see header comment): the
    // session then starts unelevated with m_adminEffective == false.
    m_adminRequested = admin;
    m_adminEffective = admin && currentProcessIsElevated();
    if (start(directory, shellCommand))
    {
        return true;
    }
    m_adminRequested = false;
    m_adminEffective = false;
    return false;
}

void TerminalWidget::stop()
{
    shutdownSession();
}

bool TerminalWidget::isRunning() const
{
    return m_started && !m_exitNotified;
}

QString TerminalWidget::currentDirectory() const
{
    return m_currentDirectory;
}

bool TerminalWidget::isElevatedSession() const
{
    return m_adminEffective;
}

bool TerminalWidget::currentProcessIsElevated()
{
#ifdef Q_OS_WIN
    return currentProcessElevatedWin();
#else
    return false;
#endif
}

bool TerminalWidget::launchElevatedShell(const QString& directory, const QString& shellCommand)
{
#ifdef Q_OS_WIN
    QString shellPath = shellCommand.trimmed();
    if (shellPath.isEmpty())
    {
        shellPath = qEnvironmentVariable("ComSpec");
        if (shellPath.isEmpty())
        {
            shellPath = QStringLiteral("cmd.exe");
        }
    }
    QString effectiveDirectory = QDir::homePath();
    if (!directory.isEmpty())
    {
        const QString absolute = QFileInfo(directory).absoluteFilePath();
        if (QFileInfo(absolute).isDir())
        {
            effectiveDirectory = absolute;
        }
    }
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS;
    info.lpVerb = L"runas";
    const std::wstring application = QDir::toNativeSeparators(shellPath).toStdWString();
    const std::wstring workingDirectory = QDir::toNativeSeparators(effectiveDirectory).toStdWString();
    info.lpFile = application.c_str();
    info.lpDirectory = workingDirectory.c_str();
    info.nShow = SW_SHOW;
    if (::ShellExecuteExW(&info))
    {
        if (info.hProcess != nullptr)
        {
            CloseHandle(info.hProcess);
        }
        return true;
    }
    return false;
#else
    Q_UNUSED(directory);
    Q_UNUSED(shellCommand);
    return false;
#endif
}

bool TerminalWidget::changeDirectory(const QString& directory)
{
    if (!isRunning() || directory.trimmed().isEmpty())
    {
        return false;
    }
    const QString resolved = QFileInfo(directory).isAbsolute()
        ? QDir::cleanPath(directory)
        : QDir::cleanPath(QDir(m_currentDirectory).filePath(directory));
    if (!QFileInfo(resolved).isDir())
    {
        return false;
    }
    const bool powerShell = m_shellCommand.contains(QStringLiteral("powershell"), Qt::CaseInsensitive) ||
                            m_shellCommand.contains(QStringLiteral("pwsh"), Qt::CaseInsensitive);
    QString command;
    if (powerShell)
    {
        QString escaped = resolved;
        escaped.replace(QLatin1Char('\''), QStringLiteral("''")); // PowerShell single-quote escape
        command = QStringLiteral("Set-Location -LiteralPath '%1'").arg(escaped);
    }
    else
    {
        // cmd.exe: /d also switches the drive. Double quotes cannot occur
        // in a Windows path, so no escaping is needed beyond removal.
        QString escaped = resolved;
        escaped.remove(QLatin1Char('"'));
        command = QStringLiteral("cd /d \"%1\"").arg(escaped);
    }
    if (!sendCommandLine(command))
    {
        return false;
    }
    updateTrackedDirectory(resolved);
    return true;
}

bool TerminalWidget::sendInput(const QByteArray& bytes)
{
    return writeBytes(bytes);
}

bool TerminalWidget::sendCommandLine(const QString& commandLine)
{
    QString line = commandLine;
    while (line.endsWith(QLatin1Char('\n')) || line.endsWith(QLatin1Char('\r')))
    {
        line.chop(1);
    }
    trackTypedCommand(line);
    QByteArray bytes = line.toUtf8();
    bytes.append("\r\n");
    return writeBytes(bytes);
}

void TerminalWidget::trackTypedCommand(const QString& line)
{
    if (m_currentDirectory.isEmpty())
    {
        return;
    }
    const QString trimmed = line.trimmed();
    if (trimmed.isEmpty())
    {
        return;
    }
    int verbEnd = 0;
    while (verbEnd < trimmed.size() && !trimmed.at(verbEnd).isSpace())
    {
        ++verbEnd;
    }
    const QString verb = trimmed.left(verbEnd).toLower();
    if (verb != QStringLiteral("cd") && verb != QStringLiteral("chdir") && verb != QStringLiteral("sl") &&
        verb != QStringLiteral("set-location") && verb != QStringLiteral("pushd"))
    {
        return;
    }
    QString rest = trimmed.mid(verbEnd).trimmed();
    // Strip the flag forms: cmd "cd /d <dir>", PowerShell
    // "Set-Location -LiteralPath <dir>" / "-Path <dir>".
    while (!rest.isEmpty())
    {
        if (rest.startsWith(QStringLiteral("/d "), Qt::CaseInsensitive))
        {
            rest = rest.mid(3).trimmed();
            continue;
        }
        if (rest.startsWith(QStringLiteral("-LiteralPath "), Qt::CaseInsensitive))
        {
            rest = rest.mid(13).trimmed();
            continue;
        }
        if (rest.startsWith(QStringLiteral("-Path "), Qt::CaseInsensitive))
        {
            rest = rest.mid(6).trimmed();
            continue;
        }
        break;
    }
    if (rest.size() >= 2 && rest.front() == QLatin1Char('"') && rest.back() == QLatin1Char('"'))
    {
        rest = rest.mid(1, rest.size() - 2);
    }
    else if (rest.size() >= 2 && rest.front() == QLatin1Char('\'') && rest.back() == QLatin1Char('\''))
    {
        rest = rest.mid(1, rest.size() - 2);
    }
    rest = rest.trimmed();
    if (rest.isEmpty() || rest.contains(QLatin1Char('%')) || rest.contains(QLatin1Char('$')))
    {
        return; // bare `cd` prints the cwd; %VAR%/${...} cannot be resolved here
    }
    QString target = rest;
    if (target == QStringLiteral("~"))
    {
        target = QDir::homePath();
    }
    else if (target.startsWith(QStringLiteral("~/")) || target.startsWith(QStringLiteral("~\\")))
    {
        target = QDir::homePath() + target.mid(1);
    }
    const QString resolved = QFileInfo(target).isAbsolute()
        ? QDir::cleanPath(target)
        : QDir::cleanPath(QDir(m_currentDirectory).filePath(target));
    if (QFileInfo(resolved).isDir())
    {
        updateTrackedDirectory(resolved);
    }
}

void TerminalWidget::updateTrackedDirectory(const QString& directory)
{
    const QString cleaned = QDir::cleanPath(directory);
    if (cleaned == m_currentDirectory)
    {
        return;
    }
    m_currentDirectory = cleaned;
    emit directoryChanged(m_currentDirectory);
}

void TerminalWidget::appendOutput(const QString& text)
{
    if (text.isEmpty() || m_output == nullptr)
    {
        return;
    }
    QScrollBar* bar = m_output->verticalScrollBar();
    const bool wasAtBottom = bar == nullptr || bar->value() >= bar->maximum();

    QTextCursor cursor = m_output->textCursor();
    cursor.movePosition(QTextCursor::End);
    m_output->setTextCursor(cursor);
    m_output->insertPlainText(text);

    if (wasAtBottom)
    {
        m_output->ensureCursorVisible();
        if (bar != nullptr)
        {
            bar->setValue(bar->maximum());
        }
    }
}

void TerminalWidget::notifyProcessExited(int exitCode)
{
    if (m_exitNotified)
    {
        return;
    }
    m_exitNotified = true;
    if (m_inputEdit != nullptr)
    {
        m_inputEdit->setEnabled(false);
    }
    if (m_output != nullptr)
    {
        m_output->appendPlainText(tr("[Process exited with code %1]").arg(exitCode));
    }
    emit processExited(exitCode);
}

void TerminalWidget::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    updateConsoleSize();
}

void TerminalWidget::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (m_inputEdit != nullptr)
    {
        m_inputEdit->setFocus();
    }
}

bool TerminalWidget::eventFilter(QObject* watched, QEvent* event)
{
    // Ctrl+C in the input line interrupts the foreground command instead of
    // copying (single-line inputs, so there is no selection worth copying).
    if (watched == m_inputEdit && event->type() == QEvent::KeyPress)
    {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (keyEvent->key() == Qt::Key_C && keyEvent->modifiers() == Qt::ControlModifier)
        {
            writeBytes(QByteArray("\x03", 1));
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

bool TerminalWidget::writeBytes(const QByteArray& bytes)
{
#ifdef Q_OS_WIN
    if (bytes.isEmpty() || m_inputWriteHandle == nullptr)
    {
        return false;
    }
    const HANDLE handle = static_cast<HANDLE>(m_inputWriteHandle);
    qsizetype offset = 0;
    while (offset < bytes.size())
    {
        const auto chunk = static_cast<DWORD>(bytes.size() - offset);
        DWORD written = 0;
        const BOOL writeOk = WriteFile(handle, bytes.constData() + offset, chunk, &written, nullptr);
        if (!writeOk || written == 0)
        {
            return false;
        }
        offset += static_cast<qsizetype>(written);
    }
    return true;
#else
    Q_UNUSED(bytes);
    return false;
#endif
}

void TerminalWidget::consoleSize(int& columns, int& rows) const
{
    columns = 120;
    rows = 30;
    if (width() <= 0 || height() <= 0 || m_output == nullptr)
    {
        return;
    }
    const QFontMetrics metrics(m_output->font());
    const int charWidth = std::max(1, metrics.averageCharWidth());
    const int charHeight = std::max(1, metrics.lineSpacing());
    const int calculatedColumns = width() / charWidth;
    const int calculatedRows = height() / charHeight;
    if (calculatedColumns > 0 && calculatedRows > 0)
    {
        columns = std::clamp(calculatedColumns, 10, 1000);
        rows = std::clamp(calculatedRows, 5, 1000);
    }
}

void TerminalWidget::updateConsoleSize()
{
#ifdef Q_OS_WIN
    if (m_pseudoconsole == nullptr)
    {
        return;
    }
    int columns = 0;
    int rows = 0;
    consoleSize(columns, rows);
    if (columns == m_consoleColumns && rows == m_consoleRows)
    {
        return;
    }
    const COORD size{static_cast<SHORT>(columns), static_cast<SHORT>(rows)};
    if (SUCCEEDED(ResizePseudoConsole(static_cast<HPCON>(m_pseudoconsole), size)))
    {
        m_consoleColumns = columns;
        m_consoleRows = rows;
    }
#endif
}

void TerminalWidget::shutdownSession()
{
    if (!m_started && m_pseudoconsole == nullptr && m_processHandle == nullptr &&
        !m_readerThread.joinable() && !m_exitThread.joinable())
    {
        return;
    }
    m_stopping.store(true, std::memory_order_relaxed);

#ifdef Q_OS_WIN
    // Terminate first, then close the pseudoconsole: together they unblock
    // the reader whether it is parked in ReadFile or in the exit wait.
    // Closing the read handle alone would not reliably do that.
    // TerminateProcess on an already-exited shell simply fails.
    if (m_processHandle != nullptr)
    {
        TerminateProcess(static_cast<HANDLE>(m_processHandle), 1);
    }
    if (m_pseudoconsole != nullptr)
    {
        ClosePseudoConsole(static_cast<HPCON>(m_pseudoconsole));
        m_pseudoconsole = nullptr;
    }
    closeHandle(m_inputWriteHandle);
#endif

    if (m_readerThread.joinable())
    {
        m_readerThread.join();
    }
    if (m_exitThread.joinable())
    {
        m_exitThread.join();
    }

#ifdef Q_OS_WIN
    // Only now is it safe to close the handle the reader was reading.
    closeHandle(m_outputReadHandle);
    closeHandle(m_inputWriteHandle);
    closeHandle(m_processHandle);
    closeHandle(m_threadHandle);
#endif

    m_started = false;
    m_adminRequested = false;
    m_adminEffective = false;
    if (m_inputEdit != nullptr)
    {
        m_inputEdit->setEnabled(false);
    }
}

} // namespace fc
