#pragma once

#include "fcwin/VfsProvider.h"

#include <QByteArray>
#include <QString>

#include <cstdint>
#include <expected>
#include <memory>
#include <vector>

namespace fc::win {

// Windows SMB (SMB2/3) provider: a thin delegation to the local filesystem
// by UNC path, with no SMB protocol code of its own.
//
// `authority` looks like "smb://server" (a host name, IP address or NetBIOS
// name; any ":port" is dropped because a UNC path cannot carry a port, and
// any "user@" userinfo is dropped because credentials are not taken from the
// URL). The provider-relative paths handed to the methods then start with
// the share name: "/share/dir/file". "" and "/" address the server root,
// which lists the server's shares (NetShareEnum, disk shares only --
// printers/IPC/device shares are skipped).
//
//   smb://server/share/path  ->  \\server\share\path
//
// All operations delegate synchronously to WinAPI/QFile on that UNC path,
// so authentication is whatever the current Windows logon session provides
// (a mapped connection, a Windows Credential Manager entry for the server,
// or guest access). The factory never prompts for credentials; a share that
// needs different credentials must be connected first (net use /
// Credential Manager), which is also how explicit-credential connections
// stay out of the way of ERROR_SESSION_CREDENTIAL_CONFLICT.
//
// readFile follows the unified VfsProvider contract with a documented
// 512 MiB safety cap when maxBytes == 0 (use readRange() for larger files,
// which is overridden here with a native seek). A positive maxBytes is a
// hard cap: exceeding it is an error, never a truncation.
//
// Limitations:
//   * The server root and share roots themselves cannot be removed or
//     renamed, and the server root cannot be created (shares are listed,
//     never managed, through this provider).
//   * Timeout: there is no application-level cancellable timeout for local
//     UNC I/O in fcwin (the 30 s bounds in the FTP/SFTP/WebDAV providers
//     apply to their socket/WinHTTP sessions only), and NetShareEnum has
//     none either. Operations are synchronous WinAPI/QFile calls bounded
//     only by the OS SMB redirector's own timeouts; callers run them on
//     worker threads, so a hung server cannot block the UI, only the
//     worker.
//   * Share enumeration needs the server's RPC share-listing interface
//     (NetShareEnum); servers that refuse it still work for direct
//     smb://server/share paths.
//   * ".." segments are rejected; paths never escape the bound server.
class SmbProvider final : public VfsProvider
{
public:
    explicit SmbProvider(const QString& authority);
    ~SmbProvider() override = default;

    SmbProvider(const SmbProvider&) = delete;
    SmbProvider& operator=(const SmbProvider&) = delete;

    [[nodiscard]] std::expected<std::vector<VfsEntryInfo>, QString> listDirectory(const QString& path) override;
    [[nodiscard]] std::expected<QByteArray, QString> readFile(const QString& path,
                                                              std::uint64_t maxBytes = 0) override;
    // Native ranged read: seeks in the local UNC file, so arbitrarily large
    // files stream without hitting readFile's whole-file cap.
    [[nodiscard]] std::expected<QByteArray, QString> readRange(const QString& path, std::uint64_t offset,
                                                               std::uint64_t length) override;
    [[nodiscard]] std::expected<void, QString> writeFile(const QString& path, const QByteArray& data) override;
    [[nodiscard]] std::expected<void, QString> makeDirectory(const QString& path) override;
    [[nodiscard]] std::expected<void, QString> removePath(const QString& path, bool recursive) override;
    [[nodiscard]] std::expected<void, QString> renamePath(const QString& from, const QString& to) override;

    // UNC server name bound at construction ("" when the authority named no
    // server; every operation then reports the missing server).
    [[nodiscard]] const QString& server() const noexcept { return m_server; }

private:
    QString m_server;
};

// Creates an SMB provider bound to `authority` ("smb://server"). Never
// returns nullptr; an authority without a server yields a provider whose
// operations fail with an explicit "no server" error.
[[nodiscard]] std::unique_ptr<VfsProvider> createSmbProvider(const QString& authority);

} // namespace fc::win
