#pragma once

#include <QString>

namespace fc::win {

// Host loader for Total Commander (TC) WLX lister (viewer) plugins,
// implemented subset:
//
//   ListLoadW / ListLoad                 (required, one of the two)
//   ListLoadNextW / ListLoadNext         (optional, for loadNextViewer())
//   ListCloseWindow                      (optional, closeViewer())
//
// ListSetDefaultParams is deliberately not called: its struct grew
// across TC versions and passing a guessed layout is worse than not
// calling it. Plugins that need their INI defaults still load; they just
// do not receive the parameter block from this host.
//
// Handles are exchanged as void* (HWND) so this header stays free of
// <windows.h>, mirroring WdxHost. The integrator (ViewerWindow) casts to
// HWND and embeds the child window, e.g. with
// QWidget::createWindowContainer(QWidget::fromWinId(...)) or
// QWidget::fromWinId() directly, and owns its lifetime: closeViewer()
// must be called before unload(), while the parent window still exists.
//
// Thread safety: load()/unload()/destruction must not race viewer calls.
// Plugin calls are unsynchronized; serialize externally.

class WlxPluginHost final
{
public:
    WlxPluginHost() = default;
    ~WlxPluginHost();

    WlxPluginHost(const WlxPluginHost&) = delete;
    WlxPluginHost& operator=(const WlxPluginHost&) = delete;
    WlxPluginHost(WlxPluginHost&&) = delete;
    WlxPluginHost& operator=(WlxPluginHost&&) = delete;

    // Loads the plugin at `dllPath` (replacing any previously loaded
    // plugin; call closeViewer() for its viewers first). The PE bitness
    // is verified before LoadLibraryExW is attempted, and dependencies
    // are resolved from the plugin's own folder
    // (LOAD_WITH_ALTERED_SEARCH_PATH). A plugin exporting neither
    // ListLoadW nor ListLoad is rejected. Blocking: runs arbitrary
    // plugin DllMain code on this thread.
    [[nodiscard]] bool load(const QString& dllPath, QString* error = nullptr);

    // Unloads the plugin (FreeLibrary) and forgets its exports. Viewers
    // opened through this host must be closed first: their window
    // procedure lives in the DLL being unloaded.
    void unload();

    [[nodiscard]] bool isLoaded() const noexcept
    {
        return m_module != nullptr;
    }

    [[nodiscard]] QString dllPath() const
    {
        return m_dllPath;
    }

    // True when the wide (W) entry points were resolved and are used.
    [[nodiscard]] bool usesWideApi() const noexcept
    {
        return m_listLoadW != nullptr;
    }

    // Asks the plugin to display `filePath` as a child window of
    // `parentHwnd` (a native HWND passed as void*). Returns the child
    // HWND (as void*), or nullptr when the plugin declines the file
    // (the normal "not mine" signal: try the next plugin), when no
    // plugin is loaded, or on error; `error` (when given) then explains
    // which. When `showBorder` is false the plugin is asked to draw no
    // border around its window. Blocking: calls plugin code.
    [[nodiscard]] void* loadViewer(void* parentHwnd, const QString& filePath, bool showBorder = true,
                                   QString* error = nullptr) const;

    // Reuses the plugin window `currentChildHwnd` (created by this host
    // for `parentHwnd`) to show another file, via ListLoadNext(W) when
    // exported. Returns the (possibly new) child HWND, or nullptr with
    // `error` set when the plugin has no next-file export or declines.
    [[nodiscard]] void* loadNextViewer(void* parentHwnd, void* currentChildHwnd, const QString& filePath,
                                       bool showBorder = true, QString* error = nullptr) const;

    // Closes a viewer previously returned by loadViewer() /
    // loadNextViewer() through ListCloseWindow when exported. A null
    // handle is a no-op; without the export the child window is left to
    // its parent (destroying the parent destroys the child).
    void closeViewer(void* childHwnd) const;

private:
    using ListLoadWFn = void*(__stdcall*)(void* parentHwnd, const wchar_t* fileToLoad, int showBorder);
    using ListLoadAFn = void*(__stdcall*)(void* parentHwnd, const char* fileToLoad, int showBorder);
    using ListLoadNextWFn = void*(__stdcall*)(void* parentHwnd, void* pluginWin, const wchar_t* fileToLoad,
                                              int showBorder);
    using ListLoadNextAFn = void*(__stdcall*)(void* parentHwnd, void* pluginWin, const char* fileToLoad,
                                              int showBorder);
    using ListCloseWindowFn = void(__stdcall*)(void* pluginWin);

    void* m_module = nullptr; // HMODULE, kept void* to avoid <windows.h> here
    ListLoadWFn m_listLoadW = nullptr;
    ListLoadAFn m_listLoadA = nullptr;
    ListLoadNextWFn m_listLoadNextW = nullptr;
    ListLoadNextAFn m_listLoadNextA = nullptr;
    ListCloseWindowFn m_closeWindow = nullptr;
    QString m_dllPath;
};

} // namespace fc::win
