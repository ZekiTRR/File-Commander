#include "fcwin/VfsProvider.h"

#include "fcwin/LibrariesProvider.h"
#include "fcwin/PluginSdk.h"
#include "fcwin/RegistryProvider.h"
#include "fcwin/SftpProvider.h"
#include "fcwin/SmbProvider.h"
#include "fcwin/WebDavProvider.h"
#include "fcwin/WfxVfsProvider.h"
#include "fcwin/WslProvider.h"
#ifdef FCWIN_HAVE_FTP
#include "fcwin/FtpProvider.h"
#endif
#ifdef FCWIN_HAVE_MTP
#include "fcwin/MtpProvider.h"
#endif

#include <QUrl>

#include <windows.h>
#include <wincred.h>

#include <QHash>
#include <QMutex>

#include <algorithm>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace fc::win {
namespace {

constexpr wchar_t credentialPrefix[] = L"FileCommander/";

std::wstring credentialTarget(const QString& authority)
{
    return std::wstring(credentialPrefix) + authority.toStdWString();
}

QHash<QString, VfsCredentials>& credentialCache()
{
    static QHash<QString, VfsCredentials> cache;
    return cache;
}

QMutex& credentialCacheMutex()
{
    static QMutex mutex;
    return mutex;
}

} // namespace

void cacheVfsCredentials(const QString& authority, const VfsCredentials& credentials)
{
    const QMutexLocker locker(&credentialCacheMutex());
    credentialCache().insert(authority, credentials);
}

std::optional<VfsCredentials> cachedVfsCredentials(const QString& authority)
{
    const QMutexLocker locker(&credentialCacheMutex());
    const auto it = credentialCache().constFind(authority);
    return it == credentialCache().constEnd() ? std::nullopt : std::optional<VfsCredentials>(it.value());
}

void clearVfsCredentials(const QString& authority)
{
    const QMutexLocker locker(&credentialCacheMutex());
    credentialCache().remove(authority);
}

void clearAllVfsCredentials()
{
    const QMutexLocker locker(&credentialCacheMutex());
    credentialCache().clear();
}

std::expected<QByteArray, QString> VfsProvider::readRange(const QString& path, std::uint64_t offset,
                                                          std::uint64_t length)
{
    if (length == 0)
    {
        return QByteArray{};
    }
    // Default over the whole-file read: inherits readFile(path, 0)'s
    // safety cap, so files beyond the cap error out instead of slicing.
    // Providers override this when they can seek natively.
    std::expected<QByteArray, QString> whole = readFile(path, 0);
    if (!whole)
    {
        return whole;
    }
    const std::uint64_t size = static_cast<std::uint64_t>(whole->size());
    if (offset >= size)
    {
        return QByteArray{};
    }
    const std::uint64_t available = size - offset;
    const std::uint64_t count = std::min(length, available);
    return whole->mid(static_cast<qsizetype>(offset), static_cast<qsizetype>(count));
}

std::expected<void, QString> VfsProvider::forEachChunk(const QString& path, std::uint64_t offset,
                                                       std::uint64_t chunkSize,
                                                       const std::function<bool(const QByteArray&)>& sink)
{
    if (!sink)
    {
        return std::unexpected(QStringLiteral("VFS chunk sink is empty"));
    }
    const std::uint64_t step = chunkSize == 0 ? 64ull * 1024ull : chunkSize;
    std::uint64_t current = offset;
    while (true)
    {
        std::expected<QByteArray, QString> chunk = readRange(path, current, step);
        if (!chunk)
        {
            return std::unexpected(chunk.error());
        }
        if (chunk->isEmpty())
        {
            return {};
        }
        const bool exhausted = static_cast<std::uint64_t>(chunk->size()) < step;
        current += static_cast<std::uint64_t>(chunk->size());
        if (!sink(*chunk))
        {
            return {}; // caller-requested early stop
        }
        if (exhausted)
        {
            return {};
        }
    }
}

bool VfsProvider::execute(const QString& path, const QString& verb, void* mainWindowHwnd, QString* error)
{
    Q_UNUSED(path);
    Q_UNUSED(verb);
    Q_UNUSED(mainWindowHwnd);
    if (error != nullptr)
    {
        *error = QStringLiteral("VFS provider does not support executing entries");
    }
    return false;
}

bool isVfsPath(const QString& path)
{
    return !vfsSchemeOf(path).isEmpty();
}

QString vfsSchemeOf(const QString& path)
{
    static const QStringList schemes = {QStringLiteral("webdav"), QStringLiteral("webdavs"),
                                        QStringLiteral("ftp"), QStringLiteral("ftps"), QStringLiteral("sftp"),
                                        QStringLiteral("mtp"), QStringLiteral("registry"), QStringLiteral("smb"),
                                        QStringLiteral("wsl"), QStringLiteral("libraries"), QStringLiteral("wfx")};
    const qsizetype separator = path.indexOf(QStringLiteral("://"));
    if (separator <= 0)
    {
        return {};
    }
    const QString scheme = path.left(separator).toLower();
    for (const QString& known : schemes)
    {
        if (scheme == known)
        {
            return scheme;
        }
    }
    return {};
}

std::pair<QString, QString> splitVfsPath(const QString& path)
{
    const qsizetype separator = path.indexOf(QStringLiteral("://"));
    if (separator < 0)
    {
        return {QString{}, path};
    }
    const qsizetype authorityEnd = path.indexOf(u'/', separator + 3);
    if (authorityEnd < 0)
    {
        return {path, QStringLiteral("/")};
    }
    return {path.left(authorityEnd), path.mid(authorityEnd)};
}

void storeCredential(const QString& authority, const VfsCredentials& credentials)
{
    const QByteArray passwordBytes = credentials.password.toUtf8();
    const std::wstring targetName = credentialTarget(authority);
    const std::wstring userName = credentials.username.toStdWString();
    CREDENTIALW credential{};
    credential.Type = CRED_TYPE_GENERIC;
    credential.TargetName = const_cast<LPWSTR>(targetName.c_str());
    credential.CredentialBlobSize = static_cast<DWORD>(passwordBytes.size());
    credential.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(passwordBytes.constData()));
    credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
    credential.UserName = const_cast<LPWSTR>(userName.c_str());
    CredWriteW(&credential, 0);
}

std::optional<VfsCredentials> readCredential(const QString& authority)
{
    PCREDENTIALW stored = nullptr;
    if (!CredReadW(credentialTarget(authority).c_str(), CRED_TYPE_GENERIC, 0, &stored) || stored == nullptr)
    {
        return std::nullopt;
    }
    VfsCredentials credentials;
    credentials.username = QString::fromWCharArray(stored->UserName);
    if (stored->CredentialBlob != nullptr && stored->CredentialBlobSize > 0)
    {
        credentials.password =
            QString::fromUtf8(reinterpret_cast<const char*>(stored->CredentialBlob), stored->CredentialBlobSize);
    }
    CredFree(stored);
    return credentials;
}

void eraseCredential(const QString& authority)
{
    CredDeleteW(credentialTarget(authority).c_str(), CRED_TYPE_GENERIC, 0);
}

// Serializes every call into one provider. FTP/SFTP/WebDAV/MTP keep session
// state (handles, COM objects, working directory) that is not reentrant, and
// the panel shares one cached provider between listing, preview, extraction
// and rename workers. The mutex lives inside the provider so every
// shared_ptr copy shares it and no call site can forget to lock.
//
// Every public method is overridden and delegates to m_inner (never to
// this->...): the base defaults chain readRange()->readFile() and
// forEachChunk()->readRange(), which would self-deadlock on a non-recursive
// mutex. Callbacks (the forEachChunk sink) run under the lock and must not
// call back into the same provider.
class SerializedVfsProvider final : public VfsProvider
{
public:
    explicit SerializedVfsProvider(std::unique_ptr<VfsProvider> inner)
        : m_inner(std::move(inner))
    {
    }

    [[nodiscard]] std::expected<std::vector<VfsEntryInfo>, QString>
    listDirectory(const QString& path) override
    {
        const std::lock_guard lock(m_mutex);
        return m_inner->listDirectory(path);
    }

    [[nodiscard]] std::expected<QByteArray, QString> readFile(const QString& path,
                                                              std::uint64_t maxBytes = 0) override
    {
        const std::lock_guard lock(m_mutex);
        return m_inner->readFile(path, maxBytes);
    }

    [[nodiscard]] std::expected<QByteArray, QString> readRange(const QString& path, std::uint64_t offset,
                                                               std::uint64_t length) override
    {
        const std::lock_guard lock(m_mutex);
        return m_inner->readRange(path, offset, length);
    }

    [[nodiscard]] std::expected<void, QString>
    forEachChunk(const QString& path, std::uint64_t offset, std::uint64_t chunkSize,
                 const std::function<bool(const QByteArray&)>& sink) override
    {
        const std::lock_guard lock(m_mutex);
        return m_inner->forEachChunk(path, offset, chunkSize, sink);
    }

    [[nodiscard]] std::expected<void, QString> writeFile(const QString& path, const QByteArray& data) override
    {
        const std::lock_guard lock(m_mutex);
        return m_inner->writeFile(path, data);
    }

    [[nodiscard]] std::expected<void, QString> makeDirectory(const QString& path) override
    {
        const std::lock_guard lock(m_mutex);
        return m_inner->makeDirectory(path);
    }

    [[nodiscard]] std::expected<void, QString> removePath(const QString& path, bool recursive) override
    {
        const std::lock_guard lock(m_mutex);
        return m_inner->removePath(path, recursive);
    }

    [[nodiscard]] std::expected<void, QString> renamePath(const QString& from, const QString& to) override
    {
        const std::lock_guard lock(m_mutex);
        return m_inner->renamePath(from, to);
    }

    [[nodiscard]] bool execute(const QString& path, const QString& verb, void* mainWindowHwnd,
                               QString* error = nullptr) override
    {
        const std::lock_guard lock(m_mutex);
        return m_inner->execute(path, verb, mainWindowHwnd, error);
    }

private:
    std::unique_ptr<VfsProvider> m_inner;
    mutable QMutex m_mutex;
};

std::unique_ptr<VfsProvider> makeSerializedVfsProvider(std::unique_ptr<VfsProvider> inner)
{
    if (inner == nullptr)
    {
        return nullptr;
    }
    return std::make_unique<SerializedVfsProvider>(std::move(inner));
}

std::expected<std::unique_ptr<VfsProvider>, QString> openVfsProvider(
    const QString& vfsPath,
    const std::function<std::optional<VfsCredentials>(const QString& authority)>& credentialsProvider)
{
    const QString scheme = vfsSchemeOf(vfsPath);
    if (scheme.isEmpty())
    {
        return std::unexpected(QStringLiteral("Not a virtual-filesystem path: %1").arg(vfsPath));
    }

    const auto [authority, remainder] = splitVfsPath(vfsPath);
    Q_UNUSED(remainder);

    const auto resolveCredentials = [&]() -> std::expected<VfsCredentials, QString> {
        if (std::optional<VfsCredentials> stored = readCredential(authority))
        {
            return *stored;
        }
        if (std::optional<VfsCredentials> cached = cachedVfsCredentials(authority))
        {
            return *cached;
        }
        if (!credentialsProvider)
        {
            return std::unexpected(QStringLiteral("Credentials required for %1").arg(authority));
        }
        std::optional<VfsCredentials> provided = credentialsProvider(authority);
        if (!provided)
        {
            return std::unexpected(QStringLiteral("Credentials required for %1").arg(authority));
        }
        return *provided;
    };

    if (scheme == QStringLiteral("registry"))
    {
        return makeSerializedVfsProvider(createRegistryProvider(authority));
    }

    // WFX plugins ("wfx://<plugin name>"): the authority names a loaded WFX
    // host; credentials are optional and handed to the plugin's RequestProc.
    if (scheme == QStringLiteral("wfx"))
    {
        const qsizetype separator = authority.indexOf(QStringLiteral("://"));
        const QString pluginName = separator >= 0 ? authority.mid(separator + 3) : authority;
        VfsCredentials credentials;
        if (credentialsProvider)
        {
            std::optional<VfsCredentials> provided = credentialsProvider(authority);
            if (!provided)
            {
                return std::unexpected(QStringLiteral("Credentials required for %1").arg(authority));
            }
            credentials = *provided;
        }
        WfxPluginHost* host = sharedPluginManager().wfxHost(pluginName);
        if (host == nullptr)
        {
            return std::unexpected(QStringLiteral("WFX plugin not found: %1").arg(pluginName));
        }
        return makeSerializedVfsProvider(createWfxVfsProvider(host, credentials));
    }

    // Local-delegation providers: no credentials are consulted (SMB uses the
    // Windows logon session, WSL and Libraries are accessed as the current
    // user by construction), so they never prompt or abort creation.
    if (scheme == QStringLiteral("smb"))
    {
        return makeSerializedVfsProvider(createSmbProvider(authority));
    }

    if (scheme == QStringLiteral("wsl"))
    {
        return makeSerializedVfsProvider(createWslProvider(authority));
    }

    if (scheme == QStringLiteral("libraries"))
    {
        return makeSerializedVfsProvider(createLibrariesProvider(authority));
    }

    if (scheme == QStringLiteral("mtp"))
    {
#ifdef FCWIN_HAVE_MTP
        return makeSerializedVfsProvider(createMtpProvider(authority));
#else
        return std::unexpected(QStringLiteral("MTP provider is not available in this build"));
#endif
    }

    if (scheme == QStringLiteral("webdav") || scheme == QStringLiteral("webdavs"))
    {
        auto credentials = resolveCredentials();
        if (!credentials)
        {
            return std::unexpected(credentials.error());
        }
        return makeSerializedVfsProvider(createWebDavProvider(QUrl(authority), *credentials));
    }

    if (scheme == QStringLiteral("ftp") || scheme == QStringLiteral("ftps"))
    {
#ifdef FCWIN_HAVE_FTP
        auto credentials = resolveCredentials();
        if (!credentials)
        {
            return std::unexpected(credentials.error());
        }
        return makeSerializedVfsProvider(createFtpProvider(QUrl(authority), *credentials));
#else
        return std::unexpected(QStringLiteral("FTP provider is not available in this build"));
#endif
    }

    if (scheme == QStringLiteral("sftp"))
    {
        auto credentials = resolveCredentials();
        if (!credentials)
        {
            return std::unexpected(credentials.error());
        }
        return makeSerializedVfsProvider(createSftpProvider(QUrl(authority), *credentials));
    }

    return std::unexpected(QStringLiteral("Unsupported virtual-filesystem scheme: %1").arg(scheme));
}

} // namespace fc::win
