#include "fcwin/FileDialogNavigator.h"

#include "fcwin/ExplorerIntegration.h"

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

namespace fc::win {
namespace {

constexpr int kFileNameControlId = 1148; // 0x047C
constexpr int kMaxWindowTextLength = 4 * 1024 * 1024;
constexpr qsizetype kAddressBarDelayMs = 80;
// BFFM_SETSELECTIONW from shlobj_core.h: wParam == TRUE selects lParam as a path string.
constexpr UINT kBrowseForFolderSetSelection = static_cast<UINT>(WM_USER) + 103u;

HWND toHwnd(quintptr value)
{
    return reinterpret_cast<HWND>(value);
}

QString windowClassName(HWND hwnd)
{
    wchar_t buffer[128]{};
    const int length = GetClassNameW(hwnd, buffer, static_cast<int>(sizeof(buffer) / sizeof(buffer[0])));
    if (length <= 0)
    {
        return {};
    }
    return QString::fromWCharArray(buffer, static_cast<qsizetype>(length));
}

bool hasClassName(HWND hwnd, const wchar_t* name)
{
    return windowClassName(hwnd).compare(QString::fromWCharArray(name), Qt::CaseInsensitive) == 0;
}

bool isEditControl(HWND hwnd)
{
    return hasClassName(hwnd, L"Edit");
}

bool isButtonControl(HWND hwnd)
{
    return hasClassName(hwnd, L"Button");
}

struct EditSearchContext
{
    HWND found = nullptr;
};

BOOL CALLBACK findAnyEditProc(HWND child, LPARAM lParam)
{
    auto* context = reinterpret_cast<EditSearchContext*>(lParam);
    if (isEditControl(child))
    {
        context->found = child;
        return FALSE;
    }
    return TRUE;
}

HWND findEditDescendant(HWND parent)
{
    EditSearchContext context;
    EnumChildWindows(parent, findAnyEditProc, reinterpret_cast<LPARAM>(&context));
    return context.found;
}

BOOL CALLBACK findVisibleEnabledEditProc(HWND child, LPARAM lParam)
{
    auto* context = reinterpret_cast<EditSearchContext*>(lParam);
    if (isEditControl(child) && IsWindowVisible(child) != FALSE && IsWindowEnabled(child) != FALSE)
    {
        context->found = child;
        return FALSE;
    }
    return TRUE;
}

HWND findVisibleEnabledEditDescendant(HWND parent)
{
    EditSearchContext context;
    EnumChildWindows(parent, findVisibleEnabledEditProc, reinterpret_cast<LPARAM>(&context));
    return context.found;
}

BOOL CALLBACK findEditWithIdProc(HWND child, LPARAM lParam)
{
    auto* context = reinterpret_cast<EditSearchContext*>(lParam);
    if (GetDlgCtrlID(child) == kFileNameControlId && isEditControl(child))
    {
        context->found = child;
        return FALSE;
    }
    return TRUE;
}

BOOL CALLBACK findEditUnderIdProc(HWND child, LPARAM lParam)
{
    auto* context = reinterpret_cast<EditSearchContext*>(lParam);
    if (GetDlgCtrlID(child) != kFileNameControlId)
    {
        return TRUE;
    }
    if (isEditControl(child))
    {
        context->found = child;
        return FALSE;
    }
    const HWND edit = findEditDescendant(child);
    if (edit != nullptr)
    {
        context->found = edit;
        return FALSE;
    }
    return TRUE;
}

BOOL CALLBACK findEditUnderComboProc(HWND child, LPARAM lParam)
{
    auto* context = reinterpret_cast<EditSearchContext*>(lParam);
    if (!hasClassName(child, L"ComboBoxEx32") && !hasClassName(child, L"ComboBox"))
    {
        return TRUE;
    }
    const HWND edit = findVisibleEnabledEditDescendant(child);
    if (edit != nullptr)
    {
        context->found = edit;
        return FALSE;
    }
    return TRUE;
}

HWND findFileNameEdit(HWND dialog)
{
    // 1. Preferred: an Edit control with the File name control ID (1148).
    EditSearchContext byEditId;
    EnumChildWindows(dialog, findEditWithIdProc, reinterpret_cast<LPARAM>(&byEditId));
    if (byEditId.found != nullptr)
    {
        return byEditId.found;
    }

    // 2. A control with ID 1148 (usually ComboBoxEx32) with an Edit descendant.
    EditSearchContext byId;
    EnumChildWindows(dialog, findEditUnderIdProc, reinterpret_cast<LPARAM>(&byId));
    if (byId.found != nullptr)
    {
        return byId.found;
    }

    // 3. Fallback: a visible, enabled Edit inside a ComboBoxEx32 / ComboBox.
    EditSearchContext byCombo;
    EnumChildWindows(dialog, findEditUnderComboProc, reinterpret_cast<LPARAM>(&byCombo));
    return byCombo.found;
}

BOOL CALLBACK findOkButtonProc(HWND child, LPARAM lParam)
{
    auto* context = reinterpret_cast<EditSearchContext*>(lParam);
    if (GetDlgCtrlID(child) == IDOK && isButtonControl(child))
    {
        context->found = child;
        return FALSE;
    }
    return TRUE;
}

bool isUsableOkButton(HWND button)
{
    return button != nullptr && IsWindow(button) != FALSE && isButtonControl(button);
}

HWND findOkButton(HWND dialog)
{
    const HWND direct = GetDlgItem(dialog, IDOK);
    if (isUsableOkButton(direct))
    {
        return direct;
    }
    EditSearchContext context;
    EnumChildWindows(dialog, findOkButtonProc, reinterpret_cast<LPARAM>(&context));
    return context.found;
}

BOOL CALLBACK findLegacyBrowseForFolderProc(HWND child, LPARAM lParam)
{
    auto* found = reinterpret_cast<bool*>(lParam);
    if (hasClassName(child, L"SHBrowseForFolder ShellNameSpace Control"))
    {
        *found = true;
        return FALSE;
    }
    return TRUE;
}

bool hasLegacyBrowseForFolderControl(HWND dialog)
{
    bool found = false;
    EnumChildWindows(dialog, findLegacyBrowseForFolderProc, reinterpret_cast<LPARAM>(&found));
    return found;
}

bool isAsciiAlpha(QChar ch)
{
    const ushort code = ch.unicode();
    return (code >= 'A' && code <= 'Z') || (code >= 'a' && code <= 'z');
}

bool isNavigableFolderPathImpl(const QString& path, QString* normalizedPath)
{
    if (path.isEmpty())
    {
        return false;
    }

    for (const QChar ch : path)
    {
        const ushort code = ch.unicode();
        if (code < 0x20 || code == 0x7F)
        {
            return false;
        }
        if (ch == QLatin1Char('<') || ch == QLatin1Char('>') || ch == QLatin1Char('"')
            || ch == QLatin1Char('|') || ch == QLatin1Char('?') || ch == QLatin1Char('*'))
        {
            return false;
        }
    }
    if (path.contains(QStringLiteral("://")) || ExplorerIntegration::isShellNamespacePath(path))
    {
        return false;
    }

    QString normalized = path;
    normalized.replace(QLatin1Char('/'), QLatin1Char('\\'));
    if (normalized.startsWith(QStringLiteral("\\\\?\\"))
        || normalized.startsWith(QStringLiteral("\\\\.\\"))
        || normalized.startsWith(QStringLiteral("\\??\\")))
    {
        return false;
    }

    const bool isDrivePath = normalized.size() >= 3 && isAsciiAlpha(normalized.at(0))
                             && normalized.at(1) == QLatin1Char(':')
                             && normalized.at(2) == QLatin1Char('\\');
    if (isDrivePath)
    {
        if (normalized.indexOf(QLatin1Char(':'), 2) >= 0)
        {
            return false;
        }
    }
    else
    {
        if (!normalized.startsWith(QStringLiteral("\\\\")) || normalized.contains(QLatin1Char(':')))
        {
            return false;
        }
        const qsizetype serverEnd = normalized.indexOf(QLatin1Char('\\'), 2);
        if (serverEnd <= 2)
        {
            return false;
        }
        const qsizetype shareStart = serverEnd + 1;
        const qsizetype shareEnd = normalized.indexOf(QLatin1Char('\\'), shareStart);
        const qsizetype shareLength = (shareEnd < 0 ? normalized.size() : shareEnd) - shareStart;
        if (shareLength <= 0)
        {
            return false;
        }
    }

    // Reject components ending in a space or dot (".", "..", "name ", "name.").
    const QStringList components = normalized.split(QLatin1Char('\\'));
    for (const QString& component : components)
    {
        if (component.isEmpty())
        {
            continue;
        }
        const QChar last = component.back();
        if (last == QLatin1Char(' ') || last == QLatin1Char('.'))
        {
            return false;
        }
    }

    if (normalizedPath != nullptr)
    {
        *normalizedPath = normalized;
    }
    return QFileInfo(normalized).isDir();
}

QString folderPathWithTrailingSeparator(const QString& targetPath)
{
    QString path = QDir::toNativeSeparators(targetPath);
    while (path.endsWith(QLatin1Char('\\')))
    {
        path.chop(1);
    }
    path += QLatin1Char('\\');
    return path;
}

QString folderPathWithoutTrailingSeparator(const QString& targetPath)
{
    QString path = QDir::toNativeSeparators(targetPath);
    while (path.size() > 3 && path.endsWith(QLatin1Char('\\')))
    {
        path.chop(1);
    }
    return path;
}

QString readWindowText(HWND hwnd)
{
    const LRESULT lengthResult = SendMessageW(hwnd, WM_GETTEXTLENGTH, 0, 0);
    if (lengthResult <= 0 || lengthResult > kMaxWindowTextLength)
    {
        return {};
    }
    const std::size_t capacity = static_cast<std::size_t>(lengthResult) + 1;
    std::vector<wchar_t> buffer(capacity, L'\0');
    const LRESULT copied = SendMessageW(hwnd, WM_GETTEXT, static_cast<WPARAM>(capacity),
                                        reinterpret_cast<LPARAM>(buffer.data()));
    if (copied <= 0)
    {
        return {};
    }
    const LRESULT count = std::min<LRESULT>(copied, static_cast<LRESULT>(capacity - 1));
    return QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(count));
}

LPARAM textLParam(const QString& text)
{
    if (text.isEmpty())
    {
        return reinterpret_cast<LPARAM>(L"");
    }
    return reinterpret_cast<LPARAM>(text.utf16());
}

bool selectLegacyBrowseFolder(HWND dialog, const QString& targetPath)
{
    const QString path = folderPathWithoutTrailingSeparator(targetPath);
    if (path.isEmpty())
    {
        return false;
    }

    DWORD processId = 0;
    GetWindowThreadProcessId(dialog, &processId);
    if (processId == 0)
    {
        return false;
    }

    if (processId == GetCurrentProcessId())
    {
        // Same process: the local UTF-16 buffer is directly readable by the dialog.
        DWORD_PTR result = 0;
        const LRESULT sent = SendMessageTimeoutW(dialog,
                                                 kBrowseForFolderSetSelection,
                                                 static_cast<WPARAM>(TRUE),
                                                 textLParam(path),
                                                 SMTO_ABORTIFHUNG,
                                                 2000,
                                                 &result);
        return sent != 0;
    }

    // Cross-process: BFFM_SETSELECTIONW is >= WM_USER and is not marshalled
    // by USER32, so lParam must point into the target process's address space.
    HANDLE process = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
                                 FALSE,
                                 processId);
    if (process == nullptr)
    {
        return false;
    }

    // Only a 32-bit (WOW64) target on 64-bit Windows needs the remote address
    // to fit in 32 bits; a native 64-bit target accepts full LPARAM pointers.
    // On a 32-bit FileCommander build both LPARAM and remote addresses are
    // already 32-bit, so no check is needed (or possible).
    bool targetIs32Bit = false;
#ifdef _WIN64
    BOOL targetIsWow64 = FALSE;
    if (IsWow64Process(process, &targetIsWow64) != FALSE && targetIsWow64 != FALSE)
    {
        targetIs32Bit = true;
    }
#endif

    const SIZE_T bytes = static_cast<SIZE_T>(path.size() + 1) * sizeof(wchar_t);
    LPVOID remote = VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (remote == nullptr)
    {
        CloseHandle(process);
        return false;
    }

    if (targetIs32Bit && reinterpret_cast<std::uintptr_t>(remote) > 0xFFFFFFFFull)
    {
        VirtualFreeEx(process, remote, 0, MEM_RELEASE);
        CloseHandle(process);
        return false;
    }

    SIZE_T written = 0;
    if (WriteProcessMemory(process, remote, path.utf16(), bytes, &written) == FALSE || written != bytes)
    {
        VirtualFreeEx(process, remote, 0, MEM_RELEASE);
        CloseHandle(process);
        return false;
    }

    DWORD_PTR result = 0;
    const LRESULT sent = SendMessageTimeoutW(dialog,
                                             kBrowseForFolderSetSelection,
                                             static_cast<WPARAM>(TRUE),
                                             reinterpret_cast<LPARAM>(remote),
                                             SMTO_ABORTIFHUNG,
                                             2000,
                                             &result);
    if (sent == 0 && GetLastError() == ERROR_TIMEOUT)
    {
        // The target thread may still be processing the message and reading
        // the string: leak the tiny buffer rather than risk a remote UAF.
        CloseHandle(process);
        return false;
    }
    VirtualFreeEx(process, remote, 0, MEM_RELEASE);
    CloseHandle(process);
    return sent != 0;
}

bool navigateViaDialogControls(HWND dialog, const QString& folderPath)
{
    const HWND edit = findFileNameEdit(dialog);
    const HWND okButton = findOkButton(dialog);
    if (edit == nullptr || okButton == nullptr)
    {
        return false;
    }

    // Preserve the currently typed file name (critical for Save As dialogs).
    const QString savedName = readWindowText(edit);

    if (SendMessageW(edit, WM_SETTEXT, 0, textLParam(folderPath)) == FALSE)
    {
        if (IsWindow(edit) != FALSE)
        {
            SendMessageW(edit, WM_SETTEXT, 0, textLParam(savedName));
        }
        return false;
    }

    DWORD_PTR messageResult = 0;
    const LRESULT clicked =
        SendMessageTimeoutW(okButton, BM_CLICK, 0, 0, SMTO_ABORTIFHUNG, 2000, &messageResult);
    if (clicked == 0)
    {
        if (IsWindow(edit) != FALSE)
        {
            SendMessageW(edit, WM_SETTEXT, 0, textLParam(savedName));
        }
        return false;
    }

    // Restore the saved file name immediately after the successful click.
    if (IsWindow(edit) != FALSE)
    {
        SendMessageW(edit, WM_SETTEXT, 0, textLParam(savedName));
    }
    return true;
}

INPUT keyInput(WORD virtualKey, DWORD flags)
{
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = virtualKey;
    input.ki.wScan = 0;
    input.ki.dwFlags = flags;
    input.ki.time = 0;
    input.ki.dwExtraInfo = 0;
    return input;
}

INPUT unicodeInput(wchar_t character, DWORD flags)
{
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = 0;
    input.ki.wScan = static_cast<WORD>(character);
    input.ki.dwFlags = KEYEVENTF_UNICODE | flags;
    input.ki.time = 0;
    input.ki.dwExtraInfo = 0;
    return input;
}

bool sendAltD()
{
    INPUT inputs[4] = {
        keyInput(static_cast<WORD>(VK_MENU), 0),
        keyInput(static_cast<WORD>('D'), 0),
        keyInput(static_cast<WORD>('D'), KEYEVENTF_KEYUP),
        keyInput(static_cast<WORD>(VK_MENU), KEYEVENTF_KEYUP),
    };
    return SendInput(4, inputs, static_cast<int>(sizeof(INPUT))) == 4;
}

bool sendUnicodeText(const QString& text)
{
    if (text.isEmpty())
    {
        return true;
    }
    std::vector<INPUT> inputs;
    inputs.reserve(static_cast<std::size_t>(text.size()) * 2);
    for (qsizetype i = 0; i < text.size(); ++i)
    {
        const wchar_t codeUnit = static_cast<wchar_t>(text.at(i).unicode());
        inputs.push_back(unicodeInput(codeUnit, 0));
        inputs.push_back(unicodeInput(codeUnit, KEYEVENTF_KEYUP));
    }
    const UINT count = static_cast<UINT>(inputs.size());
    return SendInput(count, inputs.data(), static_cast<int>(sizeof(INPUT))) == count;
}

bool sendEnterKey()
{
    INPUT inputs[2] = {
        keyInput(static_cast<WORD>(VK_RETURN), 0),
        keyInput(static_cast<WORD>(VK_RETURN), KEYEVENTF_KEYUP),
    };
    return SendInput(2, inputs, static_cast<int>(sizeof(INPUT))) == 2;
}

bool navigateViaAddressBar(HWND dialog, const QString& addressPath)
{
    SetForegroundWindow(dialog);
    if (GetForegroundWindow() != dialog)
    {
        // Do not type into a foreign window if the dialog could not be activated.
        return false;
    }
    if (!sendAltD())
    {
        return false;
    }
    Sleep(static_cast<DWORD>(kAddressBarDelayMs));
    if (!sendUnicodeText(addressPath))
    {
        return false;
    }
    return sendEnterKey();
}

} // namespace

bool FileDialogNavigator::isNavigableFolderPath(const QString& path)
{
    return isNavigableFolderPathImpl(path, nullptr);
}

bool FileDialogNavigator::navigateToFolder(quintptr dialogHwnd, const QString& targetPath)
{
    if (!isNavigableFolderPath(targetPath))
    {
        return false;
    }

    const HWND dialog = toHwnd(dialogHwnd);
    if (dialog == nullptr || IsWindow(dialog) == FALSE || IsWindowEnabled(dialog) == FALSE)
    {
        return false;
    }
    if (GetLastActivePopup(dialog) != dialog)
    {
        return false; // A message box or another popup is active above the dialog.
    }

    // Legacy SHBrowseForFolder has no address bar or file-name contract: select
    // the folder in its tree without closing the picker and never fall back.
    if (hasLegacyBrowseForFolderControl(dialog))
    {
        return selectLegacyBrowseFolder(dialog, targetPath);
    }

    const QString folderPath = folderPathWithTrailingSeparator(targetPath);
    if (folderPath.isEmpty())
    {
        return false;
    }
    if (navigateViaDialogControls(dialog, folderPath))
    {
        return true;
    }
    return navigateViaAddressBar(dialog, folderPathWithoutTrailingSeparator(targetPath));
}

} // namespace fc::win
