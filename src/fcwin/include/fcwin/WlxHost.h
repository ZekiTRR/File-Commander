#pragma once

#include "fcwin/TcPluginApi.h"

#include <QByteArray>
#include <QString>

namespace fc::win {

// Host loader for Total Commander / Double Commander WLX lister (viewer)
// plugins. Implements the full WLX v2 ABI:
//
//   ListLoadW / ListLoad                   (required, one of the two)
//   ListLoadNextW / ListLoadNext           (returns int LISTPLUGIN_OK/ERROR)
//   ListCloseWindow
//   ListGetDetectString
//   ListSearchTextW / ListSearchText
//   ListSearchDialog
//   ListSendCommand
//   ListPrintW / ListPrint
//   ListNotificationReceived
//   ListSetDefaultParams                   (called immediately after load)
//   ListGetPreviewBitmapW / ListGetPreviewBitmap
//
// ListSetDefaultParams is called right after the DLL is loaded (before any
// ListLoad) with interface version Hi = 2, Low = 0 and DefaultIniName set
// to `iniPath` or "<dll folder>/<dll base name>.ini". ListGetDetectString
// (when exported) is called with a 2048-byte buffer and stored; use
// detectString() / matchesFile() to filter files before loading a viewer.
//
// Handles are exchanged as void* (HWND) so this header stays free of
// <windows.h>, mirroring WdxHost. The integrator (ViewerWindow) casts to
// HWND and embeds the child window. closeViewer() must be called before
// unload(), while the parent window still exists; when ListCloseWindow is
// not exported closeViewer() falls back to DestroyWindow().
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
    // ListLoadW nor ListLoad is rejected. The INI path passed to
    // ListSetDefaultParams defaults to "<dll base name>.ini" next to the
    // DLL. Blocking: runs arbitrary plugin DllMain code on this thread.
    [[nodiscard]] bool load(const QString& dllPath, QString* error = nullptr);

    // Same as above, but with an explicit plugin INI path (passed verbatim
    // to ListSetDefaultParams as DefaultIniName, with native separators).
    [[nodiscard]] bool load(const QString& dllPath, const QString& iniPath, QString* error = nullptr);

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

    // Detect string returned by ListGetDetectString, or an empty string
    // when the plugin exports no detect string (an empty detect string
    // matches every file).
    [[nodiscard]] QString detectString() const
    {
        return m_detectString;
    }

    // Evaluates the plugin's detect string against `filePath`. Empty detect
    // string matches everything. `showFlags` uses lcp_* (lcp_forceshow
    // makes FORCE true).
    [[nodiscard]] bool matchesFile(const QString& filePath, int showFlags = 0, bool force = false) const;

    // Asks the plugin to display `filePath` as a child window of
    // `parentHwnd` (a native HWND passed as void*). Returns the child
    // HWND (as void*), or nullptr when the plugin declines the file
    // (the normal "not mine" signal: try the next plugin), when no
    // plugin is loaded, or on error; `error` (when given) then explains
    // which. When `showBorder` is false the plugin is asked to draw no
    // border around its window (showFlags = 0 vs lcp_wraptext); when
    // `darkMode` is true lcp_darkmode is added so the plugin can use its
    // dark colour scheme. Blocking: calls plugin code.
    [[nodiscard]] void* loadViewer(void* parentHwnd, const QString& filePath, bool showBorder = true,
                                   QString* error = nullptr, bool darkMode = false) const;

    // Same as loadViewer(), but passes `showFlags` (lcp_* bits) directly to
    // ListLoadW / ListLoad.
    [[nodiscard]] void* loadViewerWithFlags(void* parentHwnd, const QString& filePath, int showFlags,
                                            QString* error = nullptr) const;

    // Reuses the plugin window `currentChildHwnd` (created by this host
    // for `parentHwnd`) to show another file, via ListLoadNext(W) when
    // exported. ListLoadNext(W) returns LISTPLUGIN_OK (0) on success, so
    // this returns `currentChildHwnd` when the call succeeded and nullptr
    // otherwise (with `error` set). `darkMode` adds lcp_darkmode like in
    // loadViewer(). See loadNextViewerResult() for the raw plugin return
    // code.
    [[nodiscard]] void* loadNextViewer(void* parentHwnd, void* currentChildHwnd, const QString& filePath,
                                       bool showBorder = true, QString* error = nullptr,
                                       bool darkMode = false) const;

    // Raw ListLoadNext(W) result: LISTPLUGIN_OK (0) on success or
    // LISTPLUGIN_ERROR (1) on failure / missing export. `showFlags` is
    // passed directly to the plugin.
    [[nodiscard]] int loadNextViewerResult(void* parentHwnd, void* currentChildHwnd, const QString& filePath,
                                           int showFlags, QString* error = nullptr) const;

    // Closes a viewer previously returned by loadViewer() /
    // loadNextViewer(). Calls ListCloseWindow when exported; otherwise the
    // child window is destroyed with DestroyWindow. Null or no-longer-live
    // HWNDs (IsWindow() is false, e.g. the plugin destroyed its own
    // window) are ignored without calling into the plugin.
    void closeViewer(void* childHwnd) const;

    // --- Additional WLX commands -----------------------------------------

    // ListSearchText(W). Returns the plugin result, or LISTPLUGIN_ERROR
    // when not loaded / the export is missing (with `error` set).
    [[nodiscard]] int searchText(void* childHwnd, const QString& text, int searchParams,
                                 QString* error = nullptr) const;

    // ListSearchDialog(child, findNext). Returns LISTPLUGIN_ERROR when the
    // export is missing.
    [[nodiscard]] int searchDialog(void* childHwnd, int findNext) const;

    // ListSendCommand(child, command, parameter). Returns LISTPLUGIN_ERROR
    // when the export is missing.
    [[nodiscard]] int sendCommand(void* childHwnd, int command, int parameter) const;

    // ListPrint(W)(child, file, defPrinter, printFlags, margins). Returns
    // LISTPLUGIN_ERROR when the export is missing.
    [[nodiscard]] int print(void* childHwnd, const QString& filePath, const QString& defPrinter, int printFlags,
                            TcRect* margins) const;

    // ListNotificationReceived(child, message, wParam, lParam). Returns 0
    // when the export is missing.
    [[nodiscard]] int notificationReceived(void* childHwnd, int message, int wParam, int lParam) const;

    // ListGetPreviewBitmap(W)(file, width, height, content, contentLen).
    // Returns the HBITMAP as void*, or nullptr when not loaded / missing
    // export.
    [[nodiscard]] void* previewBitmap(const QString& filePath, int width, int height,
                                      const QByteArray& content = QByteArray()) const;

private:
    void* m_module = nullptr; // HMODULE, kept void* to avoid <windows.h> here
    TcListLoadWFn m_listLoadW = nullptr;
    TcListLoadFn m_listLoadA = nullptr;
    TcListLoadNextWFn m_listLoadNextW = nullptr;
    TcListLoadNextFn m_listLoadNextA = nullptr;
    TcListCloseWindowFn m_closeWindow = nullptr;
    TcListGetDetectStringFn m_getDetectString = nullptr;
    TcListSearchTextWFn m_searchTextW = nullptr;
    TcListSearchTextFn m_searchTextA = nullptr;
    TcListSearchDialogFn m_searchDialog = nullptr;
    TcListSendCommandFn m_sendCommand = nullptr;
    TcListPrintWFn m_printW = nullptr;
    TcListPrintFn m_printA = nullptr;
    TcListNotificationReceivedFn m_notificationReceived = nullptr;
    TcListSetDefaultParamsFn m_setDefaultParams = nullptr;
    TcListGetPreviewBitmapWFn m_previewBitmapW = nullptr;
    TcListGetPreviewBitmapFn m_previewBitmapA = nullptr;
    QString m_dllPath;
    QString m_detectString;
};

} // namespace fc::win
