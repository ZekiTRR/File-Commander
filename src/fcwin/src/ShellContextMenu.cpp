#include "fcwin/ShellContextMenu.h"

#include "fccore/Settings.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>

#include <QtCore/qglobal.h>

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

// Diagnostics, off unless FC_SHELLMENU_LOG is set in the environment.
// Appends to <exe directory>/temp/filecommander-shellmenu.log.
bool shellMenuLogEnabled()
{
    static const bool enabled = qEnvironmentVariableIsSet("FC_SHELLMENU_LOG");
    return enabled;
}

void logShellMenu(const QString& text)
{
    if (!shellMenuLogEnabled())
    {
        return;
    }
    const QString logDir = QDir(Settings::dataDirectory()).filePath(QStringLiteral("temp"));
    QDir().mkpath(logDir);
    QFile file(QDir(logDir).filePath(QStringLiteral("filecommander-shellmenu.log")));
    if (file.open(QIODevice::Append | QIODevice::Text))
    {
        QTextStream stream(&file);
        stream << QDateTime::currentDateTime().toString(QStringLiteral("hh:mm:ss.zzz")) << ' ' << text
               << Qt::endl;
    }
}

// Owner window procedure installed for the duration of TrackPopupMenuEx.
// Menu messages (notably WM_INITMENUPOPUP, which populates submenus such
// as "New >") must reach IContextMenu2/3 HandleMenuMsg directly; routing
// them only through the framework's nativeEvent hook proved unreliable,
// so intercept them here before the original (Qt) window procedure.
thread_local WNDPROC originalMenuWndProc = nullptr;

LRESULT CALLBACK shellMenuWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
    case WM_INITMENUPOPUP:
    case WM_DRAWITEM:
    case WM_MEASUREITEM:
    case WM_MENUCHAR:
        if (message == WM_INITMENUPOPUP)
        {
            logShellMenu(QStringLiteral("subclass: WM_INITMENUPOPUP menu=%1 sub=%2 bypos=%3")
                             .arg(reinterpret_cast<qint64>(reinterpret_cast<HMENU>(wParam)))
                             .arg(LOWORD(lParam))
                             .arg(HIWORD(lParam)));
        }
        if (activeMenu3 != nullptr)
        {
            LRESULT menuResult = 0;
            if (SUCCEEDED(activeMenu3->HandleMenuMsg2(message, wParam, lParam, &menuResult)))
            {
                return menuResult;
            }
        }
        else if (activeMenu2 != nullptr)
        {
            if (SUCCEEDED(activeMenu2->HandleMenuMsg(message, wParam, lParam)))
            {
                return 0;
            }
        }
        break;
    default:
        break;
    }
    if (originalMenuWndProc != nullptr)
    {
        return CallWindowProcW(originalMenuWndProc, hwnd, message, wParam, lParam);
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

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
    logShellMenu(QStringLiteral("track: menu3=%1 menu2=%2 items=%3")
                     .arg(activeMenu3 != nullptr)
                     .arg(activeMenu2 != nullptr)
                     .arg(GetMenuItemCount(menu)));

    // TrackPopupMenu is documented to work best with the owner as the
    // foreground window; subclass it for the modal loop so menu
    // messages reach HandleMenuMsg2/HandleMenuMsg directly (see
    // shellMenuWndProc above).
    SetForegroundWindow(owner);
    const LONG_PTR previousProc =
        SetWindowLongPtrW(owner, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&shellMenuWndProc));
    originalMenuWndProc = previousProc != 0 ? reinterpret_cast<WNDPROC>(previousProc) : nullptr;
    logShellMenu(QStringLiteral("track: subclass installed=%1 prev=%2").arg(previousProc != 0).arg(previousProc));

    const int command = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, position.x(),
                                         position.y(), owner, nullptr);

    if (previousProc != 0)
    {
        SetWindowLongPtrW(owner, GWLP_WNDPROC, previousProc);
    }
    originalMenuWndProc = nullptr;
    // Classic dismissal workaround: without a following message the
    // owner can stay "menu active" until the next click.
    PostMessageW(owner, WM_NULL, 0, 0);
    logShellMenu(QStringLiteral("track: command=%1 gle=%2").arg(command).arg(GetLastError()));

    activeMenu3 = nullptr;
    activeMenu2 = nullptr;
    return command;
}

void invokeShellCommand(HWND owner, IContextMenu* contextMenu, int command, const QString& invokeDirectory,
                        const QPoint& invokePoint)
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
    // No CMIC_MASK_ASYNCOK: verbs that show UI (New >, Terminal, ...)
    // must run synchronously on this thread. lpDirectory/ptInvoke give
    // handlers the folder and click point Explorer would pass.
    info.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
    info.ptInvoke = POINT{invokePoint.x(), invokePoint.y()};
    info.lpDirectoryW = reinterpret_cast<PCWSTR>(invokeDirectory.utf16());
    const HRESULT result = contextMenu->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&info));
    logShellMenu(QStringLiteral("invoke: command=%1 hr=0x%2").arg(command).arg(static_cast<quint32>(result), 8, 16));
}

QString getShellVerb(IContextMenu* contextMenu, int command)
{
    if (command < 1 || command > 0x7FFF)
    {
        return {};
    }
    char verb[256]{};
    if (FAILED(contextMenu->GetCommandString(static_cast<UINT_PTR>(command - 1), GCS_VERBA, nullptr, verb,
                                            static_cast<UINT>(std::size(verb)))))
    {
        return {};
    }
    return QString::fromLatin1(verb);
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
        logShellMenu(QStringLiteral("create: FAILED paths=%1 directory=%2").arg(paths.size()).arg(directory));
        return outcome;
    }
    logShellMenu(QStringLiteral("create: ok paths=%1 directory=%2").arg(paths.size()).arg(directory));

    HMENU menu = CreatePopupMenu();
    if (menu == nullptr)
    {
        return outcome;
    }
    const HRESULT queryResult =
        contextMenu->QueryContextMenu(menu, 0, 1, 0x7FFF, CMF_NORMAL | CMF_EXPLORE);
    logShellMenu(QStringLiteral("query: hr=0x%1 items=%2")
                     .arg(static_cast<quint32>(queryResult), 8, 16)
                     .arg(GetMenuItemCount(menu)));
    if (FAILED(queryResult))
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
    else if (command >= 1 && command <= 0x7FFF)
    {
        // Verbs FileCommander performs itself (Double Commander does the
        // same): the shell's own handlers for these are unreliable from
        // a foreign host. Everything else is invoked through the shell.
        const QString verb = getShellVerb(contextMenu.Get(), command);
        if (verb.compare(QStringLiteral("NewFolder"), Qt::CaseInsensitive) == 0)
        {
            outcome.createFolderRequested = true;
            logShellMenu(QStringLiteral("invoke: NewFolder intercepted -> caller"));
        }
        else if (verb.compare(QStringLiteral("rename"), Qt::CaseInsensitive) == 0
                 || verb.compare(QStringLiteral("cut"), Qt::CaseInsensitive) == 0
                 || verb.compare(QStringLiteral("copy"), Qt::CaseInsensitive) == 0
                 || verb.compare(QStringLiteral("paste"), Qt::CaseInsensitive) == 0
                 || verb.compare(QStringLiteral("delete"), Qt::CaseInsensitive) == 0)
        {
            outcome.shellVerb = verb.toLower();
            logShellMenu(QStringLiteral("invoke: verb '%1' intercepted -> caller").arg(outcome.shellVerb));
        }
        else
        {
            const QString invokeDirectory =
                paths.isEmpty() ? directory : QFileInfo(paths.first()).absolutePath();
            invokeShellCommand(owner, contextMenu.Get(), command, invokeDirectory, screenPosition);
        }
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
        if (msg->message == WM_INITMENUPOPUP)
        {
            logShellMenu(QStringLiteral("nativeEvent: WM_INITMENUPOPUP menu3=%1 menu2=%2")
                             .arg(activeMenu3 != nullptr)
                             .arg(activeMenu2 != nullptr));
        }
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
