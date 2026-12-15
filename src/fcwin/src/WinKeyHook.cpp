#include "fcwin/WinKeyHook.h"

#include <QMetaObject>

#include <atomic>
#include <memory>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

namespace fc::win {
namespace {

struct HookEntry
{
    WinKeyHook* owner = nullptr;
    HHOOK hook = nullptr;
    // Set while Win+E is held so auto-repeat keydowns do not emit again.
    std::atomic_bool eLatch{false};
    std::atomic<HookEntry*> next{nullptr};
};

// Lock-free list of active hooks. Installation/removal and the low-level
// callback all run on the GUI thread; the atomics keep the pointer handoff
// well-defined even if a caller stops the hook from another thread.
std::atomic<HookEntry*> g_activeEntries{nullptr};

void registerEntry(HookEntry* entry)
{
    HookEntry* head = g_activeEntries.load(std::memory_order_acquire);
    do
    {
        entry->next.store(head, std::memory_order_relaxed);
    } while (!g_activeEntries.compare_exchange_weak(head,
                                                    entry,
                                                    std::memory_order_release,
                                                    std::memory_order_acquire));
}

void unregisterEntry(HookEntry* entry)
{
    HookEntry* current = g_activeEntries.load(std::memory_order_acquire);
    HookEntry* previous = nullptr;
    while (current != nullptr && current != entry)
    {
        previous = current;
        current = current->next.load(std::memory_order_acquire);
    }
    if (current == nullptr)
    {
        return;
    }
    HookEntry* next = current->next.load(std::memory_order_relaxed);
    if (previous == nullptr)
    {
        g_activeEntries.store(next, std::memory_order_release);
    }
    else
    {
        previous->next.store(next, std::memory_order_release);
    }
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

LRESULT CALLBACK lowLevelKeyboardProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code == HC_ACTION && lParam != 0)
    {
        const auto* keyboard = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        if (keyboard->vkCode == static_cast<DWORD>('E'))
        {
            const bool isKeyUp = wParam == static_cast<WPARAM>(WM_KEYUP)
                                 || wParam == static_cast<WPARAM>(WM_SYSKEYUP);
            if (isKeyUp)
            {
                // Release the latch so the next physical Win+E press emits again.
                for (HookEntry* entry = g_activeEntries.load(std::memory_order_acquire);
                     entry != nullptr;
                     entry = entry->next.load(std::memory_order_acquire))
                {
                    entry->eLatch.store(false, std::memory_order_release);
                }
            }
            else
            {
                const bool isKeyDown = wParam == static_cast<WPARAM>(WM_KEYDOWN)
                                       || wParam == static_cast<WPARAM>(WM_SYSKEYDOWN);
                if (isKeyDown)
                {
                    const bool winDown = (GetAsyncKeyState(VK_LWIN) & 0x8000) != 0
                                         || (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0;
                    if (winDown)
                    {
                        for (HookEntry* entry = g_activeEntries.load(std::memory_order_acquire);
                             entry != nullptr;
                             entry = entry->next.load(std::memory_order_acquire))
                        {
                            // Auto-repeat keydowns are suppressed without emitting again.
                            if (entry->eLatch.exchange(true, std::memory_order_acq_rel))
                            {
                                continue;
                            }
                            if (WinKeyHook* owner = entry->owner; owner != nullptr)
                            {
                                QMetaObject::invokeMethod(owner,
                                                          [owner] { emit owner->winEPressed(); },
                                                          Qt::QueuedConnection);
                            }
                        }
                        return 1; // Suppress the system Win+E shortcut and its auto-repeat.
                    }
                }
            }
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

} // namespace

struct WinKeyHook::Impl
{
    HookEntry entry;
};

WinKeyHook::WinKeyHook(QObject* parent)
    : QObject(parent)
    , m_impl(std::make_unique<Impl>())
{
    m_impl->entry.owner = this;
}

WinKeyHook::~WinKeyHook()
{
    stop();
}

bool WinKeyHook::start(QString* error)
{
    if (error != nullptr)
    {
        error->clear();
    }
    if (m_impl->entry.hook != nullptr)
    {
        return true;
    }
    const HHOOK hook =
        SetWindowsHookExW(WH_KEYBOARD_LL, lowLevelKeyboardProc, GetModuleHandleW(nullptr), 0);
    if (hook == nullptr)
    {
        const DWORD code = GetLastError();
        if (error != nullptr)
        {
            *error = QStringLiteral("Failed to install the low-level keyboard hook: %1 (error %2)")
                         .arg(win32ErrorText(code))
                         .arg(static_cast<qulonglong>(code));
        }
        return false;
    }
    m_impl->entry.hook = hook;
    m_impl->entry.owner = this;
    m_impl->entry.eLatch.store(false, std::memory_order_release);
    registerEntry(&m_impl->entry);
    return true;
}

void WinKeyHook::stop()
{
    if (m_impl->entry.hook == nullptr)
    {
        return;
    }
    unregisterEntry(&m_impl->entry);
    UnhookWindowsHookEx(m_impl->entry.hook);
    m_impl->entry.hook = nullptr;
    m_impl->entry.eLatch.store(false, std::memory_order_release);
}

bool WinKeyHook::isActive() const
{
    return m_impl != nullptr && m_impl->entry.hook != nullptr;
}

} // namespace fc::win
