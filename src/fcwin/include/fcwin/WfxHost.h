#pragma once

#include "fcwin/TcPluginApi.h"
#include "fcwin/VfsProvider.h"

#include <QHash>
#include <QMutex>
#include <QString>
#include <QVariant>
#include <QVector>

#include <cstdint>
#include <expected>
#include <vector>

// Host loader and runtime wrapper for Total Commander / Double Commander WFX
// filesystem plugins using the official filesystem-plugin ABI (fsplugin.h):
//
//   FsInitW / FsInit                    (mandatory, called once per thread)
//   FsFindFirstW / FsFindFirst          (mandatory)
//   FsFindNextW / FsFindNext            (mandatory)
//   FsFindClose                         (mandatory)
//   FsGetFileW / FsGetFile              (mandatory)
//   FsPutFileW / FsPutFile              (optional, read-only plugins omit it)
//   FsMkDirW / FsMkDir                  (optional)
//   FsDeleteFileW / FsDeleteFile        (optional)
//   FsRemoveDirW / FsRemoveDir          (optional)
//   FsRenMovFileW / FsRenMovFile        (optional)
//   FsStatusInfoW / FsStatusInfo        (optional)
//   FsGetDefRootName                    (optional)
//   FsSetDefaultParams                  (optional, called after load)
//   FsSetCryptCallbackW / FsSetCryptCallback (optional, module-wide)
//   FsExecuteFileW / FsExecuteFile      (optional)
//   FsContentGetSupportedField          (optional, ANSI only in the WFX ABI)
//   FsContentGetValueW / FsContentGetValue (optional)
//   FsContentGetSupportedFieldFlags     (optional)
//
// Remote paths accepted by this class are VFS-style: '/' separators, relative
// to the plugin root ("" or "/" is the root, "a/b" is "\a\b" for the plugin).
// Local paths are native Windows paths.
//
// Credentials: WFX plugins obtain a user name / password through their
// RequestProc callback (RT_UserName / RT_Password). setCredentials() stores
// them per host; the callback registry maps the plugin number passed to
// FsInit to that host's credentials. RequestProc never calls back into the
// host mutex.
//
// Thread safety: every plugin call and load/unload is serialized by an
// internal non-recursive mutex. FsInit(W) is invoked once per thread and
// plugin (plugin numbers are unique per load). Callbacks run synchronously
// inside plugin calls while the host mutex is held and never re-enter it.

namespace fc::win {

struct WfxEntry
{
    // Leaf name as reported by FsFindFirst/FsFindNext ("." and ".." are
    // filtered out by the host).
    QString name;
    bool isDirectory = false;
    std::uint64_t size = 0;
    // Modification time as FILETIME ticks (UTC), 0 when unknown.
    std::int64_t modifiedTicks = 0;
    // FILE_ATTRIBUTE_* bits reported by the plugin, with the WFX-specific
    // FILE_ATTRIBUTE_UNIX_MODE (0x80000000) bit masked out.
    std::uint32_t attributes = 0;
    // True when FILE_ATTRIBUTE_REPARSE_POINT is set (symlink / reparse point).
    bool isLink = false;
};

// A content field exposed by a WFX plugin through FsContentGetSupportedField.
struct WfxField
{
    // Zero-based field index passed to FsContentGetValue(W).
    int index = 0;
    QString name;
    QString units;
    // Official field type returned by FsContentGetSupportedField (ft_*).
    int type = ft_nomorefields;
    // FsContentGetSupportedFieldFlags(index), 0 when not exported.
    int flags = 0;
};

class WfxPluginHost final
{
public:
    WfxPluginHost() = default;
    ~WfxPluginHost();

    WfxPluginHost(const WfxPluginHost&) = delete;
    WfxPluginHost& operator=(const WfxPluginHost&) = delete;
    WfxPluginHost(WfxPluginHost&&) = delete;
    WfxPluginHost& operator=(WfxPluginHost&&) = delete;

    // Loads the plugin at `dllPath` (replacing any previously loaded plugin),
    // with the plugin INI placed next to the DLL. See the three-argument
    // overload.
    [[nodiscard]] bool load(const QString& dllPath, QString* error = nullptr);

    // Loads the plugin at `dllPath` (replacing any previously loaded plugin).
    // Dependencies are resolved from the plugin's own folder
    // (LOAD_WITH_ALTERED_SEARCH_PATH). The PE bitness is verified before
    // LoadLibraryExW runs any plugin code. Required exports: FsInitW or
    // FsInit, FsFindFirstW or FsFindFirst, FsFindNextW or FsFindNext,
    // FsFindClose, and FsGetFileW or FsGetFile. On success returns true and,
    // when exported, FsSetDefaultParams has been called once with interface
    // version Low = 0, Hi = 2 and `iniPath` (an empty iniPath means
    // "<dll base name>.ini" next to the DLL). FsGetDefRootName (when exported)
    // is queried into a 256-byte buffer. Blocking: runs arbitrary plugin
    // DllMain/init code.
    [[nodiscard]] bool load(const QString& dllPath, const QString& iniPath, QString* error = nullptr);

    // Unloads the plugin (FreeLibrary), removes its callback registry entry
    // and forgets its exports, root name and credentials. The destructor
    // calls it too.
    void unload();

    [[nodiscard]] bool isLoaded() const noexcept;

    [[nodiscard]] QString dllPath() const;

    // DLL base name without extension, e.g. "zip" for ".../zip.wfx".
    [[nodiscard]] QString pluginName() const;

    // Name reported by FsGetDefRootName, or empty when the plugin exports
    // none. Not used for lookup; informational only.
    [[nodiscard]] QString rootName() const;

    // Credentials returned to the plugin through RequestProc. Thread-safe;
    // updating them does not disturb an operation in progress on another
    // thread beyond the next RequestProc call.
    void setCredentials(const VfsCredentials& credentials);
    [[nodiscard]] VfsCredentials credentials() const;

    // Lists `remotePath` ("" or "/" is the root). "." and ".." entries are
    // filtered; the plugin's FsFindFirst/FsFindNext pair is always closed via
    // FsFindClose.
    [[nodiscard]] std::expected<std::vector<WfxEntry>, QString> listDirectory(const QString& remotePath) const;

    // FsGetFile(W)(remote, local, copyFlags, nullptr). Returns an error unless
    // the plugin returns FS_FILE_OK.
    [[nodiscard]] std::expected<void, QString> getFile(const QString& remotePath, const QString& localPath,
                                                       int copyFlags = 0) const;

    // FsPutFile(W)(local, remote, copyFlags). Returns an error unless the
    // plugin returns FS_FILE_OK.
    [[nodiscard]] std::expected<void, QString> putFile(const QString& localPath, const QString& remotePath,
                                                       int copyFlags = 0) const;

    // FsMkDir(W), wrapped in FsStatusInfo(baseDir, START/END, MKDIR) like
    // Double Commander. Fails when the plugin exports no FsMkDir.
    [[nodiscard]] std::expected<void, QString> makeDirectory(const QString& remotePath) const;

    // FsDeleteFile(W)(remote). Fails when the plugin exports no delete entry.
    [[nodiscard]] std::expected<void, QString> deleteFile(const QString& remotePath) const;

    // FsRemoveDir(W)(remote). Fails when the plugin exports no remove entry.
    [[nodiscard]] std::expected<void, QString> removeDirectory(const QString& remotePath) const;

    // FsRenMovFile(W)(from, to, move, overwrite, nullptr). Returns an error
    // unless the plugin returns FS_FILE_OK.
    [[nodiscard]] std::expected<void, QString> rename(const QString& fromPath, const QString& toPath,
                                                      bool move = true, bool overwrite = true) const;

    // FsExecuteFile(W)(mainWindowHwnd, pluginPath, verb). `remotePath` uses
    // the same VFS-style form as listDirectory and is converted to the
    // plugin's '\'-separated form. An empty `verb` is forwarded as "open"
    // (the TC convention for Enter); otherwise `verb` is passed verbatim
    // ("open", "properties", "chmod", "quote" or a plugin-specific verb).
    // `mainWindowHwnd` is an opaque native parent window (HWND) or nullptr.
    //
    // Return contract:
    //   true  - FS_EXEC_OK: the plugin handled the request; *error cleared;
    //   false - *error set: FS_EXEC_ERROR, unsupported export, plugin not
    //           loaded or initialization failure;
    //   false - *error cleared: FS_EXEC_YOURSELF (the caller should perform
    //           its normal open/execute action) or FS_EXEC_SYMLINK (the
    //           plugin rewrote remoteName to a link target; when
    //           `symlinkTarget` is given it receives that target as a
    //           VFS-style remote path for the caller to navigate to).
    // Any other result code is reported as an error.
    [[nodiscard]] bool executeFile(void* mainWindowHwnd, const QString& remotePath, const QString& verb,
                                   QString* error = nullptr, QString* symlinkTarget = nullptr) const;

    // Enumerates content fields by probing FsContentGetSupportedField
    // indices from 0 until ft_nomorefields (0). Results are cached per
    // loaded plugin instance. Returns empty when the plugin is not loaded or
    // does not export FsContentGetSupportedField.
    [[nodiscard]] QVector<WfxField> contentFields() const;

    // FsContentGetValue(W)(pluginPath, fieldIndex, unitIndex, buffer,
    // 8192, flags). `remotePath` is VFS-style and converted to the plugin
    // path. Returns a QVariant whose type matches the ft_* result code:
    //   ft_numeric_32 (1)      -> QVariant(int)
    //   ft_numeric_64 (2)      -> QVariant(qlonglong)
    //   ft_numeric_floating (3) -> QVariant(double)
    //   ft_date (4)            -> QVariant(QDate)
    //   ft_time (5)            -> QVariant(QTime)
    //   ft_boolean (6)         -> QVariant(bool)
    //   ft_multiplechoice (7)  -> QVariant(QString)
    //   ft_string (8)          -> QVariant(QString)
    //   ft_fulltext (9)        -> QVariant(QString)
    //   ft_datetime (10)       -> QVariant(QDateTime, UTC)
    //   ft_stringw (11)        -> QVariant(QString)
    //   ft_fulltextw (12)      -> QVariant(QString)
    // Negative results (ft_nosuchfield, ft_fileerror, ft_fieldempty,
    // ft_ondemand, ft_notsupported, ft_setcancel) return an invalid QVariant
    // and set *error. ft_delayed (0) is retried once with flags = 0; a
    // second ft_delayed is an error.
    [[nodiscard]] QVariant contentValue(const QString& remotePath, int fieldIndex, int unitIndex = 0, int flags = 0,
                                        QString* error = nullptr) const;

private:
    void unloadLocked();
    [[nodiscard]] bool ensureInitializedLocked() const;

    mutable QMutex m_mutex;

    void* m_module = nullptr; // HMODULE, kept void* to avoid <windows.h> here

    TcFsInitWFn m_initW = nullptr;
    TcFsInitFn m_initA = nullptr;
    TcFsFindFirstWFn m_findFirstW = nullptr;
    TcFsFindFirstFn m_findFirstA = nullptr;
    TcFsFindNextWFn m_findNextW = nullptr;
    TcFsFindNextFn m_findNextA = nullptr;
    TcFsFindCloseFn m_findClose = nullptr;
    TcFsGetFileWFn m_getFileW = nullptr;
    TcFsGetFileFn m_getFileA = nullptr;
    TcFsPutFileWFn m_putFileW = nullptr;
    TcFsPutFileFn m_putFileA = nullptr;
    TcFsMkDirWFn m_mkDirW = nullptr;
    TcFsMkDirFn m_mkDirA = nullptr;
    TcFsDeleteFileWFn m_deleteFileW = nullptr;
    TcFsDeleteFileFn m_deleteFileA = nullptr;
    TcFsRemoveDirWFn m_removeDirW = nullptr;
    TcFsRemoveDirFn m_removeDirA = nullptr;
    TcFsRenMovFileWFn m_renMovW = nullptr;
    TcFsRenMovFileFn m_renMovA = nullptr;
    TcFsStatusInfoWFn m_statusInfoW = nullptr;
    TcFsStatusInfoFn m_statusInfoA = nullptr;
    TcFsSetDefaultParamsFn m_setDefaultParams = nullptr;
    TcFsGetDefRootNameFn m_getDefRootName = nullptr;
    TcFsSetCryptCallbackWFn m_setCryptW = nullptr;
    TcFsSetCryptCallbackFn m_setCryptA = nullptr;
    TcFsExecuteFileWFn m_executeFileW = nullptr;
    TcFsExecuteFileFn m_executeFileA = nullptr;
    TcFsContentGetSupportedFieldFn m_contentGetSupportedField = nullptr;
    TcFsContentGetSupportedFieldFlagsFn m_contentGetSupportedFieldFlags = nullptr;
    TcFsContentGetValueWFn m_contentGetValueW = nullptr;
    TcFsContentGetValueFn m_contentGetValueA = nullptr;

    QString m_dllPath;
    QString m_rootName;
    VfsCredentials m_credentials;
    int m_pluginNr = 0;
    // Cached content fields from FsContentGetSupportedField; guarded by
    // m_mutex and cleared on unload/load.
    mutable QVector<WfxField> m_contentFields;
    mutable bool m_contentFieldsValid = false;
    // Threads that already received FsInit(W) for the current plugin load,
    // mapped to the load generation. Guarded by m_mutex; cleared on
    // unload/load so a re-loaded plugin is initialized again on every thread.
    mutable QHash<Qt::HANDLE, quint64> m_initializedThreads;
    quint64 m_generation = 0;
};

} // namespace fc::win
