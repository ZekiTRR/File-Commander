#include "fpfs/PackerPluginBridge.h"

#include <QDebug>

#include <exception>
#include <memory>
#include <mutex>
#include <utility>

namespace fc {
namespace {

std::mutex& hooksMutex()
{
    static std::mutex mutex;
    return mutex;
}

std::shared_ptr<const PackerPluginHooks>& hooksStorage()
{
    static std::shared_ptr<const PackerPluginHooks> hooks;
    return hooks;
}

}  // namespace

namespace detail {

// Snapshot used by the WCX backend and the ArchiveProvider pack/delete paths.
// The returned shared_ptr keeps the hooks (and their callbacks) alive even if
// setPackerPluginHooks() replaces them later. All access to hooksStorage() is
// serialized by hooksMutex(); callers never touch the hidden static directly.
std::shared_ptr<const PackerPluginHooks> packerPluginHooksSnapshot()
{
    const std::lock_guard<std::mutex> lock(hooksMutex());
    return hooksStorage();
}

}  // namespace detail

void setPackerPluginHooks(PackerPluginHooks hooks)
{
    auto stored = std::make_shared<const PackerPluginHooks>(std::move(hooks));
    const std::lock_guard<std::mutex> lock(hooksMutex());
    hooksStorage() = std::move(stored);
}

namespace {

// Extracts a thread-safe snapshot of the installed hooks. The shared_ptr is
// copied under the mutex and the lock is released before any callback runs.
std::shared_ptr<const PackerPluginHooks> hooksSnapshot()
{
    return detail::packerPluginHooksSnapshot();
}

}  // namespace

bool hasPackerPluginHooks()
{
    const std::shared_ptr<const PackerPluginHooks> hooks = hooksSnapshot();
    return hooks != nullptr && (static_cast<bool>(hooks->canHandle) || static_cast<bool>(hooks->listEntries) ||
                                static_cast<bool>(hooks->streamEntry) || static_cast<bool>(hooks->canPackNew) ||
                                static_cast<bool>(hooks->packFiles) || static_cast<bool>(hooks->canDelete) ||
                                static_cast<bool>(hooks->deleteFiles));
}

bool packerPluginCanHandle(const QString& archivePath)
{
    if (archivePath.trimmed().isEmpty()) {
        return false;
    }
    const std::shared_ptr<const PackerPluginHooks> hooks = hooksSnapshot();
    if (hooks == nullptr || !hooks->canHandle) {
        return false;
    }
    try {
        return hooks->canHandle(archivePath);
    } catch (const std::exception& error) {
        qWarning().noquote() << "packerPluginCanHandle: packer plugin hook threw for" << archivePath << ":"
                             << QString::fromUtf8(error.what());
        return false;
    } catch (...) {
        qWarning().noquote() << "packerPluginCanHandle: packer plugin hook threw an unknown exception for"
                             << archivePath;
        return false;
    }
}

bool packerPluginCanPackNew(const QString& archivePath, const QString& pluginName)
{
    if (archivePath.trimmed().isEmpty()) {
        return false;
    }
    const std::shared_ptr<const PackerPluginHooks> hooks = hooksSnapshot();
    if (hooks == nullptr || !hooks->canPackNew) {
        return false;
    }
    try {
        return hooks->canPackNew(archivePath, pluginName);
    } catch (const std::exception& error) {
        qWarning().noquote() << "packerPluginCanPackNew: packer plugin" << pluginName << "hook threw for"
                             << archivePath << ":" << QString::fromUtf8(error.what());
        return false;
    } catch (...) {
        qWarning().noquote() << "packerPluginCanPackNew: packer plugin" << pluginName
                             << "hook threw an unknown exception for" << archivePath;
        return false;
    }
}

std::expected<void, QString> packerPluginPackFiles(const QString& packedFile, const QString& pluginName,
                                                   const QString& subPath, const QString& srcPath,
                                                   const QStringList& addList, int flags, const CancelToken& cancel)
{
    const std::shared_ptr<const PackerPluginHooks> hooks = hooksSnapshot();
    if (hooks == nullptr || !hooks->packFiles) {
        return std::unexpected(QStringLiteral("WCX packing is not available: no packer plugin bridge is installed"));
    }
    try {
        return hooks->packFiles(packedFile, pluginName, subPath, srcPath, addList, flags, cancel);
    } catch (const std::exception& error) {
        return std::unexpected(QStringLiteral("WCX packer plugin failed to pack '%1': %2")
                                   .arg(packedFile, QString::fromUtf8(error.what())));
    } catch (...) {
        return std::unexpected(QStringLiteral("WCX packer plugin failed to pack '%1'").arg(packedFile));
    }
}

bool packerPluginCanDelete(const QString& archivePath)
{
    if (archivePath.trimmed().isEmpty()) {
        return false;
    }
    const std::shared_ptr<const PackerPluginHooks> hooks = hooksSnapshot();
    if (hooks == nullptr || !hooks->canDelete) {
        return false;
    }
    try {
        return hooks->canDelete(archivePath);
    } catch (const std::exception& error) {
        qWarning().noquote() << "packerPluginCanDelete: packer plugin hook threw for" << archivePath << ":"
                             << QString::fromUtf8(error.what());
        return false;
    } catch (...) {
        qWarning().noquote() << "packerPluginCanDelete: packer plugin hook threw an unknown exception for"
                             << archivePath;
        return false;
    }
}

std::expected<void, QString> packerPluginDeleteFiles(const QString& packedFile, const QStringList& deleteList, int flags,
                                                     const CancelToken& cancel)
{
    const std::shared_ptr<const PackerPluginHooks> hooks = hooksSnapshot();
    if (hooks == nullptr || !hooks->deleteFiles) {
        return std::unexpected(
            QStringLiteral("WCX entry deletion is not available: no packer plugin bridge is installed"));
    }
    try {
        return hooks->deleteFiles(packedFile, deleteList, flags, cancel);
    } catch (const std::exception& error) {
        return std::unexpected(QStringLiteral("WCX packer plugin failed to delete entries from '%1': %2")
                                   .arg(packedFile, QString::fromUtf8(error.what())));
    } catch (...) {
        return std::unexpected(QStringLiteral("WCX packer plugin failed to delete entries from '%1'").arg(packedFile));
    }
}

}  // namespace fc
