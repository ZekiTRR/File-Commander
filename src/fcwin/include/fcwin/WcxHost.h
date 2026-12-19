#pragma once

#include "fcwin/TcPluginApi.h"

#include <QByteArray>
#include <QMutex>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <expected>
#include <functional>
#include <vector>

// Host loader and runtime wrapper for Total Commander / Double Commander WCX
// packer plugins using the official packer-plugin ABI (wcxhead.h / wcxplugin.h):
//
//   OpenArchiveW / OpenArchive            (mandatory, pointer-sized handle)
//   ReadHeaderExW / ReadHeaderEx / ReadHeader
//   ProcessFileW / ProcessFile            (mandatory, 4 pointer arguments)
//   CloseArchive                          (mandatory)
//   GetPackerCaps                         (optional, cached after load)
//   CanYouHandleThisFileW / CanYouHandleThisFile (optional)
//   PackSetDefaultParams                  (optional, called after load)
//   SetChangeVolProcW / SetChangeVolProc  (optional)
//   SetProcessDataProcW / SetProcessDataProc (optional)
//   PkSetCryptCallbackW / PkSetCryptCallback (optional, module-wide)
//
//   PackFilesW / PackFiles                (optional, priority W)
//   DeleteFilesW / DeleteFiles            (optional, priority W)
//
// Memory packing and the configuration dialog are not wrapped by this host.
// Packing/deleting capability is gated by the cached GetPackerCaps() bits
// (PK_CAPS_NEW/PK_CAPS_MODIFY for PackFiles, PK_CAPS_DELETE for DeleteFiles)
// and by the matching export being present.
//
// ABI note: this file deliberately defines local entry-point typedefs for the
// WCX functions whose declarations in fcwin/TcPluginApi.h do not match the
// real SDK ABI:
//   * OpenArchive(W) returns TArcHandle/HANDLE (pointer-sized), not int.
//     Truncating the handle to 32 bits breaks 64-bit plugins.
//   * ProcessFile(W) takes (hArc, operation, destPath, destName), four pointer
//     arguments; the 4th argument is not a name length.
//   * PkSetCryptCallback(W) is a module-wide setter taking
//     (cryptProc, cryptoNr, flags) with no archive handle.
//   * CanYouHandleThisFile(W) is not declared in TcPluginApi.h at all.
// TcPluginApi.h itself is intentionally not modified by this host.
//
// detect string: the real WCX ABI has no GetDetectString export (detection
// happens through CanYouHandleThisFile and pluginst.inf extensions), so
// detectString() is always empty for WCX hosts.
//
// Thread safety: every plugin call and load/unload is serialized by an
// internal non-recursive mutex. The callbacks handed to the plugin run
// synchronously inside a plugin call while that mutex is held; they never
// re-enter the host. load()/unload() may block while plugin code runs.

namespace fc::win {

// Local ABI-correct typedefs for the WCX entry points (see header comment).
using WcxOpenArchiveFn = TcHandle(FC_PLUGIN_CALL*)(tOpenArchiveData* archiveData);
using WcxOpenArchiveWFn = TcHandle(FC_PLUGIN_CALL*)(tOpenArchiveDataW* archiveData);
using WcxProcessFileFn = int(FC_PLUGIN_CALL*)(TcHandle archive, int operation, char* destPath, char* destName);
using WcxProcessFileWFn = int(FC_PLUGIN_CALL*)(TcHandle archive, int operation, wchar_t* destPath,
                                               wchar_t* destName);
using WcxCanYouHandleThisFileFn = TcBool(FC_PLUGIN_CALL*)(char* fileName);
using WcxCanYouHandleThisFileWFn = TcBool(FC_PLUGIN_CALL*)(wchar_t* fileName);
using WcxSetCryptCallbackAFn = void(FC_PLUGIN_CALL*)(TcPkCryptProc cryptProc, int cryptoNr, int flags);
using WcxSetCryptCallbackWFn = void(FC_PLUGIN_CALL*)(TcPkCryptProcW cryptProc, int cryptoNr, int flags);

struct WcxEntry
{
    // Archive-relative path with '/' separators, no leading or trailing '/'.
    QString path;
    bool isDirectory = false;
    std::uint64_t size = 0; // unpacked size
    std::uint64_t packedSize = 0; // stored/compressed size
    // Modification time as FILETIME ticks (UTC), 0 when the plugin supplied none.
    std::int64_t modifiedTicks = 0;
    std::uint32_t crc = 0;
    std::uint32_t attributes = 0; // FILE_ATTRIBUTE_* bits as reported by the plugin
    bool isEncrypted = false; // RHDF_ENCRYPTED in the header flags
};

class WcxPluginHost final
{
public:
    WcxPluginHost() = default;
    ~WcxPluginHost();

    WcxPluginHost(const WcxPluginHost&) = delete;
    WcxPluginHost& operator=(const WcxPluginHost&) = delete;
    WcxPluginHost(WcxPluginHost&&) = delete;
    WcxPluginHost& operator=(WcxPluginHost&&) = delete;

    // Loads the plugin at `dllPath` (replacing any previously loaded plugin),
    // with the plugin INI placed next to the DLL. See the three-argument
    // overload.
    [[nodiscard]] bool load(const QString& dllPath, QString* error = nullptr);

    // Loads the plugin at `dllPath` (replacing any previously loaded plugin).
    // Dependencies are resolved from the plugin's own folder
    // (LOAD_WITH_ALTERED_SEARCH_PATH). The PE bitness is verified before
    // LoadLibraryExW runs any plugin code. Required exports: OpenArchiveW or
    // OpenArchive, ReadHeaderExW or ReadHeaderEx or ReadHeader, ProcessFileW
    // or ProcessFile, and CloseArchive. On success returns true and, when
    // exported, PackSetDefaultParams has been called once with interface
    // version Low = 22, Hi = 2 (the Double Commander WCX convention) and
    // `iniPath` (an empty iniPath means "<dll base name>.ini" next to the
    // DLL). GetPackerCaps (when exported) is queried once and cached. Blocking:
    // runs arbitrary plugin DllMain/init code.
    [[nodiscard]] bool load(const QString& dllPath, const QString& iniPath, QString* error = nullptr);

    // Unloads the plugin (FreeLibrary) and forgets its exports, cached
    // capabilities and paths. The destructor calls it too.
    void unload();

    [[nodiscard]] bool isLoaded() const noexcept;

    [[nodiscard]] QString dllPath() const;

    // Always empty: the WCX ABI has no detect-string export.
    [[nodiscard]] QString detectString() const;

    // Cached GetPackerCaps() result, 0 when the plugin exports none.
    [[nodiscard]] int capabilities() const;

    // True when CanYouHandleThisFileW or CanYouHandleThisFile is exported.
    [[nodiscard]] bool hasCanYouHandle() const;

    // Evaluates the plugin's file-name filter: CanYouHandleThisFileW, then
    // CanYouHandleThisFile, then the (always empty) detect string. False when
    // the plugin exports neither.
    [[nodiscard]] bool canHandleFile(const QString& filePath) const;

    // Lists every entry of `archivePath` (opened with PK_OM_LIST). Header name
    // separators are normalized to '/', leading "./" and "/" are stripped,
    // missing parent directories are synthesized parents-first, and duplicate
    // entries are merged. Pass `password` for encrypted archives.
    [[nodiscard]] std::expected<std::vector<WcxEntry>, QString> listArchive(const QString& archivePath,
                                                                            const QString& password = {}) const;

    // Extracts archive entry `innerPath` from `archivePath` to `destPath`
    // (opened with PK_OM_EXTRACT). Entries before the target are skipped with
    // PK_SKIP; the target is extracted with PK_EXTRACT and destPath passed as
    // DestName (DestPath is null, matching the Double Commander convention).
    // When `isCancelled` is set it is polled between headers and from
    // ProcessDataProc (which aborts the extraction when it returns true). A
    // partially written destination is removed on failure.
    [[nodiscard]] std::expected<void, QString> extractFile(const QString& archivePath, const QString& innerPath,
                                                           const QString& destPath, const QString& password = {},
                                                           std::function<bool()> isCancelled = {}) const;

    // Extracts `innerPath` to a temporary file under the exe-local temp
    // directory and returns its bytes. `maxBytes == 0` allows up to 512 MiB;
    // a larger file is an error (never truncated).
    [[nodiscard]] std::expected<QByteArray, QString> readFile(const QString& archivePath, const QString& innerPath,
                                                              std::uint64_t maxBytes = 0,
                                                              const QString& password = {}) const;

    // True when PK_CAPS_NEW is set and PackFilesW or PackFiles is exported.
    [[nodiscard]] bool canPackNew() const;
    // True when PK_CAPS_DELETE is set and DeleteFilesW or DeleteFiles is
    // exported.
    [[nodiscard]] bool canDelete() const;
    // True when PK_CAPS_MODIFY is set (existing archives can be modified in
    // place through PackFiles/DeleteFiles).
    [[nodiscard]] bool canModify() const;

    // Creates or extends `packedFile` through PackFilesW (then PackFiles).
    // `subPath` is the archive-internal directory ("" = root). `srcPath` is
    // the disk base directory for `addList`; addList entries are relative
    // names (with '/' or '\\' separators) converted here to the double-NUL
    // terminated UTF-16/ANSI list the WCX ABI expects. `flags` uses the
    // PK_PACK_* bits (PK_PACK_SAVE_PATHS is passed by ArchiveProvider).
    // Progress callbacks (SetProcessDataProc/SetChangeVolProc with a null
    // handle, the TC packing convention) are installed before the call; a
    // non-empty `isCancelled` predicate aborts the pack (ProcessDataProc
    // returns false) and is polled after the call.
    [[nodiscard]] std::expected<void, QString> packFiles(const QString& packedFile, const QString& subPath,
                                                         const QString& srcPath, const QStringList& addList,
                                                         int flags = 0, std::function<bool()> isCancelled = {}) const;

    // Deletes entries listed in `deleteList` (archive-relative paths; a
    // trailing '/' marks a directory) from `packedFile` through DeleteFilesW
    // (then DeleteFiles). The list is converted to the double-NUL terminated
    // UTF-16/ANSI form. Requires PK_CAPS_DELETE. `flags` is currently passed
    // through unchanged (TC uses 0).
    [[nodiscard]] std::expected<void, QString> deleteFiles(const QString& packedFile,
                                                           const QStringList& deleteList, int flags = 0,
                                                           std::function<bool()> isCancelled = {}) const;

private:
    struct RawHeader
    {
        QString arcName;
        QString fileName;
        int flags = 0;
        std::uint64_t unpackedSize = 0;
        std::uint64_t packedSize = 0;
        std::uint32_t crc = 0;
        std::int64_t modifiedTicks = 0;
        std::uint32_t attributes = 0;
    };

    void unloadLocked();
    [[nodiscard]] std::expected<TcHandle, QString> openArchiveLocked(const QString& archivePath, int openMode) const;
    [[nodiscard]] int readRawHeaderLocked(TcHandle handle, RawHeader& header) const;
    [[nodiscard]] int processFileLocked(TcHandle handle, int operation, const QString& destPath,
                                        const QString& destName) const;

    mutable QMutex m_mutex;

    void* m_module = nullptr; // HMODULE, kept void* to avoid <windows.h> here

    WcxOpenArchiveWFn m_openArchiveW = nullptr;
    WcxOpenArchiveFn m_openArchiveA = nullptr;
    TcReadHeaderExWFn m_readHeaderExW = nullptr;
    TcReadHeaderExFn m_readHeaderExA = nullptr;
    TcReadHeaderFn m_readHeaderA = nullptr;
    WcxProcessFileWFn m_processFileW = nullptr;
    WcxProcessFileFn m_processFileA = nullptr;
    TcCloseArchiveFn m_closeArchive = nullptr;
    TcPackFilesWFn m_packFilesW = nullptr;
    TcPackFilesFn m_packFilesA = nullptr;
    TcDeleteFilesWFn m_deleteFilesW = nullptr;
    TcDeleteFilesFn m_deleteFilesA = nullptr;
    TcGetPackerCapsFn m_getPackerCaps = nullptr;
    WcxCanYouHandleThisFileWFn m_canYouHandleW = nullptr;
    WcxCanYouHandleThisFileFn m_canYouHandleA = nullptr;
    TcPackSetDefaultParamsFn m_packSetDefaultParams = nullptr;
    TcSetChangeVolProcWFn m_setChangeVolProcW = nullptr;
    TcSetChangeVolProcFn m_setChangeVolProcA = nullptr;
    TcSetProcessDataProcWFn m_setProcessDataProcW = nullptr;
    TcSetProcessDataProcFn m_setProcessDataProcA = nullptr;
    WcxSetCryptCallbackWFn m_setCryptCallbackW = nullptr;
    WcxSetCryptCallbackAFn m_setCryptCallbackA = nullptr;

    QString m_dllPath;
    QString m_detectString;
    int m_capabilities = 0;
};

// One WCX plugin that can create new archives (PK_CAPS_NEW), for the
// "Create archive" format picker.
struct WcxPackFormat
{
    QString dllPath;
    QString displayName;    // pluginst.inf description, else DLL base name
    QStringList extensions; // lowercase, without leading dot, manifest order
};

// Loaded/enabled WCX plugins supporting PK_CAPS_NEW, in preference order.
// Lazily loads enabled WCX plugins through sharedPluginManager(); returns an
// empty list when none are configured/loaded. Never throws.
[[nodiscard]] std::vector<WcxPackFormat> wcxPackFormats();

} // namespace fc::win
