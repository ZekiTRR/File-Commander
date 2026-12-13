#pragma once

#include "fcwin/VfsProvider.h"

#include <QByteArray>
#include <QString>
#include <QUrl>

#include <cstdint>
#include <expected>
#include <memory>
#include <vector>

namespace fc::win {

// SFTP (SSH file transfer) provider backed by libssh2.
//
// The connection is opened lazily on first use (TCP connect, SSH handshake,
// password authentication, then SFTP subsystem init) and is reused by
// subsequent operations. Instances are used from one worker thread at a time,
// matching the VfsProvider contract, so no locking is performed.
//
// Host-key verification: trust-on-first-use against a portable OpenSSH
// known_hosts file at <exe>/config/known_hosts.sftp (Settings::
// dataDirectory() is the exe directory; a legacy <exe>/known_hosts is
// still read and migrated). An unseen host key is recorded and accepted;
// a changed key refuses the connection with both fingerprints in the
// error. Set sftp/verifyHostKeys to false to restore the old
// accept-any-key behavior.
//
// Authentication order (first success wins): ssh-agent identities
// (Pageant / Windows OpenSSH agent via the vendored libssh2 agent API),
// then a private-key file when the sftp/privateKeyPath setting names one
// (unencrypted keys only; pass no passphrase - use an agent for encrypted
// keys), then password authentication with the provider credentials.
// There is no keyboard-interactive auth. Socket and session operations
// are bounded by 30 s timeouts so a stalled server cannot wedge a worker.
class SftpProvider final : public VfsProvider
{
public:
    SftpProvider(QString host, int port, VfsCredentials credentials);
    ~SftpProvider() override;

    SftpProvider(const SftpProvider&) = delete;
    SftpProvider& operator=(const SftpProvider&) = delete;

    [[nodiscard]] std::expected<std::vector<VfsEntryInfo>, QString> listDirectory(const QString& path) override;
    [[nodiscard]] std::expected<QByteArray, QString> readFile(const QString& path,
                                                              std::uint64_t maxBytes = 0) override;
    // Native ranged read: opens the file, seeks to `offset` and reads at
    // most `length` bytes (short only at EOF), so arbitrarily large files
    // stream without hitting readFile's whole-file cap.
    [[nodiscard]] std::expected<QByteArray, QString> readRange(const QString& path, std::uint64_t offset,
                                                               std::uint64_t length) override;
    [[nodiscard]] std::expected<void, QString> writeFile(const QString& path, const QByteArray& data) override;
    [[nodiscard]] std::expected<void, QString> makeDirectory(const QString& path) override;
    [[nodiscard]] std::expected<void, QString> removePath(const QString& path, bool recursive) override;
    [[nodiscard]] std::expected<void, QString> renamePath(const QString& from, const QString& to) override;

private:
    // Opens socket + SSH session + SFTP session on first use; a no-op once
    // connected. On failure all partial state is torn down so a later call
    // may retry the connection from scratch.
    [[nodiscard]] std::expected<void, QString> ensureConnected();
    // TOFU host-key check against the portable known_hosts store; called
    // after the handshake, before authentication.
    [[nodiscard]] std::expected<void, QString> verifyHostKey();
    void disconnect();

    // Recursive-removal helper; assumes ensureConnected() has already run.
    [[nodiscard]] std::expected<void, QString> removeDirectoryRecursive(const QString& path);

    QString host_;
    int port_ = 22;
    VfsCredentials credentials_;

    // Opaque libssh2 / socket handles, kept as void* so libssh2 headers stay
    // private to the .cpp: LIBSSH2_SESSION*, LIBSSH2_SFTP* and SOCKET
    // (stored via uintptr_t) respectively.
    void* session_ = nullptr;
    void* sftp_ = nullptr;
    void* socket_ = nullptr;
    bool wsaStarted_ = false;
};

// Creates an SFTP provider for an authority URL such as sftp://host[:port]
// (default port 22). Userinfo in the URL (sftp://user@host) is used only as a
// fallback when `credentials` leaves the field empty. Connecting is lazy:
// nothing happens until the first provider operation.
[[nodiscard]] std::unique_ptr<VfsProvider> createSftpProvider(const QUrl& authorityUrl,
                                                                const VfsCredentials& credentials);

} // namespace fc::win
