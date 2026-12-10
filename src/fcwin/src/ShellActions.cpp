#include "fcwin/ShellActions.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

namespace fc::win {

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

} // namespace fc::win
