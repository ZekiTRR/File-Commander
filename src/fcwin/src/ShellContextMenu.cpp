#include "fcwin/ShellContextMenu.h"

#include <QDir>

#include <memory>
#include <vector>

#include <wrl/client.h>

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

namespace fc::win {
namespace {

// The menu currently tracked by TrackPopupMenuEx. Menu messages arrive on the
// same thread inside its modal loop, so thread-local state is enough.
thread_local Microsoft::WRL::ComPtr<IContextMenu2> activeMenu2;
thread_local Microsoft::WRL::ComPtr<IContextMenu3> activeMenu3;

// Command ids for our own inserted items; shell commands occupy 1..0x7FFF.
constexpr UINT customIdBase = 40000;

class PidlHolder
{
public:
    PidlHolder() = default;
    explicit PidlHolder(PIDLIST_ABSOLUTE pidl)
        : m_pidl(pidl)
    {
    }
    ~PidlHolder()
    {
        if (m_pidl != nullptr)
        {
            CoTaskMemFree(m_pidl);
        }
    }
    PidlHolder(PidlHolder&& other) noexcept
        : m_pidl(other.m_pidl)
    {
        other.m_pidl = nullptr;
    }
    PidlHolder(const PidlHolder&) = delete;
    PidlHolder& operator=(const PidlHolder&) = delete;
    PidlHolder& operator=(PidlHolder&& other) noexcept
    {
        if (m_pidl != nullptr)
        {
            CoTaskMemFree(m_pidl);
        }
        m_pidl = other.m_pidl;
        other.m_pidl = nullptr;
        return *this;
    }

private:
    PIDLIST_ABSOLUTE m_pidl = nullptr;
};

class ComApartment final
{
public:
    ComApartment()
        : m_result(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))
    {
    }

    ~ComApartment()
    {
        if (SUCCEEDED(m_result))
        {
            CoUninitialize();
        }
    }

    ComApartment(const ComApartment&) = delete;
    ComApartment& operator=(const ComApartment&) = delete;

    [[nodiscard]] HRESULT result() const noexcept
    {
        return m_result;
    }

private:
    HRESULT m_result = E_FAIL;
};

int trackPopup(HWND owner, HMENU menu, const QPoint& position, IContextMenu* contextMenu)
{
    activeMenu3 = nullptr;
    activeMenu2 = nullptr;
    contextMenu->QueryInterface(IID_PPV_ARGS(activeMenu3.GetAddressOf()));
    if (activeMenu3 == nullptr)
    {
        contextMenu->QueryInterface(IID_PPV_ARGS(activeMenu2.GetAddressOf()));
    }

    const int command = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, position.x(),
                                         position.y(), owner, nullptr);

    activeMenu3 = nullptr;
    activeMenu2 = nullptr;
    return command;
}

void invokeShellCommand(HWND owner, IContextMenu* contextMenu, int command)
{
    constexpr int firstCommand = 1;
    constexpr int lastCommand = 0x7FFF;
    if (command < firstCommand || command > lastCommand)
    {
        return;
    }
    const auto verb = static_cast<WORD>(command - firstCommand);
    CMINVOKECOMMANDINFOEX info{};
    info.cbSize = sizeof(info);
    info.hwnd = owner;
    info.lpVerb = MAKEINTRESOURCEA(verb);
    info.lpVerbW = MAKEINTRESOURCEW(verb);
    info.nShow = SW_SHOWNORMAL;
    info.fMask = CMIC_MASK_UNICODE | CMIC_MASK_ASYNCOK;
    contextMenu->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&info));
}

bool createShellContextMenu(HWND owner, const QStringList& paths, const QString& directory,
                            Microsoft::WRL::ComPtr<IContextMenu>& contextMenu)
{
    if (!paths.isEmpty())
    {
        Microsoft::WRL::ComPtr<IShellFolder> parentFolder;
        std::vector<PidlHolder> fullPidls;
        std::vector<PCUITEMID_CHILD> childPidls;

        for (const QString& path : paths)
        {
            PIDLIST_ABSOLUTE full = nullptr;
            SFGAOF attributes = 0;
            // SHParseDisplayName rejects forward slashes (E_INVALIDARG);
            // panel paths use '/' internally, so convert first.
            const QString nativePath = QDir::toNativeSeparators(path);
            if (FAILED(SHParseDisplayName(reinterpret_cast<PCWSTR>(nativePath.utf16()), nullptr, &full, 0,
                                          &attributes)))
            {
                continue;
            }
            fullPidls.emplace_back(full);
            if (parentFolder == nullptr)
            {
                PCUITEMID_CHILD child = nullptr;
                SHBindToParent(full, IID_PPV_ARGS(&parentFolder), &child);
            }
            childPidls.push_back(ILFindLastID(full));
        }

        if (parentFolder == nullptr || childPidls.empty())
        {
            return false;
        }
        return SUCCEEDED(parentFolder->GetUIObjectOf(owner, static_cast<UINT>(childPidls.size()),
                                                     childPidls.data(), IID_IContextMenu, nullptr, &contextMenu));
    }
    if (!directory.isEmpty())
    {
        PIDLIST_ABSOLUTE folderPidl = nullptr;
        SFGAOF attributes = 0;
        const QString nativeDirectory = QDir::toNativeSeparators(directory);
        if (FAILED(SHParseDisplayName(reinterpret_cast<PCWSTR>(nativeDirectory.utf16()), nullptr, &folderPidl, 0,
                                      &attributes)))
        {
            return false;
        }
        const PidlHolder holder(folderPidl);
        Microsoft::WRL::ComPtr<IShellFolder> folder;
        if (FAILED(SHBindToObject(nullptr, folderPidl, nullptr, IID_PPV_ARGS(&folder))))
        {
            return false;
        }
        return SUCCEEDED(folder->CreateViewObject(owner, IID_IContextMenu, &contextMenu));
    }
    return false;
}

} // namespace

ShellContextMenuOutcome showShellContextMenuWithCustomItems(
    void* hwndOwner, const QPoint& screenPosition, const QStringList& paths, const QString& directory,
    const QList<ShellContextMenuCustomItem>& customItems, bool insertCustomAtTop)
{
    ShellContextMenuOutcome outcome;

    auto* owner = static_cast<HWND>(hwndOwner);
    ComApartment com;
    if (FAILED(com.result()) && com.result() != RPC_E_CHANGED_MODE)
    {
        return outcome;
    }

    Microsoft::WRL::ComPtr<IContextMenu> contextMenu;
    if (!createShellContextMenu(owner, paths, directory, contextMenu))
    {
        return outcome;
    }

    HMENU menu = CreatePopupMenu();
    if (menu == nullptr)
    {
        return outcome;
    }
    if (FAILED(contextMenu->QueryContextMenu(menu, 0, 1, 0x7FFF, CMF_NORMAL | CMF_EXPLORE)))
    {
        DestroyMenu(menu);
        return outcome;
    }

    if (!customItems.isEmpty())
    {
        const int count = GetMenuItemCount(menu);
        int position = insertCustomAtTop ? 0 : count;
        if (!insertCustomAtTop && count > 0)
        {
            InsertMenuW(menu, static_cast<UINT>(position++), MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
        }
        for (int i = 0; i < customItems.size(); ++i)
        {
            const ShellContextMenuCustomItem& item = customItems.at(i);
            if (item.separatorBefore && position > 0)
            {
                InsertMenuW(menu, static_cast<UINT>(position++), MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
            }
            InsertMenuW(menu, static_cast<UINT>(position++), MF_BYPOSITION | MF_STRING,
                        customIdBase + static_cast<UINT>(i),
                        reinterpret_cast<PCWSTR>(item.label.utf16()));
        }
        if (insertCustomAtTop && position < GetMenuItemCount(menu))
        {
            InsertMenuW(menu, static_cast<UINT>(position), MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
        }
    }

    const int command = trackPopup(owner, menu, screenPosition, contextMenu.Get());
    DestroyMenu(menu);
    outcome.menuShown = true;

    if (command >= static_cast<int>(customIdBase)
        && command < static_cast<int>(customIdBase) + customItems.size())
    {
        outcome.customIndex = command - static_cast<int>(customIdBase);
    }
    else
    {
        invokeShellCommand(owner, contextMenu.Get(), command);
    }
    return outcome;
}

void showShellContextMenu(void* hwndOwner, const QPoint& screenPosition, const QStringList& paths,
                          const QString& directory)
{
    (void)showShellContextMenuWithCustomItems(hwndOwner, screenPosition, paths, directory, {}, true);
}

bool handleShellMenuMessage(void* message, long long* result)
{
    auto* msg = static_cast<MSG*>(message);
    if (msg == nullptr)
    {
        return false;
    }
    switch (msg->message)
    {
    case WM_INITMENUPOPUP:
    case WM_DRAWITEM:
    case WM_MEASUREITEM:
    case WM_MENUCHAR:
        break;
    default:
        return false;
    }

    if (activeMenu3 != nullptr)
    {
        LRESULT menuResult = 0;
        if (SUCCEEDED(activeMenu3->HandleMenuMsg2(msg->message, msg->wParam, msg->lParam, &menuResult)))
        {
            if (result != nullptr)
            {
                *result = static_cast<long long>(menuResult);
            }
            return true;
        }
    }
    if (activeMenu2 != nullptr)
    {
        if (SUCCEEDED(activeMenu2->HandleMenuMsg(msg->message, msg->wParam, msg->lParam)))
        {
            if (result != nullptr)
            {
                *result = 0;
            }
            return true;
        }
    }
    return false;
}

} // namespace fc::win
