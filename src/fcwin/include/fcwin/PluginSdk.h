#pragma once

#include "fcwin/WcxHost.h"
#include "fcwin/WdxHost.h"
#include "fcwin/WfxHost.h"
#include "fcwin/WlxHost.h"

#include <QHash>
#include <QList>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <array>
#include <expected>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace fc::win {

// Shared, kind-agnostic helpers for Total Commander-style plugin DLLs
// (WDX content, WLX lister/viewer, WCX packer, WFX filesystem).
//
// Runtime hosts: WdxPluginHost (WDX), WlxPluginHost (WLX),
// WcxPluginHost (WCX) and WfxPluginHost (WFX). probePlugin() remains a
// safe, load-free check of PE bitness and required exports. PluginSdk.cpp and
// the per-kind hosts (Wdx/Wlx/Wcx/Wfx) define the full contract.
//
// Portability: configured plugin paths live in fc::Settings (the exe-local
// FileCommander.ini), never in %APPDATA% or any other per-user location.
// The settings schema is:
//
//   plugins/wdx/dlls         QStringList, known WDX DLL paths, in order
//   plugins/wdx/enabledDlls  QStringList, enabled subset of the above
//   plugins/wlx/dlls         ... same for WLX
//   plugins/wlx/enabledDlls
//   plugins/wcx/dlls         known WCX paths
//   plugins/wcx/enabledDlls
//   plugins/wfx/dlls         known WFX paths
//   plugins/wfx/enabledDlls
//
// List order is the preference order: hosts are tried in this order.

enum class PluginKind
{
    Wdx,
    Wlx,
    Wcx,
    Wfx,
};

// "WDX" / "WLX" / "WCX" / "WFX" for display and error messages.
[[nodiscard]] QString pluginKindName(PluginKind kind);

// Lowercase settings group, e.g. "plugins/wdx".
[[nodiscard]] QString pluginKindSettingsGroup(PluginKind kind);

// Known (all configured) DLL paths for `kind`, in preference order, read
// from fc::Settings. Empty when nothing is configured or Settings has not
// been initialized yet.
[[nodiscard]] QStringList configuredPluginPaths(PluginKind kind);

// Enabled DLL paths for `kind`, in preference order, read from fc::Settings.
[[nodiscard]] QStringList enabledPluginPaths(PluginKind kind);

// Parsed Total Commander plugin install manifest (pluginst.inf, section
// [plugininstall]). Keys are matched case-insensitively and values are
// trimmed. `type` is the raw lowercased type= value ("wlx", "wdx",
// "wcx", "wfx", possibly with a "64" suffix or an unknown value);
// `file` is the relative plugin DLL name; `file64`/`file32` are the
// optional file64=/file32= entries for 64-bit/32-bit builds (TC uses
// file64= on 64-bit Windows); `defaultExtension` holds
// defaultExtension=/extension= (comma, semicolon or space separated in
// the file, stored verbatim here).
struct PluginstInf
{
    QString description;
    QString type;
    QString file;
    QString file64;
    QString file32;
    QString defaultDir;
    QString defaultExtension;
    QString version;
};

// Reads and parses pluginst.inf. `path` may be the folder that contains
// the manifest, the manifest file itself, or a plugin DLL (then
// pluginst.inf is looked up next to the DLL and in its parent folder).
// Handles UTF-16LE/BE with BOM, UTF-8 with BOM, and falls back to
// UTF-8 / local 8-bit for BOM-less files. Returns an error when no
// manifest is found or it cannot be read.
[[nodiscard]] std::expected<PluginstInf, QString> readPluginstInf(const QString& path);

// Description from a pluginst.inf found at/next to `dllPath` (same
// lookup rules as readPluginstInf). Empty string when unavailable.
[[nodiscard]] QString pluginDescription(const QString& dllPath);

// Picks the plugin DLL described by `inf` that can be loaded into this
// process. `baseDirectory` is the folder holding pluginst.inf and the
// plugin DLLs; manifest paths are resolved against it (when empty, the
// current working directory is used). On a 64-bit process `file64=`
// wins; when it is absent `file=`/`file32=` is checked with
// inspectPluginPe() and, if it is a 32-bit DLL, an x64 sibling next to
// it is looked up and PE-verified (X.wlx64, X64.wlx, X.dll64, X64.dll
// for any extension). On a 32-bit process `file32=`/`file=` win.
// Returns the absolute path of the chosen DLL. Returns nullopt when the
// manifest names files but none can be loaded into this process (with
// `error` explaining why), or when the manifest names no file at all
// (`error` is left empty so callers can scan the folder).
[[nodiscard]] std::optional<QString> chosenPluginFile(const PluginstInf& inf, const QString& baseDirectory = QString(),
                                                      QString* error = nullptr);

// For a plugin DLL picked directly by the user: returns `dllPath` when
// its PE bitness matches this process, otherwise an x64/x86 sibling next
// to it (same sibling naming as chosenPluginFile()) when one exists and
// can be loaded here. Returns an empty string with `error` set when
// neither can be loaded into this process.
[[nodiscard]] QString pluginFileForHost(const QString& dllPath, QString* error = nullptr);

// Determines the plugin kind from the named exports in the PE export
// directory of `dllPath` without loading or executing the DLL. When
// several signatures match, priority is WLX, WDX, WCX, WFX. Returns
// nullopt when the file is not a readable PE DLL or no signature matches.
[[nodiscard]] std::optional<PluginKind> detectPluginKindFromExports(const QString& dllPath);

struct PluginPeInfo
{
    bool isPe = false;
    bool isDll = false; // IMAGE_FILE_DLL characteristic bit
    bool is64Bit = false; // PE32+ optional header
    quint16 machine = 0; // IMAGE_FILE_MACHINE_*
    QString machineName; // "AMD64", "I386", "ARM64", "unknown (0x....)"
    // Human-readable problem (unreadable file, not a PE, truncated headers,
    // not a DLL). Empty when the file is a well-formed PE DLL image.
    QString error;
};

// Inspects only the PE headers of `dllPath` (via inspectPeFile). Never
// loads the DLL and never executes plugin code, so this is safe to run on
// untrusted files and from a settings UI. Blocking: reads the file.
[[nodiscard]] PluginPeInfo inspectPluginPe(const QString& dllPath);

// True when `dllPath` is a PE DLL whose bitness/machine match this
// process, so LoadLibrary into this process can succeed arch-wise. On
// failure `error` (when given) describes the mismatch in plain words,
// e.g. that a 32-bit plugin cannot load into this 64-bit process.
[[nodiscard]] bool checkPluginBitness(const QString& dllPath, QString* error = nullptr);

struct PluginProbeResult
{
    PluginKind kind = PluginKind::Wdx;
    QString dllPath;
    PluginPeInfo pe;
    QStringList exports; // named exports found in the PE export directory
    // Preferred (wide where applicable) export names a host for this kind
    // looks for. An ANSI (A) alternative satisfies the same requirement;
    // see the per-kind host implementations.
    QStringList requiredExports;
    QStringList missingExports; // required names with no W or A match
    bool hasRequiredExports = false;
    bool bitnessOk = false;
    // Fatal probe problem (missing file, not a PE, not a DLL). May be
    // non-empty while `pe` is still partially filled.
    QString error;
};

// Probes `dllPath` for `kind` without loading it: PE headers + export
// names only. Required exports per kind (alternatives satisfy the same
// group; the preferred name is reported in requiredExports):
//   WDX: ContentGetValueW | ContentGetValue
//   WLX: ListLoadW        | ListLoad
//   WCX: OpenArchiveW | OpenArchive,
//        ReadHeaderExW | ReadHeaderEx | ReadHeaderW | ReadHeader,
//        ProcessFileW | ProcessFile, CloseArchive
//   WFX: FsInitW | FsInit, FsFindFirstW | FsFindFirst,
//        FsFindNextW | FsFindNext, FsFindClose,
//        FsGetFileW | FsGetFile, FsPutFileW | FsPutFile
//        (FsPutFileW | FsPutFile is reported as missing for read-only
//        plugins, but WfxPluginHost::load only requires FsInitW |
//        FsInit, FsFindFirstW | FsFindFirst, FsFindNextW | FsFindNext,
//        FsFindClose and FsGetFileW | FsGetFile; the rest is optional)
// Blocking: reads the whole file (same cost class as inspectPeFile).
[[nodiscard]] PluginProbeResult probePlugin(const QString& dllPath, PluginKind kind);

struct PluginEntry
{
    PluginKind kind = PluginKind::Wdx;
    QString dllPath;
    QString name; // DLL base name without extension, for display/matching
    bool enabled = false; // present in the enabledDlls settings list
    bool loaded = false; // a live host currently holds this DLL (all kinds)
    QString error; // last load/probe problem, when known
};

// Owns the live WDX/WLX/WCX/WFX hosts, resolves which plugin to use for a
// given consumer request, and persists enable/disable state through
// fc::Settings (exe-local INI). This is the integration point for
// consumers: MultiRename asks wdxValueForFile(), the viewer asks
// loadViewerWithPlugins(), archives ask wcxHostForFile(), VFS providers
// ask wfxHost(); none needs to know individual host objects.
//
// loadEnabled() eagerly loads enabled WDX and WLX plugins (legacy
// behaviour). Enabled WCX and WFX plugins are loaded lazily on first
// access (wcxHostForFile(), wfxHost(), wcxHosts(), wfxHosts(),
// ensurePluginsLoaded()) or immediately when enabled through
// setPluginEnabledAndApply(). That lazy loading, lookup and unloading are
// serialized by an internal recursive mutex, so different threads may
// call wcxHostForFile()/wfxHost()/ensurePluginsLoaded() safely. The host
// vectors returned by wdxHosts()/wlxHosts()/wcxHosts()/wfxHosts() are the
// live storage: do not unload/enable/remove concurrently with using a
// pointer or reference returned from this manager, and close any open WLX
// viewer before disabling/unloading its plugin (unloadAll() closes tracked
// viewers first).
class PluginManager final
{
public:
    PluginManager() = default;
    ~PluginManager();

    PluginManager(const PluginManager&) = delete;
    PluginManager& operator=(const PluginManager&) = delete;
    PluginManager(PluginManager&&) = delete;
    PluginManager& operator=(PluginManager&&) = delete;

    // Loads every enabled WDX and WLX plugin from Settings, in preference
    // order, replacing any previously loaded hosts (open WLX viewers are
    // closed first, and all loaded hosts of every kind are unloaded).
    // Enabled WCX/WFX plugins are NOT loaded here; they load lazily on
    // first access (or via setPluginEnabledAndApply()/ensurePluginsLoaded()).
    // Plugins that fail to load are skipped; `error` (when given) then
    // aggregates every failure. Returns true only when every enabled
    // WDX/WLX plugin loaded. Blocking: runs plugin DllMain/init code on
    // this thread.
    [[nodiscard]] bool loadEnabled(QString* error = nullptr);

    // Closes tracked WLX viewers and unloads every loaded host (WDX, WLX,
    // WCX and WFX), forgetting lazy-load attempt state.
    void unloadAll();

    [[nodiscard]] bool isLoaded(PluginKind kind, const QString& dllPath) const;

    // All configured plugins of `kind` (known list, Settings order) with
    // their enabled state. When `probe` is true each entry also carries a
    // probe result in `error` when the PE/exports are not usable; probing
    // reads files, so it is off by default.
    [[nodiscard]] QList<PluginEntry> configuredPlugins(PluginKind kind, bool probe = false) const;

    // Adds `dllPath` to the known list for `kind` (appended at the end,
    // i.e. lowest preference) and, when `enabled`, to the enabled list.
    // Persists through Settings and syncs the INI file. Does not load the
    // plugin; call setPluginEnabledAndApply() or loadEnabled() afterwards.
    void addPluginPath(PluginKind kind, const QString& dllPath, bool enabled = true);

    // Persists the enabled/disabled flag for a known plugin. Plugins not
    // in the known list are added to it (enabled=true appends them).
    // Does not load/unload anything.
    void setPluginEnabled(PluginKind kind, const QString& dllPath, bool enabled);

    // Like setPluginEnabled(), plus applies the change live: enabling
    // loads the plugin now (WCX/WFX through ensurePluginsLoaded()),
    // disabling closes its viewers (WLX) and unloads it. Returns false
    // (with `error` set) when an enable-load fails; the persisted flag
    // still reflects the request.
    [[nodiscard]] bool setPluginEnabledAndApply(PluginKind kind, const QString& dllPath, bool enabled,
                                                QString* error = nullptr);

    // Removes `dllPath` from the known and enabled lists, closes its
    // viewers and unloads it when loaded.
    void removePluginPath(PluginKind kind, const QString& dllPath);

    // --- WCX / WFX host access (enabled plugins are loaded lazily) ---

    // Loaded WCX hosts in preference order. Triggers the lazy load of
    // enabled WCX plugins on first access (errors are ignored; use
    // ensurePluginsLoaded() to observe them). The returned reference is
    // the live storage; do not race with unloadAll()/enable/remove.
    [[nodiscard]] const std::vector<std::unique_ptr<WcxPluginHost>>& wcxHosts() const noexcept;

    // First loaded WCX host that claims `archivePath`, in preference
    // order:
    //   (a) host exports CanYouHandleThisFile -> host->canHandleFile();
    //   (b) otherwise non-empty detect string -> host->canHandleFile();
    //   (c) otherwise defaultExtension/extension from a nearby
    //       pluginst.inf (comma/semicolon/space separated, no dot,
    //       case-insensitive) matched against the file name;
    //   (d) otherwise the host does not claim the file.
    // Hosts with neither CanYouHandle nor a detect string are matched by
    // extension only (no plugin calls; parsed extensions are cached).
    // Lazily loads enabled WCX plugins; thread-safe. nullptr when none
    // matches.
    [[nodiscard]] WcxPluginHost* wcxHostForFile(const QString& archivePath);

    // Loaded WFX hosts in preference order; triggers the lazy load of
    // enabled WFX plugins like wcxHosts().
    [[nodiscard]] const std::vector<std::unique_ptr<WfxPluginHost>>& wfxHosts() const noexcept;

    // Loaded WFX host matching `pluginName` by base name, file name or
    // full path case-insensitively; an empty name returns the first host.
    // Lazily loads enabled WFX plugins; thread-safe. nullptr when none.
    [[nodiscard]] WfxPluginHost* wfxHost(const QString& pluginName);

    // Loads enabled plugins of `kind` that are not loaded yet (missing
    // hosts are attempted once per kind until unloadAll()/enable/remove;
    // failures are remembered). Idempotent and serialized by the manager
    // mutex; for WCX/WFX this is the explicit lazy-load entry point, for
    // WDX/WLX it loads any still-missing enabled hosts. Returns true when
    // every enabled plugin of `kind` is loaded; `error` (when given)
    // aggregates the failures.
    [[nodiscard]] bool ensurePluginsLoaded(PluginKind kind, QString* error = nullptr);

    // --- WDX consumer API (multi-rename "[=<plugin>.<field>]" tokens) ---

    [[nodiscard]] const std::vector<std::unique_ptr<WdxPluginHost>>& wdxHosts() const noexcept
    {
        return m_wdxHosts;
    }

    // Host whose DLL base name (or full path / file name) matches
    // `pluginName` case-insensitively, or nullptr. An empty name returns
    // the first loaded host.
    [[nodiscard]] WdxPluginHost* wdxHost(const QString& pluginName) const;

    // Fetches field `fieldName` (matched case-insensitively against the
    // host's supportedFields()) of plugin `pluginName` for `filePath`,
    // delegating to WdxPluginHost::valueForFile(). An empty pluginName
    // searches every loaded host in order and returns the first hit.
    // Blocking: calls plugin code; enumerates fields on every call, so
    // bulk consumers should cache field indexes themselves.
    [[nodiscard]] std::expected<QVariant, QString> wdxValueForFile(const QString& pluginName,
                                                                   const QString& fieldName,
                                                                   const QString& filePath) const;

    // --- WLX consumer API (viewer) ---

    [[nodiscard]] const std::vector<std::unique_ptr<WlxPluginHost>>& wlxHosts() const noexcept
    {
        return m_wlxHosts;
    }

    // Native HWNDs of viewers currently opened through this manager,
    // mapped to the host that created them. A viewer opened directly on a
    // WlxPluginHost is not tracked here. Entries whose HWND is no longer a
    // live window (the plugin destroyed its own window) are pruned before
    // returning.
    [[nodiscard]] const QHash<void*, WlxPluginHost*>& openViewers() const noexcept;

    // Removes `childHwnd` from the tracked open-viewer map without calling
    // into the plugin. Use when the plugin already destroyed its window
    // (IsWindow(childHwnd) is false), so a stale HWND is never handed to
    // ListCloseWindow. Unknown/null handles are ignored.
    void forgetViewer(void* childHwnd);

    // True when a loaded WLX host would be tried for `path` without
    // calling ListLoad: a host with a non-empty detect string matching
    // `path`. With `includeCatchAll` true, hosts without a detect string
    // (match every file) also count. Lazily loads enabled WLX plugins like
    // wlxHosts(). Used by the viewer to give detect-matching plugins
    // priority over the built-in pages.
    [[nodiscard]] bool hasViewerPluginForPath(const QString& path, bool includeCatchAll = false) const;

    // Tries loaded WLX hosts in preference order until one claims
    // `filePath` (ListLoad returns a non-null child window inside
    // `parentHwnd`): first hosts with a non-empty detect string matching
    // the file, then -- only when `filePath` is an existing directory --
    // hosts with an empty detect string (match anything; e.g. VisualSpace
    // for folders). Catch-all hosts are not offered ordinary files. Hosts
    // whose non-empty detect string does not match are skipped without
    // calling ListLoad and their mismatch is included in the aggregated
    // error. `darkMode` adds lcp_darkmode to the ListLoad flags. The
    // winning child is tracked for closeViewer() / unloadAll();
    // `*usedHost` (when given) receives the winning host. When every host
    // declines, returns nullptr and `*error` (when given) aggregates the
    // declines. `parentHwnd`/`filePath` must outlive the call only; the
    // plugin copies what it needs.
    [[nodiscard]] void* loadViewerWithPlugins(void* parentHwnd, const QString& filePath, bool showBorder = true,
                                              WlxPluginHost** usedHost = nullptr, QString* error = nullptr,
                                              bool darkMode = false);

    // Closes a viewer previously opened with loadViewerWithPlugins()
    // (ListCloseWindow on the owning host when the HWND is still a live
    // window, then untracks it). Unknown, null or dead handles are removed
    // from tracking without calling into the plugin.
    void closeViewer(void* childHwnd);

private:
    [[nodiscard]] WlxPluginHost* wlxHost(const QString& dllPath) const;
    [[nodiscard]] WcxPluginHost* wcxHostForDll(const QString& dllPath) const;
    [[nodiscard]] WfxPluginHost* wfxHostForDll(const QString& dllPath) const;
    [[nodiscard]] bool ensureLoadedLocked(PluginKind kind, QString* error);
    [[nodiscard]] QStringList wcxExtensionsForLocked(const QString& dllPath) const;
    void closeViewersOf(WlxPluginHost* host);
    void unloadHost(WdxPluginHost* host);
    void unloadHost(WlxPluginHost* host);
    void unloadHost(WcxPluginHost* host);
    void unloadHost(WfxPluginHost* host);
    void clearAttemptState(PluginKind kind, const QString& dllPath);

    std::vector<std::unique_ptr<WdxPluginHost>> m_wdxHosts;
    std::vector<std::unique_ptr<WlxPluginHost>> m_wlxHosts;
    std::vector<std::unique_ptr<WcxPluginHost>> m_wcxHosts;
    std::vector<std::unique_ptr<WfxPluginHost>> m_wfxHosts;
    mutable QHash<void*, WlxPluginHost*> m_openViewers; // pruned on openViewers()

    // Guards lazy loading, lookups and unload operations. Recursive so
    // public methods may call each other (e.g. wcxHostForFile() ->
    // ensureLoadedLocked(), setPluginEnabledAndApply() ->
    // ensurePluginsLoaded()) while holding the lock.
    mutable QRecursiveMutex m_mutex;
    // pathKey() -> parsed defaultExtension/extension list from nearby
    // pluginst.inf, only for WCX hosts without CanYouHandle/detect string.
    mutable QHash<QString, QStringList> m_wcxExtensionCache;
    // Per-kind (indexed by static_cast<int>(PluginKind)) lazy-load attempt
    // bookkeeping: paths already attempted and their failure messages.
    std::array<QSet<QString>, 4> m_loadAttempted;
    QHash<QString, QString> m_loadErrors; // "<kind index>:<pathKey>" -> error
};

// Process-wide shared manager: enabled plugins are loaded lazily on first
// call (GUI thread expected, like the hosts themselves). All consumers
// (ViewerWindow WLX, multi-rename WDX) must use this single instance so
// viewers and hosts stay consistent.
[[nodiscard]] PluginManager& sharedPluginManager();

} // namespace fc::win
