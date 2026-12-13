#pragma once

#include "fcwin/VfsProvider.h"

#include <QUrl>

#include <memory>

namespace fc::win {

// Synchronous FTP provider built on the WinINet FTP API (wininet.lib).
//
// One WinINet session handle and one FTP connect handle are created per
// instance (in the constructor, from the authority URL and credentials) and
// closed by the destructor. Instances are used from one worker thread at a
// time, like every VfsProvider. Paths handed to the provider are
// provider-relative ("/dir/file", "" or "/" is the root); the login
// directory reported by the server after connecting is captured as the
// anchor every relative path is resolved against, so operations never
// depend on wherever a previous directory change left the session.
//
// The factory never returns null: the connection is attempted in the
// constructor and, when it failed, every operation reports the stored
// connection error instead (isConnected() lets callers probe eagerly).
//
// ftps:// authorities negotiate TLS through WinINet (INTERNET_FLAG_SECURE
// on the connect and data handles; default port 990 when the authority
// carries no explicit port). Certificate verification is WinINet's
// default: no SECURITY_FLAG_IGNORE_* flag is ever set, so an untrusted or
// mismatched certificate fails the connection - there is deliberately no
// plaintext fallback for ftps://. Plain ftp:// stays plaintext. Session
// connect/send/receive timeouts are bounded at 30 s.
class FtpProvider final : public VfsProvider
{
public:
    FtpProvider(const QUrl& authorityUrl, const VfsCredentials& credentials);
    ~FtpProvider() override;

    FtpProvider(const FtpProvider&) = delete;
    FtpProvider& operator=(const FtpProvider&) = delete;
    FtpProvider(FtpProvider&&) = delete;
    FtpProvider& operator=(FtpProvider&&) = delete;

    [[nodiscard]] bool isConnected() const noexcept { return m_connect != nullptr; }
    [[nodiscard]] bool isSecure() const noexcept { return m_useTls; }
    [[nodiscard]] const QString& connectionError() const noexcept { return m_connectionError; }

    [[nodiscard]] std::expected<std::vector<VfsEntryInfo>, QString>
    listDirectory(const QString& path) override;
    [[nodiscard]] std::expected<QByteArray, QString> readFile(const QString& path,
                                                              std::uint64_t maxBytes) override;
    // Native ranged read. WinINet's FtpOpenFileW has no offset parameter, so
    // a nonzero offset is handed to the server as an FTP REST restart point
    // first (FtpCommandW "REST <offset>", binary transfer type, the same
    // secure session ftps:// already uses) and the file is then opened and
    // read for at most `length` bytes; offset 0 opens directly. A server
    // that refuses REST (or the open after it) yields an explicit error --
    // readRange never silently falls back to reading the whole file and
    // slicing it. Short results mean EOF. The 512 MiB readFile cap does not
    // apply here because the caller bounds `length` (fcops streams in
    // 256 KiB chunks through forEachChunk).
    [[nodiscard]] std::expected<QByteArray, QString> readRange(const QString& path, std::uint64_t offset,
                                                               std::uint64_t length) override;
    [[nodiscard]] std::expected<void, QString> writeFile(const QString& path, const QByteArray& data) override;
    [[nodiscard]] std::expected<void, QString> makeDirectory(const QString& path) override;
    [[nodiscard]] std::expected<void, QString> removePath(const QString& path, bool recursive) override;
    [[nodiscard]] std::expected<void, QString> renamePath(const QString& from, const QString& to) override;

private:
    void openConnection(const QUrl& authorityUrl, const VfsCredentials& credentials);
    [[nodiscard]] std::expected<void, QString> ensureConnected() const;
    // Provider-relative path -> server path anchored at the login directory.
    [[nodiscard]] QString serverPathFor(const QString& providerPath) const;
    // Manual LIST fallback for listDirectory: FtpCommandW "LIST" first, then
    // InternetOpenUrl on an ftp:// URL for the directory. The cwd must
    // already be the target directory when this is called from listDirectory.
    [[nodiscard]] std::expected<std::vector<VfsEntryInfo>, QString>
    listViaListCommand(const QString& normalizedPath) const;

    void* m_session = nullptr; // HINTERNET (opaque here; wininet.h stays in the .cpp)
    void* m_connect = nullptr; // HINTERNET, FTP service handle
    QString m_host;
    int m_port = 21;
    QString m_username;
    QString m_password; // retained only for the InternetOpenUrl LIST fallback
    QString m_rootPath = QStringLiteral("/"); // server login directory anchor
    QString m_connectionError;
    bool m_useTls = false; // ftps:// authority
};

// authorityUrl looks like "ftp://host" or "ftp://host:2121" (default port
// 21), or the ftps:// TLS spellings (default port 990); any userinfo in
// the URL is used only when credentials are empty.
[[nodiscard]] std::unique_ptr<VfsProvider> createFtpProvider(const QUrl& authorityUrl,
                                                             const VfsCredentials& credentials);

} // namespace fc::win
