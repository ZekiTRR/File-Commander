#pragma once

#include <QString>
#include <QStringList>

#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace fc::win {

// Kind of a listed entry, as reported by the provider. `Unknown` keeps
// the pre-kind behaviour: callers fall back to isDirectory/attributes.
enum class VfsEntryKind : std::uint8_t
{
    Unknown = 0,
    RegularFile,
    Directory,
    SymbolicLink, // the entry itself is a symlink/junction/reparse point
    Other,        // device, socket, FIFO, ... (not a file or directory)
};

struct VfsEntryInfo
{
    QString name; // leaf name
    bool isDirectory = false;
    std::uint64_t size = 0;
    std::int64_t modifiedTicks = 0; // FILETIME ticks when available, else 0
    std::uint32_t attributes = 0; // FILE_ATTRIBUTE_* bits when known
    VfsEntryKind kind = VfsEntryKind::Unknown;
    // True when the entry itself is a link (symlink/junction/reparse point),
    // as opposed to a regular file/directory the link may point at.
    // Providers set this consistently with kind == SymbolicLink and with
    // FILE_ATTRIBUTE_REPARSE_POINT in attributes when they know.
    bool isLink = false;
    // Link target text when the provider reports it (e.g. FTP LIST " -> ",
    // SFTP readlink); empty when unknown or not a link. Never resolved
    // against the provider by the framework.
    QString linkTarget;
};

struct VfsCredentials
{
    QString username;
    QString password;
};

// Synchronous virtual-filesystem provider. Paths passed to a provider are
// provider-relative: '/' separators, "" or "/" is the provider root (the
// authority/base part of the URL is bound when the provider is created).
// Implementations are used from one worker thread at a time by the panel's
// load/transfer workers.
//
// readFile(maxBytes) semantics, uniform across providers:
//   * maxBytes == 0: no caller limit; the whole file is returned, subject
//     only to the provider's documented safety cap (512 MiB for the FTP,
//     SFTP, WebDAV and MTP providers; the registry provider is bounded by
//     the value size itself). Exceeding the cap is an error, never a
//     silent truncation.
//   * maxBytes > 0: hard cap. A file larger than maxBytes is an ERROR
//     ("exceeds ... byte read limit" style message), never a silent
//     truncation, so whole-file copy callers cannot corrupt data by
//     passing a cap. Callers that want a prefix must use readRange().
// readRange()/forEachChunk() below are the streaming-friendly reads: they
// return at most the requested slice and are short only at EOF.
class VfsProvider
{
public:
    virtual ~VfsProvider() = default;
    VfsProvider(const VfsProvider&) = delete;
    VfsProvider& operator=(const VfsProvider&) = delete;

    [[nodiscard]] virtual std::expected<std::vector<VfsEntryInfo>, QString>
    listDirectory(const QString& path) = 0;
    // See the class comment for the unified maxBytes contract.
    [[nodiscard]] virtual std::expected<QByteArray, QString> readFile(const QString& path,
                                                                      std::uint64_t maxBytes = 0) = 0;
    // Reads up to `length` bytes starting at `offset` (0-based). Fewer
    // bytes are returned only at EOF; offset at/past EOF and length == 0
    // both yield an empty success (length == 0 does not touch the
    // provider). The default implementation loads the whole file through
    // readFile(path, 0) and slices it, so it inherits that call's safety
    // cap; providers with a seekable backend may override it.
    [[nodiscard]] virtual std::expected<QByteArray, QString> readRange(const QString& path,
                                                                       std::uint64_t offset, std::uint64_t length);
    // Streaming helper for copy loops: repeatedly readRange()s `chunkSize`
    // bytes from `offset` and hands each non-empty chunk to `sink`.
    // Stops with success at EOF (a short or empty chunk) or when sink
    // returns false (early stop is not an error). chunkSize == 0 is
    // treated as 64 KiB. The default implementation is built on
    // readRange(), so provider overrides are picked up automatically.
    [[nodiscard]] virtual std::expected<void, QString> forEachChunk(
        const QString& path, std::uint64_t offset, std::uint64_t chunkSize,
        const std::function<bool(const QByteArray&)>& sink);
    [[nodiscard]] virtual std::expected<void, QString> writeFile(const QString& path, const QByteArray& data) = 0;
    [[nodiscard]] virtual std::expected<void, QString> makeDirectory(const QString& path) = 0;
    [[nodiscard]] virtual std::expected<void, QString> removePath(const QString& path, bool recursive) = 0;
    [[nodiscard]] virtual std::expected<void, QString> renamePath(const QString& from, const QString& to) = 0;

    // Invokes a provider-specific verb on `path` (WFX: FsExecuteFile).
    // `path` is provider-relative like every other method; `verb` is the
    // plugin verb ("open", "properties", ...; an empty verb means "open" for
    // WFX). `mainWindowHwnd` is an opaque native parent window handle (HWND
    // on Windows), may be nullptr.
    //
    // Return contract (uniform across providers):
    //   true  - the provider handled the request; *error cleared;
    //   false - *error set: the request failed or the operation is not
    //           supported (the default implementation reports "not
    //           supported");
    //   false - *error cleared: the provider did not handle the request and
    //           the caller should perform its normal open/navigation action
    //           (WFX FS_EXEC_YOURSELF / FS_EXEC_SYMLINK).
    // Providers that have nothing to execute keep the default implementation.
    [[nodiscard]] virtual bool execute(const QString& path, const QString& verb, void* mainWindowHwnd,
                                       QString* error = nullptr);

protected:
    VfsProvider() = default;
};

// Schemes handled by openVfsProvider: webdav://, ftp://, ftps://, sftp://,
// mtp://, registry://, wfx://. Returns false for local paths and archive:// paths.
[[nodiscard]] bool isVfsPath(const QString& path);
[[nodiscard]] QString vfsSchemeOf(const QString& path); // lowercased scheme without "://", empty when not VFS

// Splits a VFS path into provider authority and provider-relative remainder.
// "webdav://host:8080/base/dir/file" -> {"webdav://host:8080", "/base/dir/file"}.
[[nodiscard]] std::pair<QString, QString> splitVfsPath(const QString& path);

// Creates the provider for a VFS path. credentialsProvider is consulted at
// most once per creation (only schemes that need credentials), with the full
// authority URL ("ftp://host") as the prompt key; returning nullopt aborts.
[[nodiscard]] std::expected<std::unique_ptr<VfsProvider>, QString> openVfsProvider(
    const QString& vfsPath,
    const std::function<std::optional<VfsCredentials>(const QString& authority)>& credentialsProvider);

// Wraps `inner` so every public operation is serialized by an internal mutex.
// openVfsProvider() already returns a serialized provider; the factory is
// exposed for tests and for providers created outside it.
[[nodiscard]] std::unique_ptr<VfsProvider> makeSerializedVfsProvider(std::unique_ptr<VfsProvider> inner);

// In-memory (per-process) credential cache: consulted by openVfsProvider
// between the persistent store and the interactive callback, so a login the
// user typed for browsing also serves later background operations in the
// same session without re-prompting. Not persisted.
void cacheVfsCredentials(const QString& authority, const VfsCredentials& credentials);
[[nodiscard]] std::optional<VfsCredentials> cachedVfsCredentials(const QString& authority);
// Drops one authority (e.g. after logout or a rejected login) or every
// cached authority from the in-memory credential cache. The persistent
// Credential Manager entries are not touched.
void clearVfsCredentials(const QString& authority);
void clearAllVfsCredentials();

// Windows Credential Manager storage (per-user vault, DPAPI-backed by the OS):
// targets are namespaced as "FileCommander/<authority>".
void storeCredential(const QString& authority, const VfsCredentials& credentials);
[[nodiscard]] std::optional<VfsCredentials> readCredential(const QString& authority);
void eraseCredential(const QString& authority);

} // namespace fc::win
