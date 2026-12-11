#include "fcwin/ShellActions.h"

#include "fccore/PathUtils.h"

#include <array>

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

namespace fc::win {
namespace {

FileOpError makeShellError(long code, const QString& path)
{
    std::array<wchar_t, 512> buffer{};
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                        nullptr,
                                        static_cast<DWORD>(code),
                                        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                        buffer.data(),
                                        static_cast<DWORD>(buffer.size()),
                                        nullptr);
    QString message = length > 0
                          ? QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(length)).trimmed()
                          : QStringLiteral("error 0x%1").arg(static_cast<unsigned long>(code), 8, 16, QLatin1Char('0'));
    if (!path.isEmpty())
    {
        message = path + QStringLiteral(": ") + message;
    }
    return FileOpError{static_cast<unsigned long>(code), std::move(message)};
}

} // namespace

void showOpenWithDialog(void* hwndOwner, const QStringList& paths)
{
    if (paths.isEmpty())
    {
        return;
    }
    OPENASINFO info{};
    info.pcszFile = reinterpret_cast<LPCWSTR>(paths.first().utf16());
    info.pcszClass = nullptr;
    info.oaifInFlags = OAIF_ALLOW_REGISTRATION | OAIF_EXEC;
    SHOpenWithDialog(static_cast<HWND>(hwndOwner), &info);
}

void showPropertiesDialog(void* hwndOwner, const QStringList& paths)
{
    if (paths.isEmpty())
    {
        return;
    }
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_INVOKEIDLIST;
    info.hwnd = static_cast<HWND>(hwndOwner);
    info.lpVerb = L"properties";
    info.lpFile = reinterpret_cast<LPCWSTR>(paths.first().utf16());
    info.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&info);
}

std::expected<void, FileOpError> runAsAdministrator(void* hwndOwner, const QStringList& paths)
{
    for (const QString& path : paths)
    {
        const QString win32Path = toWin32Path(path);
        SHELLEXECUTEINFOW info{};
        info.cbSize = sizeof(info);
        info.fMask = SEE_MASK_NOCLOSEPROCESS;
        info.hwnd = static_cast<HWND>(hwndOwner);
        info.lpVerb = L"runas";
        info.lpFile = reinterpret_cast<LPCWSTR>(win32Path.utf16());
        info.nShow = SW_SHOWNORMAL;
        if (ShellExecuteExW(&info) == FALSE)
        {
            const DWORD error = GetLastError();
            if (error == ERROR_CANCELLED)
            {
                return std::unexpected(FileOpError{ERROR_CANCELLED, QStringLiteral("User cancelled UAC")});
            }
            return std::unexpected(makeShellError(static_cast<long>(error), path));
        }
        if (info.hProcess != nullptr)
        {
            CloseHandle(info.hProcess);
        }
    }
    return {};
}

} // namespace fc::win
