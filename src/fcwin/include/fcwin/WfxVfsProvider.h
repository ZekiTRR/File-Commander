#pragma once

#include "fcwin/VfsProvider.h"
#include "fcwin/WfxHost.h"

#include <QByteArray>
#include <QString>

#include <cstdint>
#include <expected>
#include <memory>
#include <vector>

// VFS provider backed by a WFX (Total Commander filesystem) plugin host.
//
// The provider is bound to one WfxPluginHost at creation and forwards every
// operation to it. Paths passed to the provider are provider-relative:
// '/' separators, "" or "/" is the plugin root. ".." segments and NUL are
// rejected so a path cannot escape the plugin root.
//
// Credentials supplied to the factory are stored on the host
// (WfxPluginHost::setCredentials) and handed to the plugin through its
// RequestProc callback (RT_UserName / RT_Password).
//
// readFile uses a temporary download file under the exe-local temp directory
// and follows the unified VfsProvider contract: maxBytes == 0 allows up to
// 512 MiB, a positive maxBytes is a hard cap, and exceeding it is an error
// (never a silent truncation). writeFile uploads through a temporary local
// file. removePath refuses the plugin root.

namespace fc::win {

class WfxVfsProvider final : public VfsProvider
{
public:
    explicit WfxVfsProvider(WfxPluginHost* host, VfsCredentials credentials = {});
    ~WfxVfsProvider() override = default;

    WfxVfsProvider(const WfxVfsProvider&) = delete;
    WfxVfsProvider& operator=(const WfxVfsProvider&) = delete;

    [[nodiscard]] std::expected<std::vector<VfsEntryInfo>, QString> listDirectory(const QString& path) override;
    [[nodiscard]] std::expected<QByteArray, QString> readFile(const QString& path,
                                                              std::uint64_t maxBytes = 0) override;
    [[nodiscard]] std::expected<void, QString> writeFile(const QString& path, const QByteArray& data) override;
    [[nodiscard]] std::expected<void, QString> makeDirectory(const QString& path) override;
    [[nodiscard]] std::expected<void, QString> removePath(const QString& path, bool recursive) override;
    [[nodiscard]] std::expected<void, QString> renamePath(const QString& from, const QString& to) override;
    // FsExecuteFile(W) through the bound host. `path` is normalized like
    // every other provider path (".." and NUL rejected); an empty verb is
    // forwarded as "open". See VfsProvider::execute for the return contract
    // and WfxPluginHost::executeFile for the FS_EXEC_* handling.
    [[nodiscard]] bool execute(const QString& path, const QString& verb, void* mainWindowHwnd,
                               QString* error = nullptr) override;

    [[nodiscard]] WfxPluginHost* host() const noexcept { return m_host; }

private:
    WfxPluginHost* m_host = nullptr;
    VfsCredentials m_credentials;
};

// Creates a WFX VFS provider bound to `host` and its credentials. `host` may
// be null (every operation then reports "WFX plugin is not loaded"); the
// provider does not take ownership of the host.
[[nodiscard]] std::unique_ptr<VfsProvider> createWfxVfsProvider(WfxPluginHost* host,
                                                                VfsCredentials credentials = {});

} // namespace fc::win
