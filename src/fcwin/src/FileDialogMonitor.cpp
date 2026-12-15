#include "fcwin/FileDialogMonitor.h"

#include <QString>

#include <atomic>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string>
#include <utility>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <dwmapi.h>

namespace fc::win {
namespace {

constexpr UINT kRefreshMessage = static_cast<UINT>(WM_APP) + 1u;
constexpr UINT_PTR kRetryTimerId = 1;
constexpr UINT kRetryTimerIntervalMs = 150;
constexpr int kMaxDialogRetryAttempts = 6;
constexpr int kFileNameControlId = 1148; // 0x047C
constexpr int kMaxOwnerChainDepth = 64;

constexpr DWORD kMonitoredEvents[] = {
    EVENT_SYSTEM_FOREGROUND,
    EVENT_OBJECT_LOCATIONCHANGE,
    EVENT_OBJECT_DESTROY,
    EVENT_OBJECT_HIDE,
    EVENT_OBJECT_SHOW,
    EVENT_OBJECT_CREATE,
    EVENT_SYSTEM_MINIMIZESTART,
    EVENT_SYSTEM_MINIMIZEEND,
};

HWND toHwnd(quintptr value)
{
    return reinterpret_cast<HWND>(value);
}

quintptr fromHwnd(HWND hwnd)
{
    return reinterpret_cast<quintptr>(hwnd);
}

QString win32ErrorText(DWORD code)
{
    wchar_t buffer[512]{};
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                        nullptr,
                                        code,
                                        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                        buffer,
                                        static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0])),
                                        nullptr);
    if (length == 0)
    {
        return QStringLiteral("Windows error %1").arg(static_cast<qulonglong>(code));
    }
    return QString::fromWCharArray(buffer, static_cast<qsizetype>(length)).trimmed();
}

QString classNameOf(HWND hwnd)
{
    wchar_t buffer[128]{};
    const int length = GetClassNameW(hwnd, buffer, static_cast<int>(sizeof(buffer) / sizeof(buffer[0])));
    if (length <= 0)
    {
        return {};
    }
    return QString::fromWCharArray(buffer, static_cast<qsizetype>(length));
}

struct ChildSignatureSearch
{
    bool found = false;
};

BOOL CALLBACK childSignatureProc(HWND child, LPARAM lParam)
{
    auto* search = reinterpret_cast<ChildSignatureSearch*>(lParam);
    const QString className = classNameOf(child);
    if (className.compare(QStringLiteral("DUIViewWndClassName"), Qt::CaseInsensitive) == 0
        || className.compare(QStringLiteral("SHELLDLL_DefView"), Qt::CaseInsensitive) == 0
        || className.compare(QStringLiteral("SHBrowseForFolder ShellNameSpace Control"), Qt::CaseInsensitive) == 0)
    {
        search->found = true;
        return FALSE;
    }
    if (GetDlgCtrlID(child) == kFileNameControlId
        && (className.compare(QStringLiteral("Edit"), Qt::CaseInsensitive) == 0
            || className.compare(QStringLiteral("ComboBoxEx32"), Qt::CaseInsensitive) == 0
            || className.compare(QStringLiteral("ComboBox"), Qt::CaseInsensitive) == 0))
    {
        search->found = true;
        return FALSE;
    }
    return TRUE;
}

bool isFileDialogHandle(HWND hwnd)
{
    if (hwnd == nullptr || IsWindow(hwnd) == FALSE || IsWindowVisible(hwnd) == FALSE
        || IsIconic(hwnd) != FALSE)
    {
        return false;
    }
    if (classNameOf(hwnd).compare(QStringLiteral("#32770"), Qt::CaseInsensitive) != 0)
    {
        return false;
    }
    ChildSignatureSearch search;
    EnumChildWindows(hwnd, childSignatureProc, reinterpret_cast<LPARAM>(&search));
    return search.found;
}

bool isTrackedDialogUsable(HWND hwnd)
{
    return hwnd != nullptr && IsWindow(hwnd) != FALSE && IsWindowVisible(hwnd) != FALSE
           && IsIconic(hwnd) == FALSE;
}

bool isWindowRelatedTo(HWND tracked, HWND hwnd)
{
    if (tracked == nullptr || hwnd == nullptr)
    {
        return false;
    }
    if (hwnd == tracked)
    {
        return true;
    }
    if (IsChild(tracked, hwnd) != FALSE)
    {
        return true;
    }
    return GetAncestor(hwnd, GA_ROOT) == tracked;
}

bool isForegroundRelatedToDialog(HWND dialog, HWND foreground, HWND foregroundRoot)
{
    if (foreground == dialog)
    {
        return true;
    }
    if (IsChild(dialog, foreground) != FALSE)
    {
        return true;
    }
    if (foregroundRoot != nullptr && foregroundRoot == dialog)
    {
        return true;
    }
    int depth = 0;
    for (HWND current = foreground; current != nullptr && depth < kMaxOwnerChainDepth;
         current = GetWindow(current, GW_OWNER), ++depth)
    {
        if (current == dialog)
        {
            return true;
        }
    }
    if (foregroundRoot != nullptr && foregroundRoot != foreground)
    {
        depth = 0;
        for (HWND current = foregroundRoot; current != nullptr && depth < kMaxOwnerChainDepth;
             current = GetWindow(current, GW_OWNER), ++depth)
        {
            if (current == dialog)
            {
                return true;
            }
        }
    }
    return false;
}

struct ForegroundDialogSearch
{
    HWND root = nullptr;
    HWND fileDialog = nullptr;     // A visible file dialog (modern or legacy folder picker).
    HWND dialogCandidate = nullptr; // A #32770 window that may still be creating child controls.
};

ForegroundDialogSearch findForegroundDialog(HWND foreground)
{
    ForegroundDialogSearch result;
    if (foreground == nullptr)
    {
        return result;
    }

    HWND root = GetAncestor(foreground, GA_ROOT);
    if (root == nullptr)
    {
        root = foreground;
    }
    result.root = root;

    HWND visited[kMaxOwnerChainDepth]{};
    int visitedCount = 0;
    const auto consider = [&](HWND window) {
        if (window == nullptr)
        {
            return;
        }
        for (int i = 0; i < visitedCount; ++i)
        {
            if (visited[i] == window)
            {
                return;
            }
        }
        if (visitedCount < kMaxOwnerChainDepth)
        {
            visited[visitedCount++] = window;
        }
        if (classNameOf(window).compare(QStringLiteral("#32770"), Qt::CaseInsensitive) != 0)
        {
            return;
        }
        if (result.fileDialog == nullptr && isFileDialogHandle(window))
        {
            result.fileDialog = window;
            return;
        }
        if (result.fileDialog == nullptr && result.dialogCandidate == nullptr)
        {
            result.dialogCandidate = window;
        }
    };

    consider(root);
    consider(foreground);

    // Walk parents/owners from the foreground window in case the dialog is a
    // child window or is reached through an owner chain.
    HWND current = foreground;
    for (int depth = 0; current != nullptr && depth < kMaxOwnerChainDepth; ++depth)
    {
        HWND next = GetParent(current);
        if (next == nullptr || next == current)
        {
            next = GetWindow(current, GW_OWNER);
        }
        if (next == nullptr || next == current)
        {
            break;
        }
        consider(next);
        current = next;
    }

    // Owner chain of the top-level root (owned top-level dialogs).
    current = root;
    for (int depth = 0; current != nullptr && depth < kMaxOwnerChainDepth; ++depth)
    {
        HWND next = GetWindow(current, GW_OWNER);
        if (next == nullptr || next == current)
        {
            break;
        }
        consider(next);
        current = next;
    }
    return result;
}

bool fillDialogInfo(HWND hwnd, FileDialogInfo& info)
{
    RECT rect{};
    bool ok = SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rect,
                                              static_cast<DWORD>(sizeof(rect))));
    if (!ok || rect.right <= rect.left || rect.bottom <= rect.top)
    {
        rect = RECT{};
        ok = GetWindowRect(hwnd, &rect) != FALSE;
        if (!ok || rect.right <= rect.left || rect.bottom <= rect.top)
        {
            return false;
        }
    }
    info = FileDialogInfo{};
    info.handle = fromHwnd(hwnd);
    info.left = static_cast<qint32>(rect.left);
    info.top = static_cast<qint32>(rect.top);
    info.right = static_cast<qint32>(rect.right);
    info.bottom = static_cast<qint32>(rect.bottom);
    return true;
}

bool sameDialogInfo(const FileDialogInfo& lhs, const FileDialogInfo& rhs)
{
    return lhs.handle == rhs.handle && lhs.left == rhs.left && lhs.top == rhs.top
           && lhs.right == rhs.right && lhs.bottom == rhs.bottom && lhs.valid() == rhs.valid();
}

struct MonitorState;

struct HookBinding
{
    HWINEVENTHOOK hook = nullptr;
    MonitorState* state = nullptr;
    std::atomic<HookBinding*> next{nullptr};
};

// Lock-free list of installed WinEvent hooks. Out-of-context callbacks are
// delivered on the thread that installed the hook (the GUI thread), so the
// list is only mutated on that thread; atomics make the handoff well-defined.
std::atomic<HookBinding*> g_bindings{nullptr};

void registerBinding(HookBinding* binding)
{
    HookBinding* head = g_bindings.load(std::memory_order_acquire);
    do
    {
        binding->next.store(head, std::memory_order_relaxed);
    } while (!g_bindings.compare_exchange_weak(head,
                                               binding,
                                               std::memory_order_release,
                                               std::memory_order_acquire));
}

void unregisterBinding(HookBinding* binding)
{
    HookBinding* current = g_bindings.load(std::memory_order_acquire);
    HookBinding* previous = nullptr;
    while (current != nullptr && current != binding)
    {
        previous = current;
        current = current->next.load(std::memory_order_acquire);
    }
    if (current == nullptr)
    {
        return;
    }
    HookBinding* next = current->next.load(std::memory_order_relaxed);
    if (previous == nullptr)
    {
        g_bindings.store(next, std::memory_order_release);
    }
    else
    {
        previous->next.store(next, std::memory_order_release);
    }
}

MonitorState* stateForHook(HWINEVENTHOOK hook)
{
    for (HookBinding* binding = g_bindings.load(std::memory_order_acquire); binding != nullptr;
         binding = binding->next.load(std::memory_order_acquire))
    {
        if (binding->hook == hook)
        {
            return binding->state;
        }
    }
    return nullptr;
}

LRESULT CALLBACK monitorWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
void CALLBACK winEventProc(HWINEVENTHOOK hook,
                           DWORD event,
                           HWND hwnd,
                           LONG idObject,
                           LONG idChild,
                           DWORD eventThread,
                           DWORD eventTime);

struct MonitorState
{
    FileDialogMonitor* owner = nullptr;
    HINSTANCE moduleInstance = nullptr;
    std::wstring className;
    bool classRegistered = false;
    bool running = false;
    HookBinding bindings[std::size(kMonitoredEvents)]{};
    std::atomic<HWND> messageWindow{nullptr};
    std::atomic<HWND> trackedHwnd{nullptr};
    LONG refreshPending = 0;
    FileDialogInfo lastInfo;
    // Retry timer for #32770 dialogs whose child controls appear late
    // (folder pickers / legacy SHBrowseForFolder).
    HWND retryTarget = nullptr;
    int retryAttempts = 0;
    bool retryTimerRunning = false;

    void requestRefresh()
    {
        const HWND window = messageWindow.load(std::memory_order_acquire);
        if (window == nullptr)
        {
            return;
        }
        if (InterlockedExchange(&refreshPending, 1) == 0)
        {
            if (PostMessageW(window, kRefreshMessage, 0, 0) == FALSE)
            {
                InterlockedExchange(&refreshPending, 0);
            }
        }
    }

    void stopRetryTimer()
    {
        if (retryTimerRunning)
        {
            const HWND window = messageWindow.load(std::memory_order_acquire);
            if (window != nullptr)
            {
                KillTimer(window, kRetryTimerId);
            }
            retryTimerRunning = false;
        }
    }

    void resetRetryState()
    {
        stopRetryTimer();
        retryTarget = nullptr;
        retryAttempts = 0;
    }

    void ensureRetryForCandidate(HWND candidate)
    {
        if (candidate != retryTarget)
        {
            stopRetryTimer();
            retryTarget = candidate;
            retryAttempts = 0;
            retryTimerRunning = false;
        }
        if (retryAttempts >= kMaxDialogRetryAttempts)
        {
            // Exhausted for this target; wait for a foreground or target change.
            stopRetryTimer();
            return;
        }
        if (!retryTimerRunning)
        {
            const HWND window = messageWindow.load(std::memory_order_acquire);
            if (window != nullptr && SetTimer(window, kRetryTimerId, kRetryTimerIntervalMs, nullptr) != 0)
            {
                retryTimerRunning = true;
            }
        }
    }

    void onRetryTimer()
    {
        if (!retryTimerRunning)
        {
            return;
        }
        ++retryAttempts;
        if (retryAttempts >= kMaxDialogRetryAttempts)
        {
            stopRetryTimer();
        }
        requestRefresh();
    }

    // Called from the lightweight WinEvent callback: only checks relevance
    // and coalesces a refresh request into a posted message.
    void onWinEvent(DWORD event, HWND hwnd)
    {
        if (event == EVENT_SYSTEM_FOREGROUND || event == EVENT_OBJECT_SHOW
            || event == EVENT_OBJECT_CREATE || event == EVENT_SYSTEM_MINIMIZEEND)
        {
            requestRefresh();
            return;
        }
        const HWND tracked = trackedHwnd.load(std::memory_order_acquire);
        if (tracked == nullptr || hwnd == nullptr)
        {
            return; // Without a tracked dialog only foreground changes matter.
        }
        if (event == EVENT_OBJECT_LOCATIONCHANGE || event == EVENT_OBJECT_DESTROY
            || event == EVENT_OBJECT_HIDE || event == EVENT_SYSTEM_MINIMIZESTART)
        {
            if (isWindowRelatedTo(tracked, hwnd))
            {
                requestRefresh();
            }
        }
    }

    void evaluate()
    {
        InterlockedExchange(&refreshPending, 0);

        HWND newDialog = nullptr;
        FileDialogInfo info;
        const HWND foreground = GetForegroundWindow();
        const HWND tracked = trackedHwnd.load(std::memory_order_acquire);
        ForegroundDialogSearch search;
        if (foreground != nullptr)
        {
            search = findForegroundDialog(foreground);
            if (search.fileDialog != nullptr)
            {
                newDialog = search.fileDialog;
            }
            else if (tracked != nullptr && isTrackedDialogUsable(tracked)
                     && isForegroundRelatedToDialog(tracked, foreground, search.root))
            {
                newDialog = tracked;
            }
        }
        if (newDialog != nullptr && !fillDialogInfo(newDialog, info))
        {
            newDialog = nullptr;
            info = FileDialogInfo{};
        }
        trackedHwnd.store(newDialog, std::memory_order_release);

        // A #32770 foreground window (modern folder picker, legacy
        // SHBrowseForFolder) can create its signature child controls after
        // the foreground event; retry briefly and stop as soon as the dialog
        // becomes valid, the foreground changes, or the attempts are spent.
        if (newDialog != nullptr || foreground == nullptr || search.dialogCandidate == nullptr)
        {
            resetRetryState();
        }
        else
        {
            ensureRetryForCandidate(search.dialogCandidate);
        }

        const FileDialogInfo previous = lastInfo;
        lastInfo = info;
        if (owner != nullptr && !sameDialogInfo(previous, info))
        {
            // State is fully updated before the signal: a slot may stop or
            // even destroy the monitor without leaving stale state behind.
            emit owner->changed();
        }
    }

    void teardown()
    {
        for (std::size_t i = 0; i < std::size(kMonitoredEvents); ++i)
        {
            HookBinding& binding = bindings[i];
            if (binding.hook != nullptr)
            {
                unregisterBinding(&binding);
                UnhookWinEvent(binding.hook);
                binding.hook = nullptr;
            }
            binding.state = nullptr;
        }
        resetRetryState(); // KillTimer before the message window is destroyed.
        const HWND window = messageWindow.exchange(nullptr, std::memory_order_acq_rel);
        if (window != nullptr)
        {
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            DestroyWindow(window);
        }
        if (classRegistered)
        {
            UnregisterClassW(className.c_str(), moduleInstance);
            classRegistered = false;
        }
        running = false;
        InterlockedExchange(&refreshPending, 0);
        trackedHwnd.store(nullptr, std::memory_order_release);
        lastInfo = FileDialogInfo{};
    }
};

std::wstring makeWindowClassName(const FileDialogMonitor* monitor)
{
    return L"FCFileDialogMonitorMsg_" + std::to_wstring(GetCurrentProcessId()) + L"_"
           + std::to_wstring(reinterpret_cast<std::uintptr_t>(monitor));
}

LRESULT CALLBACK monitorWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == kRefreshMessage)
    {
        auto* state = reinterpret_cast<MonitorState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (state != nullptr)
        {
            state->evaluate();
        }
        return 0;
    }
    if (message == WM_TIMER)
    {
        auto* state = reinterpret_cast<MonitorState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (state != nullptr && wParam == static_cast<WPARAM>(kRetryTimerId))
        {
            state->onRetryTimer();
        }
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void CALLBACK winEventProc(HWINEVENTHOOK hook,
                           DWORD event,
                           HWND hwnd,
                           LONG idObject,
                           LONG idChild,
                           DWORD eventThread,
                           DWORD eventTime)
{
    Q_UNUSED(eventThread);
    Q_UNUSED(eventTime);

    // OBJECT_* events are delivered for every object kind (caret, cursor,
    // client, ...). Only window-level events can affect the tracked dialog:
    // for those idObject is OBJID_WINDOW and idChild is CHILDID_SELF. System
    // events (foreground, minimize start/end) are exempt and always pass through.
    const bool isWindowObjectEvent = event == EVENT_OBJECT_LOCATIONCHANGE
                                     || event == EVENT_OBJECT_DESTROY
                                     || event == EVENT_OBJECT_HIDE
                                     || event == EVENT_OBJECT_SHOW
                                     || event == EVENT_OBJECT_CREATE;
    if (isWindowObjectEvent && (idObject != OBJID_WINDOW || idChild != CHILDID_SELF))
    {
        return;
    }
    if ((event == EVENT_OBJECT_SHOW || event == EVENT_OBJECT_CREATE)
        && (hwnd == nullptr || GetAncestor(hwnd, GA_ROOT) != hwnd))
    {
        return; // Only top-level window creation/show can introduce a dialog root.
    }

    MonitorState* state = stateForHook(hook);
    if (state != nullptr)
    {
        state->onWinEvent(event, hwnd);
    }
}

} // namespace

struct FileDialogMonitor::Impl
{
    MonitorState state;
};

FileDialogMonitor::FileDialogMonitor(QObject* parent)
    : QObject(parent)
    , m_impl(std::make_unique<Impl>())
{
    m_impl->state.owner = this;
}

FileDialogMonitor::~FileDialogMonitor()
{
    stop();
}

bool FileDialogMonitor::start(QString* error)
{
    if (error != nullptr)
    {
        error->clear();
    }
    MonitorState& state = m_impl->state;
    if (state.running)
    {
        return true;
    }

    state.trackedHwnd.store(nullptr, std::memory_order_relaxed);
    state.lastInfo = FileDialogInfo{};
    state.resetRetryState();
    InterlockedExchange(&state.refreshPending, 0);

    state.moduleInstance = GetModuleHandleW(nullptr);
    state.className = makeWindowClassName(this);

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = static_cast<UINT>(sizeof(windowClass));
    windowClass.lpfnWndProc = monitorWindowProc;
    windowClass.hInstance = state.moduleInstance;
    windowClass.lpszClassName = state.className.c_str();
    if (RegisterClassExW(&windowClass) == 0)
    {
        const DWORD code = GetLastError();
        state.className.clear();
        if (error != nullptr)
        {
            *error = QStringLiteral("Failed to register the file dialog monitor window class: %1 (error %2)")
                         .arg(win32ErrorText(code))
                         .arg(static_cast<qulonglong>(code));
        }
        return false;
    }
    state.classRegistered = true;

    const HWND messageWindow = CreateWindowExW(0,
                                               state.className.c_str(),
                                               L"",
                                               0,
                                               0,
                                               0,
                                               0,
                                               0,
                                               HWND_MESSAGE,
                                               nullptr,
                                               state.moduleInstance,
                                               nullptr);
    if (messageWindow == nullptr)
    {
        const DWORD code = GetLastError();
        state.teardown();
        if (error != nullptr)
        {
            *error = QStringLiteral("Failed to create the file dialog monitor message window: %1 (error %2)")
                         .arg(win32ErrorText(code))
                         .arg(static_cast<qulonglong>(code));
        }
        return false;
    }
    state.messageWindow.store(messageWindow, std::memory_order_release);
    SetWindowLongPtrW(messageWindow, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));

    for (std::size_t i = 0; i < std::size(kMonitoredEvents); ++i)
    {
        const DWORD event = kMonitoredEvents[i];
        const HWINEVENTHOOK hook =
            SetWinEventHook(event, event, nullptr, winEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);
        if (hook == nullptr)
        {
            const DWORD code = GetLastError();
            state.teardown();
            if (error != nullptr)
            {
                *error =
                    QStringLiteral("Failed to install the file dialog monitor WinEvent hook: %1 (error %2)")
                        .arg(win32ErrorText(code))
                        .arg(static_cast<qulonglong>(code));
            }
            return false;
        }
        HookBinding& binding = state.bindings[i];
        binding.hook = hook;
        binding.state = &state;
        binding.next.store(nullptr, std::memory_order_relaxed);
        registerBinding(&binding);
    }

    state.running = true;
    state.requestRefresh(); // Synchronise with the dialog that is already foreground.
    return true;
}

void FileDialogMonitor::stop()
{
    m_impl->state.teardown();
}

bool FileDialogMonitor::isActive() const
{
    return m_impl != nullptr && m_impl->state.running;
}

FileDialogInfo FileDialogMonitor::activeDialog() const
{
    if (m_impl == nullptr)
    {
        return {};
    }
    return m_impl->state.lastInfo;
}

bool FileDialogMonitor::isFileDialog(quintptr hwnd)
{
    return isFileDialogHandle(toHwnd(hwnd));
}

quint32 FileDialogMonitor::dpiForWindow(quintptr hwnd)
{
    const HWND window = toHwnd(hwnd);
    if (window == nullptr || IsWindow(window) == FALSE)
    {
        return 96u;
    }
    const UINT dpi = GetDpiForWindow(window);
    return dpi == 0 ? 96u : static_cast<quint32>(dpi);
}

void FileDialogMonitor::configureOverlayWindow(quintptr overlayHwnd)
{
    const HWND overlay = toHwnd(overlayHwnd);
    if (overlay == nullptr || IsWindow(overlay) == FALSE)
    {
        return;
    }

    constexpr LONG_PTR kRemovedStyleBits =
        static_cast<LONG_PTR>(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX
                              | WS_MAXIMIZEBOX | WS_CHILD);
    constexpr LONG_PTR kAddedStyleBits = static_cast<LONG_PTR>(WS_POPUP);
    constexpr LONG_PTR kRemovedExStyleBits =
        static_cast<LONG_PTR>(WS_EX_APPWINDOW | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE);
    constexpr LONG_PTR kAddedExStyleBits = static_cast<LONG_PTR>(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE);

    const LONG_PTR style = GetWindowLongPtrW(overlay, GWL_STYLE);
    SetWindowLongPtrW(overlay, GWL_STYLE, (style | kAddedStyleBits) & ~kRemovedStyleBits);

    const LONG_PTR exStyle = GetWindowLongPtrW(overlay, GWL_EXSTYLE);
    SetWindowLongPtrW(overlay, GWL_EXSTYLE, (exStyle | kAddedExStyleBits) & ~kRemovedExStyleBits);

    SetWindowPos(overlay,
                 nullptr,
                 0,
                 0,
                 0,
                 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void FileDialogMonitor::placeOverlayOverDialog(quintptr overlayHwnd,
                                               const FileDialogInfo& dialog,
                                               int heightPhysicalPx)
{
    const HWND overlay = toHwnd(overlayHwnd);
    const HWND dialogHwnd = toHwnd(dialog.handle);
    if (overlay == nullptr || dialogHwnd == nullptr)
    {
        return;
    }
    if (IsWindow(overlay) == FALSE || IsWindow(dialogHwnd) == FALSE)
    {
        return;
    }
    if (!dialog.valid() || heightPhysicalPx <= 0)
    {
        return;
    }

    const LONG_PTR exStyle = GetWindowLongPtrW(dialogHwnd, GWL_EXSTYLE);
    const bool dialogTopmost = (exStyle & static_cast<LONG_PTR>(WS_EX_TOPMOST)) != 0;

    HWND insertAfter = nullptr;
    UINT flags = SWP_NOACTIVATE | SWP_SHOWWINDOW;
    if (dialogTopmost)
    {
        insertAfter = HWND_TOPMOST;
    }
    else
    {
        const HWND above = GetWindow(dialogHwnd, GW_HWNDPREV);
        insertAfter = above != nullptr ? above : HWND_TOP;
        if (above == overlay)
        {
            // Already immediately above the dialog: keep the existing Z-order.
            insertAfter = nullptr;
            flags |= SWP_NOZORDER;
        }
    }

    const int width = static_cast<int>(dialog.right - dialog.left);
    SetWindowPos(overlay,
                 insertAfter,
                 static_cast<int>(dialog.left),
                 static_cast<int>(dialog.bottom),
                 width,
                 heightPhysicalPx,
                 flags);
}

} // namespace fc::win
