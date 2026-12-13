#pragma once

#include "fcwin/VfsProvider.h"

#include <QUrl>

#include <cstdint>
#include <memory>
#include <optional>

namespace fc::win {

// WebDAV (RFC 4918) provider over WinHTTP. `authorityUrl` looks like
// "webdav://host[:port]" (plain HTTP) or "webdavs://host[:port]" /
// "https://host[:port]" (TLS); the base path stays part of the
// provider-relative paths passed to the methods, as in VfsProvider.
// Synchronous: like VfsProvider, each instance is used from one worker
// thread at a time (the WinHTTP session handle is per instance).
//
// Basic credentials are sent only over TLS or to localhost; on plain
// HTTP to a remote host requests go out unauthenticated. Redirects
// 301/307/308 for GET and PROPFIND are followed manually (WinHTTP's
// automatic policy never replays PROPFIND): the method and body are
// re-sent, the Authorization header is kept only when the target stays
// on the original origin (scheme/host/port), and at most 5 hops are
// followed. Session resolve/connect/send/receive timeouts are bounded.
class WebDavProvider final : public VfsProvider
{
public:
    WebDavProvider(const QUrl& authorityUrl, const VfsCredentials& credentials);
    ~WebDavProvider() override;

    WebDavProvider(const WebDavProvider&) = delete;
    WebDavProvider& operator=(const WebDavProvider&) = delete;

    [[nodiscard]] std::expected<std::vector<VfsEntryInfo>, QString>
    listDirectory(const QString& path) override;
    [[nodiscard]] std::expected<QByteArray, QString> readFile(const QString& path,
                                                              std::uint64_t maxBytes = 0) override;
    // Native ranged read: a GET with "Range: bytes=<offset>-<end>" through
    // the same performRequest machinery as readFile (manual redirects, and
    // the Authorization header only over TLS or to localhost on every hop).
    // A 206 answer is validated against its Content-Range when one is sent
    // (a mismatching start is an error, never wrong bytes). A 200 answer
    // means the server ignored Range: `offset` bytes are then skipped
    // streamingly from the response body instead of being returned, so the
    // caller still receives exactly the requested slice or an EOF short
    // read. HTTP 416 (offset at/past EOF) is an empty success. The readFile
    // 512 MiB cap does not apply because the caller bounds `length`.
    [[nodiscard]] std::expected<QByteArray, QString> readRange(const QString& path, std::uint64_t offset,
                                                               std::uint64_t length) override;
    [[nodiscard]] std::expected<void, QString> writeFile(const QString& path, const QByteArray& data) override;
    [[nodiscard]] std::expected<void, QString> makeDirectory(const QString& path) override;
    [[nodiscard]] std::expected<void, QString> removePath(const QString& path, bool recursive) override;
    [[nodiscard]] std::expected<void, QString> renamePath(const QString& from, const QString& to) override;

private:
    // Ensures a leading '/', strips any trailing '/' (except for the root
    // "/"), then appends '/' again when `collection` is set and the path is
    // not the root: PROPFIND/DELETE/MKCOL collection requests go out with a
    // trailing slash. Servers vary on how strictly they require this, and
    // some tolerate it missing; we consistently send it for collections.
    [[nodiscard]] static QString normalizedPath(const QString& path, bool collection);
    // Percent-encodes each segment of an already-normalized path, keeping '/'.
    [[nodiscard]] static QString encodedPath(const QString& normalizedPlainPath);
    [[nodiscard]] QString origin() const; // "http(s)://host[:port]"
    [[nodiscard]] QString absoluteUrl(const QString& path, bool collection) const;
    // One WinHTTP round trip. Auth/extra headers are added here; the response
    // body is returned on HTTP < 400. When `maxResponseBytes` is set the body
    // read stops there (truncated, or an error when `overflowIsError`).
    // When `rangeStart` is set, a Range header for `*rangeStart` is added on
    // every redirect hop, 206/200 answers are validated/skipped as documented
    // on readRange(), HTTP 416 is an empty (EOF) body, and `maxResponseBytes`
    // bounds the returned slice after any streamed skip.
    [[nodiscard]] std::expected<QByteArray, QString> performRequest(
        const QString& method, const QString& path, bool collection, const QByteArray& requestBody,
        const QStringList& extraHeaders, std::optional<std::uint64_t> maxResponseBytes = std::nullopt,
        bool overflowIsError = false, std::optional<std::uint64_t> rangeStart = std::nullopt) const;

    QUrl m_authorityUrl;
    QString m_authorizationHeader; // "Authorization: Basic ..." or empty
    void* m_session = nullptr; // HINTERNET from WinHttpOpen, closed in the dtor
    std::uint32_t m_sessionError = 0; // GetLastError() when WinHttpOpen failed
};

[[nodiscard]] std::unique_ptr<VfsProvider> createWebDavProvider(const QUrl& authorityUrl,
                                                                const VfsCredentials& credentials);

} // namespace fc::win
