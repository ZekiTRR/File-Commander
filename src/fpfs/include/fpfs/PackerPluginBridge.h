#pragma once

#include "fpfs/ArchiveProvider.h"

#include <QString>
#include <QStringList>

#include <expected>
#include <functional>
#include <memory>
#include <vector>

namespace fc {

// WCX PK_PACK_* flags mirrored from the packer-plugin ABI (same numeric
// values as TcPluginApi.h) so fpfs does not need to include fcwin.
inline constexpr int PackerPluginPackMoveFiles = 1;
inline constexpr int PackerPluginPackSavePaths = 2;
inline constexpr int PackerPluginPackEncrypt = 4;

// Hooks bridging ArchiveProvider to a user-supplied packer plugin host (the
// Total Commander WCX integration installed by fcui via
// installWcxArchiveBridge()). fpfs must not depend on fcwin: the application
// wires the plugin host into this bridge once at start-up, and
// ArchiveProvider then treats plugin-handled archives like any other
// supported format. Built-in formats and external archiver definitions keep
// precedence over the plugin fallback.
//
// Hooks may be called from background threads (search, extraction) and must
// not throw; a hook that throws is treated as "not handled" / reported as an
// error.
struct PackerPluginHooks
{
    // Cheap predicate: true when a plugin can browse archivePath.
    std::function<bool(const QString& archivePath)> canHandle;
    // Lists every entry of archivePath. Paths use '/' separators without a
    // leading/trailing '/'; isDirectory marks directories. An error aborts
    // ArchiveProvider::open().
    std::function<std::expected<std::vector<ArchiveEntry>, QString>(const QString& archivePath,
                                                                    const QString& password)> listEntries;
    // Streams the full payload of archivePath/innerPath to sink in chunks;
    // a sink error or a cancelled token aborts the stream.
    std::function<std::expected<void, QString>(const QString& archivePath, const QString& innerPath,
                                               const QString& password, const ArchiveChunkCallback& sink,
                                               const CancelToken& cancel)> streamEntry;
    // True when a plugin can create a new archive at archivePath. An empty
    // pluginName resolves the plugin by archive extension; a non-empty value
    // requires the named plugin (DLL path, file name, base name or display
    // name). Never throws; a missing hook or exception yields false.
    std::function<bool(const QString& archivePath, const QString& pluginName)> canPackNew;
    // Packs srcPath/addList into packedFile through WCX PackFiles. subPath is
    // the archive-internal directory ("" = root); addList entries are names
    // relative to srcPath; flags use the PackerPluginPack* bits. pluginName
    // selects a specific plugin (empty = resolve by packedFile).
    std::function<std::expected<void, QString>(const QString& packedFile, const QString& pluginName,
                                               const QString& subPath, const QString& srcPath,
                                               const QStringList& addList, int flags,
                                               const CancelToken& cancel)> packFiles;
    // True when the plugin handling archivePath supports deleting entries
    // (PK_CAPS_DELETE). Never throws; missing hook/exception yields false.
    std::function<bool(const QString& archivePath)> canDelete;
    // Deletes archive-relative paths from packedFile through WCX
    // DeleteFiles. deleteList entries use '/' separators; a trailing '/'
    // marks a directory. flags is passed through unchanged (0).
    std::function<std::expected<void, QString>(const QString& packedFile, const QStringList& deleteList,
                                               int flags, const CancelToken& cancel)> deleteFiles;
};

// Installs (or replaces) the process-wide hooks. Thread-safe. Passing empty
// hooks disables the plugin fallback.
void setPackerPluginHooks(PackerPluginHooks hooks);

// True when hooks are installed (at least one callback is set).
[[nodiscard]] bool hasPackerPluginHooks();

// True when the installed hooks claim archivePath. Never throws: missing
// hooks, an empty canHandle or an exception from the hook all yield false.
[[nodiscard]] bool packerPluginCanHandle(const QString& archivePath);

// True when the installed hooks can create a new archive at archivePath
// (canPackNew hook). Never throws. `pluginName` empty resolves by path.
[[nodiscard]] bool packerPluginCanPackNew(const QString& archivePath, const QString& pluginName = {});

// Invokes the packFiles hook. Missing hooks, a missing callback or an
// exception surface as an error string.
[[nodiscard]] std::expected<void, QString> packerPluginPackFiles(const QString& packedFile,
                                                                 const QString& pluginName, const QString& subPath,
                                                                 const QString& srcPath, const QStringList& addList,
                                                                 int flags = 0, const CancelToken& cancel = {});

// True when the installed hooks can delete entries from archivePath
// (canDelete hook). Never throws.
[[nodiscard]] bool packerPluginCanDelete(const QString& archivePath);

// Invokes the deleteFiles hook. Missing hooks, a missing callback or an
// exception surface as an error string.
[[nodiscard]] std::expected<void, QString> packerPluginDeleteFiles(const QString& packedFile,
                                                                   const QStringList& deleteList, int flags = 0,
                                                                   const CancelToken& cancel = {});

namespace detail {

// Thread-safe snapshot of the installed hooks. The returned shared_ptr keeps
// the hooks (and their callbacks) alive even if setPackerPluginHooks()
// replaces them later. Every bridge consumer (WcxBackend, ArchiveProvider)
// obtains the hooks through this function instead of a hidden static.
[[nodiscard]] std::shared_ptr<const PackerPluginHooks> packerPluginHooksSnapshot();

}  // namespace detail

}  // namespace fc
