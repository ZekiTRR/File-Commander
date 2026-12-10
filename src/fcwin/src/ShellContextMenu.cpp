#include "fcwin/ShellContextMenu.h"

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
    PidlHolder(const PidlHolder&) = delete;
    PidlHolder& operator=(const PidlHolder&) = delete;
    PidlHolder(PidlHolder&& other) noexcept
        : m_pidl(other.m_pidl)
    {
        other.m_pidl = nullptr;
    }
    PidlHolder& operator=(PidlHolder&& other) noexcept
    {
        std::swap(m_pidl, other.m_pidl);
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
    HRESULT m_result;
};

int trackAndInvoke(HWND owner, HMENU menu, const QPoint& position, IContextMenu* contextMenu)
{
    constexpr UINT firstCommand = 1;
    constexpr UINT lastCommand = 0x7FFF;

    activeMenu3 = nullptr;
    activeMenu2 = nullptr;
    contextMenu->QueryInterface(IID_PPV_ARGS(activeMenu3.GetAddressOf()));
    if (activeMenu3 == nullptr)
    {
        contextMenu->QueryInterface(IID_PPV_ARGS(activeMenu2.GetAddressOf()));
    }

    const int command = TrackPopupMenuEx(menu,
                                         TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
                                         position.x(),
                                         position.y(),
                                         owner,
                                         nullptr);

    activeMenu3 = nullptr;
    activeMenu2 = nullptr;

    if (command >= static_cast<int>(firstCommand) && command <= static_cast<int>(lastCommand))
    {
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
    return command;
}

} // namespace

void showShellContextMenu(void* hwndOwner,
                          const QPoint& screenPosition,
                          const QStringList& paths,
                          const QString& directory)
{
    auto* owner = static_cast<HWND>(hwndOwner);
    ComApartment com;
    if (FAILED(com.result()) && com.result() != RPC_E_CHANGED_MODE)
    {
        return;
    }

    Microsoft::WRL::ComPtr<IContextMenu> contextMenu;

    if (!paths.isEmpty())
    {
        Microsoft::WRL::ComPtr<IShellFolder> parentFolder;
        std::vector<PidlHolder> fullPidls;
        std::vector<PCUITEMID_CHILD> childPidls;

        for (const QString& path : paths)
        {
            PIDLIST_ABSOLUTE full = nullptr;
            SFGAOF attributes = 0;
            if (FAILED(SHParseDisplayName(
                    reinterpret_cast<PCWSTR>(path.utf16()), nullptr, &full, 0, &attributes)))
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
            return;
        }
        if (FAILED(parentFolder->GetUIObjectOf(owner,
                                              static_cast<UINT>(childPidls.size()),
                                              childPidls.data(),
                                              IID_IContextMenu,
                                              nullptr,
                                              &contextMenu)))
        {
            return;
        }
    }
    else if (!directory.isEmpty())
    {
        PIDLIST_ABSOLUTE folderPidl = nullptr;
        SFGAOF attributes = 0;
        if (FAILED(SHParseDisplayName(
                reinterpret_cast<PCWSTR>(directory.utf16()), nullptr, &folderPidl, 0, &attributes)))
        {
            return;
        }
        const PidlHolder holder(folderPidl);
        Microsoft::WRL::ComPtr<IShellFolder> folder;
        if (FAILED(SHBindToObject(nullptr, folderPidl, nullptr, IID_PPV_ARGS(&folder))))
        {
            return;
        }
        if (FAILED(folder->CreateViewObject(owner, IID_IContextMenu, &contextMenu)))
        {
            return;
        }
    }
    else
    {
        return;
    }

    HMENU menu = CreatePopupMenu();
    if (menu == nullptr)
    {
        return;
    }
    if (SUCCEEDED(contextMenu->QueryContextMenu(menu, 0, 1, 0x7FFF, CMF_NORMAL | CMF_EXPLORE)))
    {
        trackAndInvoke(owner, menu, screenPosition, contextMenu.Get());
    }
    DestroyMenu(menu);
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
