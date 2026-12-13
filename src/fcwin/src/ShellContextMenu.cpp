#include "fcwin/ShellContextMenu.h"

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
// Appends to %TEMP%\filecommander-shellmenu.log.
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
    QFile file(QDir::tempPath() + QStringLiteral("/filecommander-shellmenu.log"));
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
// True while shellMenuWndProc is installed: menu messages are dispatched
// exactly once (here), so the nativeEvent backup path must stay out.
thread_local bool subclassActive = false;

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
            // Never fall through to the original (Qt) procedure here: it
            // would re-dispatch the same message via nativeEvent ->
            // handleShellMenuMessage and double-populate submenus.
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
        if (activeMenu2 != nullptr)
        {
            if (SUCCEEDED(activeMenu2->HandleMenuMsg(message, wParam, lParam)))
            {
                // IContextMenu2 has no result out-param: DRAW/MEASURE
                // must return TRUE when handled, others 0.
                return (message == WM_DRAWITEM || message == WM_MEASUREITEM) ? TRUE : 0;
            }
            return DefWindowProcW(hwnd, message, wParam, lParam);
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
    // shellMenuWndProc above). The subclass and active menus stay
    // installed until endTrackPopup() AFTER InvokeCommand: shell
    // cascade handlers (New >) resolve items against the live HMENU.
    SetForegroundWindow(owner);
    const LONG_PTR previousProc =
        SetWindowLongPtrW(owner, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&shellMenuWndProc));
    originalMenuWndProc = previousProc != 0 ? reinterpret_cast<WNDPROC>(previousProc) : nullptr;
    subclassActive = previousProc != 0;
    logShellMenu(QStringLiteral("track: subclass installed=%1 prev=%2").arg(previousProc != 0).arg(previousProc));

    const int command = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON,
                                         position.x(), position.y(), owner, nullptr);
    const DWORD trackError = GetLastError();
    logShellMenu(QStringLiteral("track: command=%1 gle=%2").arg(command).arg(trackError));
    if (command == 0 && trackError != ERROR_SUCCESS)
    {
        return -1; // tracking failed (distinct from user cancel: 0 + ERROR_SUCCESS)
    }
    return command;
}

// Restores the owner window procedure and clears tracked-menu state.
// Must run after InvokeCommand has returned (see trackPopup).
void endTrackPopup(HWND owner)
{
    if (originalMenuWndProc != nullptr)
    {
        SetWindowLongPtrW(owner, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(originalMenuWndProc));
    }
    originalMenuWndProc = nullptr;
    subclassActive = false;
    // Classic dismissal workaround: without a following message the
    // owner can stay "menu active" until the next click.
    PostMessageW(owner, WM_NULL, 0, 0);
    activeMenu3 = nullptr;
    activeMenu2 = nullptr;
}

void invokeShellCommand(HWND owner, IContextMenu* contextMenu, int command, const QString& invokeDirectory,
                        const QPoint& invokePoint, bool shiftDown, bool controlDown)
{
    constexpr int firstCommand = 1;
    constexpr int lastCommand = 0x7FFF;
    if (command < firstCommand || command > lastCommand)
    {
        return;
    }
    const auto verb = static_cast<WORD>(command - firstCommand);
    // Some handlers only accept ANSI directory strings; pass both
    // encodings (native separators) as Explorer does.
    const QByteArray directoryAnsi = QDir::toNativeSeparators(invokeDirectory).toLocal8Bit();
    CMINVOKECOMMANDINFOEX info{};
    info.cbSize = sizeof(info);
    info.hwnd = owner;
    info.lpVerb = MAKEINTRESOURCEA(verb);
    info.lpVerbW = MAKEINTRESOURCEW(verb);
    info.nShow = SW_SHOWNORMAL;
    // Synchronous invocation (NOASYNC, no ASYNCOK): verbs that show UI
    // (New >, Terminal, ...) must run on this thread. lpDirectory/
    // ptInvoke and Shift/Ctrl snapshots mirror what Explorer passes.
    info.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE | CMIC_MASK_NOASYNC
                 | (shiftDown ? CMIC_MASK_SHIFT_DOWN : 0) | (controlDown ? CMIC_MASK_CONTROL_DOWN : 0);
    info.ptInvoke = POINT{invokePoint.x(), invokePoint.y()};
    info.lpDirectory = directoryAnsi.constData();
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
    if (SUCCEEDED(contextMenu->GetCommandString(static_cast<UINT_PTR>(command - 1), GCS_VERBA, nullptr, verb,
                                               static_cast<UINT>(std::size(verb)))))
    {
        return QString::fromLatin1(verb);
    }
    // Some modern handlers implement only the wide verb query.
    wchar_t wideVerb[256]{};
    if (FAILED(contextMenu->GetCommandString(static_cast<UINT_PTR>(command - 1), GCS_VERBW, nullptr,
                                            reinterpret_cast<char*>(wideVerb),
                                            static_cast<UINT>(std::size(wideVerb) * sizeof(wchar_t)))))
    {
        return {};
    }
    return QString::fromWCharArray(wideVerb);
}

bool createShellContextMenu(HWND owner, const QStringList& paths, const QString& directory,
                            Microsoft::WRL::ComPtr<IContextMenu>& contextMenu)
{
    if (!paths.isEmpty())
    {
        Microsoft::WRL::ComPtr<IShellFolder> parentFolder;
        std::vector<PidlHolder> fullPidls;
        std::vector<PIDLIST_ABSOLUTE> fullRaw;
        std::vector<PCUITEMID_CHILD> childPidls;

        // A single IShellFolder context menu is valid only for items
        // sharing one parent (Flat multi-selects span folders); mixed
        // parents fall back to the caller's Qt menu.
        QString parentKey;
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
            const QString thisParent =
                QDir::toNativeSeparators(QFileInfo(nativePath).absolutePath()).toUpper();
            if (parentKey.isEmpty())
            {
                parentKey = thisParent;
            }
            else if (thisParent != parentKey)
            {
                logShellMenu(QStringLiteral("create: mixed parents (%1 vs %2), using fallback")
                                 .arg(parentKey, thisParent));
                return false;
            }
            fullPidls.emplace_back(full);
            fullRaw.push_back(full);
            childPidls.push_back(ILFindLastID(full));
        }

        if (fullRaw.empty())
        {
            return false;
        }
        PCUITEMID_CHILD firstChild = nullptr;
        if (FAILED(SHBindToParent(fullRaw.front(), IID_PPV_ARGS(&parentFolder), &firstChild)))
        {
            logShellMenu(QStringLiteral("create: SHBindToParent failed"));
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
    logShellMenu(QStringLiteral("com: CoInitializeEx hr=0x%1").arg(static_cast<quint32>(com.result()), 8, 16));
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
    const bool shiftDown = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool controlDown = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    // SYNCCASCADEMENU so Win11 lazy submenus (New >, Open With) are
    // populated before a command id can be picked from them.
    UINT queryFlags = CMF_NORMAL | CMF_EXPLORE | CMF_SYNCCASCADEMENU;
    if (!paths.isEmpty())
    {
        queryFlags |= CMF_CANRENAME;
    }
    if (shiftDown)
    {
        queryFlags |= CMF_EXTENDEDVERBS;
    }
    const HRESULT queryResult = contextMenu->QueryContextMenu(menu, 0, 1, 0x7FFF, queryFlags);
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
        const auto insertItem = [&menu](UINT pos, UINT flags, UINT_PTR id, const wchar_t* text) {
            if (!InsertMenuW(menu, pos, flags, id, text))
            {
                logShellMenu(QStringLiteral("insert: InsertMenuW failed pos=%1 id=%2 gle=%3")
                                 .arg(pos)
                                 .arg(id)
                                 .arg(GetLastError()));
            }
        };
        if (!insertCustomAtTop && count > 0)
        {
            insertItem(static_cast<UINT>(position++), MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
        }
        for (int i = 0; i < customItems.size(); ++i)
        {
            const ShellContextMenuCustomItem& item = customItems.at(i);
            if (item.separatorBefore && position > 0)
            {
                insertItem(static_cast<UINT>(position++), MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
            }
            insertItem(static_cast<UINT>(position++), MF_BYPOSITION | MF_STRING,
                       customIdBase + static_cast<UINT>(i), reinterpret_cast<PCWSTR>(item.label.utf16()));
        }
        if (insertCustomAtTop && position < GetMenuItemCount(menu))
        {
            insertItem(static_cast<UINT>(position), MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
        }
    }

    const int command = trackPopup(owner, menu, screenPosition, contextMenu.Get());
    if (command < 0)
    {
        // Tracking failed to display at all: report no menu so the
        // caller shows its Qt fallback menu instead of nothing.
        endTrackPopup(owner);
        DestroyMenu(menu);
        logShellMenu(QStringLiteral("track: FAILED to display, falling back"));
        return outcome;
    }
    outcome.menuShown = true;

    // The menu (and the subclass) stay alive until after verb lookup
    // and InvokeCommand: cascade handlers (New >, Open With, Send To)
    // resolve picked items against the live HMENU, so destroying it
    // first makes their invocation fail silently.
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
            invokeShellCommand(owner, contextMenu.Get(), command, invokeDirectory, screenPosition, shiftDown,
                               controlDown);
        }
    }
    else if (command != 0)
    {
        logShellMenu(QStringLiteral("track: dropped command id=%1").arg(command));
    }

    endTrackPopup(owner);
    DestroyMenu(menu);
    return outcome;
}

void showShellContextMenu(void* hwndOwner, const QPoint& screenPosition, const QStringList& paths,
                          const QString& directory)
{
    (void)showShellContextMenuWithCustomItems(hwndOwner, screenPosition, paths, directory, {}, true);
}

bool handleShellMenuMessage(void* message, long long* result)
{
    // Backup path only: while the subclass is installed it owns menu
    // messages, and forwarding again here would dispatch twice.
    if (subclassActive)
    {
        return false;
    }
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
