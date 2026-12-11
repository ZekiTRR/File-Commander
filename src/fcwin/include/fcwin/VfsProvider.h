#pragma once

#include <QString>
#include <QStringList>

#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace fc::win {

struct VfsEntryInfo
{
    QString name; // leaf name
    bool isDirectory = false;
    std::uint64_t size = 0;
    std::int64_t modifiedTicks = 0; // FILETIME ticks when available, else 0
    std::uint32_t attributes = 0; // FILE_ATTRIBUTE_* bits when known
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
class VfsProvider
{
public:
    virtual ~VfsProvider() = default;
    VfsProvider(const VfsProvider&) = delete;
    VfsProvider& operator=(const VfsProvider&) = delete;

    [[nodiscard]] virtual std::expected<std::vector<VfsEntryInfo>, QString>
    listDirectory(const QString& path) = 0;
    // maxBytes == 0 means unlimited (bounded by the provider itself).
    [[nodiscard]] virtual std::expected<QByteArray, QString> readFile(const QString& path,
                                                                      std::uint64_t maxBytes = 0) = 0;
    [[nodiscard]] virtual std::expected<void, QString> writeFile(const QString& path, const QByteArray& data) = 0;
    [[nodiscard]] virtual std::expected<void, QString> makeDirectory(const QString& path) = 0;
    [[nodiscard]] virtual std::expected<void, QString> removePath(const QString& path, bool recursive) = 0;
    [[nodiscard]] virtual std::expected<void, QString> renamePath(const QString& from, const QString& to) = 0;

protected:
    VfsProvider() = default;
};

// Schemes handled by openVfsProvider: webdav://, ftp://, sftp://, mtp://,
// registry://. Returns false for local paths and archive:// paths.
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

// In-memory (per-process) credential cache: consulted by openVfsProvider
// between the persistent store and the interactive callback, so a login the
// user typed for browsing also serves later background operations in the
// same session without re-prompting. Not persisted.
void cacheVfsCredentials(const QString& authority, const VfsCredentials& credentials);
[[nodiscard]] std::optional<VfsCredentials> cachedVfsCredentials(const QString& authority);

// Windows Credential Manager storage (per-user vault, DPAPI-backed by the OS):
// targets are namespaced as "FileCommander/<authority>".
void storeCredential(const QString& authority, const VfsCredentials& credentials);
[[nodiscard]] std::optional<VfsCredentials> readCredential(const QString& authority);
void eraseCredential(const QString& authority);

} // namespace fc::win
