#pragma once

#include "fcwin/WdxHost.h"
#include "fcwin/WlxHost.h"

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <expected>
#include <memory>
#include <utility>
#include <vector>

namespace fc::win {

// Shared, kind-agnostic helpers for Total Commander-style plugin DLLs
// (WDX content, WLX lister/viewer, WCX packer, WFX filesystem).
//
// Only WDX and WLX have runtime hosts today (WdxPluginHost / WlxPluginHost).
// WCX and WFX are probe-only: probePlugin() reports PE bitness and the
// presence of the exports a future host would need, without loading or
// executing any plugin code. See docs/PLUGIN_SDK.md for the full contract.
//
// Portability: configured plugin paths live in fc::Settings (the exe-local
// FileCommander.ini), never in %APPDATA% or any other per-user location.
// The settings schema is:
//
//   plugins/wdx/dlls         QStringList, known WDX DLL paths, in order
//   plugins/wdx/enabledDlls  QStringList, enabled subset of the above
//   plugins/wlx/dlls         ... same for WLX
//   plugins/wlx/enabledDlls
//   plugins/wcx/dlls         known WCX paths (probe-only today)
//   plugins/wcx/enabledDlls
//   plugins/wfx/dlls         known WFX paths (probe-only today)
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
    // see docs/PLUGIN_SDK.md.
    QStringList requiredExports;
    QStringList missingExports; // required names with no W or A match
    bool hasRequiredExports = false;
    bool bitnessOk = false;
    // Fatal probe problem (missing file, not a PE, not a DLL). May be
    // non-empty while `pe` is still partially filled.
    QString error;
};

// Probes `dllPath` for `kind` without loading it: PE headers + export
// names only. Required exports per kind:
//   WDX: ContentGetValueW | ContentGetValue
//   WLX: ListLoadW        | ListLoad
//   WCX: PackFiles, UnpackFiles, CanPackFile
//   WFX: FsInit, FsFindFirstW | FsFindFirst, FsFindNextW | FsFindNext,
//        FsFindClose, FsGetFileW | FsGetFile, FsPutFileW | FsPutFile
// Blocking: reads the whole file (same cost class as inspectPeFile).
[[nodiscard]] PluginProbeResult probePlugin(const QString& dllPath, PluginKind kind);

struct PluginEntry
{
    PluginKind kind = PluginKind::Wdx;
    QString dllPath;
    QString name; // DLL base name without extension, for display/matching
    bool enabled = false; // present in the enabledDlls settings list
    bool loaded = false; // a live host currently holds this DLL (WDX/WLX)
    QString error; // last load/probe problem, when known
};

// Owns the live WDX/WLX hosts, resolves which plugin to use for a given
// consumer request, and persists enable/disable state through
// fc::Settings (exe-local INI). This is the integration point for
// consumers: MultiRename asks wdxValueForFile(), the viewer asks
// loadViewerWithPlugins(); neither needs to know individual host objects.
//
// WCX/WFX entries are reported by configuredPlugins() but never loaded:
// there is no runtime host for them yet.
//
// Thread safety: none of the methods are thread-safe with respect to each
// other. Serialize externally (call from the GUI thread, or guard with a
// mutex), and close any open WLX viewer before disabling/unloading its
// plugin (unloadAll() closes tracked viewers first).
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
    // closed first). Plugins that fail to load are skipped; `error` (when
    // given) then aggregates every failure. Returns true only when every
    // enabled WDX/WLX plugin loaded. Blocking: runs plugin DllMain/init
    // code on this thread.
    [[nodiscard]] bool loadEnabled(QString* error = nullptr);

    // Closes tracked WLX viewers and unloads every loaded host.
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
    // loads the plugin now, disabling closes its viewers (WLX) and
    // unloads it. Returns false (with `error` set) when an enable-load
    // fails; the persisted flag still reflects the request.
    [[nodiscard]] bool setPluginEnabledAndApply(PluginKind kind, const QString& dllPath, bool enabled,
                                                QString* error = nullptr);

    // Removes `dllPath` from the known and enabled lists, closes its
    // viewers and unloads it when loaded.
    void removePluginPath(PluginKind kind, const QString& dllPath);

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
    // WlxPluginHost is not tracked here.
    [[nodiscard]] const QHash<void*, WlxPluginHost*>& openViewers() const noexcept
    {
        return m_openViewers;
    }

    // Tries each loaded WLX host in preference order until one claims
    // `filePath` (ListLoad returns a non-null child window inside
    // `parentHwnd`). The winning child is tracked for closeViewer() /
    // unloadAll(); `*usedHost` (when given) receives the winning host.
    // When every host declines, returns nullptr and `*error` (when given)
    // aggregates the declines. `parentHwnd`/`filePath` must outlive the
    // call only; the plugin copies what it needs.
    [[nodiscard]] void* loadViewerWithPlugins(void* parentHwnd, const QString& filePath, bool showBorder = true,
                                              WlxPluginHost** usedHost = nullptr, QString* error = nullptr);

    // Closes a viewer previously opened with loadViewerWithPlugins()
    // (ListCloseWindow on the owning host, then untracks it). Unknown or
    // null handles are ignored.
    void closeViewer(void* childHwnd);

private:
    [[nodiscard]] WlxPluginHost* wlxHost(const QString& dllPath) const;
    void closeViewersOf(WlxPluginHost* host);
    void unloadHost(WdxPluginHost* host);
    void unloadHost(WlxPluginHost* host);

    std::vector<std::unique_ptr<WdxPluginHost>> m_wdxHosts;
    std::vector<std::unique_ptr<WlxPluginHost>> m_wlxHosts;
    QHash<void*, WlxPluginHost*> m_openViewers;
};

// Process-wide shared manager: enabled plugins are loaded lazily on first
// call (GUI thread expected, like the hosts themselves). All consumers
// (ViewerWindow WLX, multi-rename WDX) must use this single instance so
// viewers and hosts stay consistent.
[[nodiscard]] PluginManager& sharedPluginManager();

} // namespace fc::win
