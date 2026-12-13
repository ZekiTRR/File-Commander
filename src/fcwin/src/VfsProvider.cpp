#include "fcwin/VfsProvider.h"

#include "fcwin/LibrariesProvider.h"
#include "fcwin/RegistryProvider.h"
#include "fcwin/SftpProvider.h"
#include "fcwin/SmbProvider.h"
#include "fcwin/WebDavProvider.h"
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

bool isVfsPath(const QString& path)
{
    return !vfsSchemeOf(path).isEmpty();
}

QString vfsSchemeOf(const QString& path)
{
    static const QStringList schemes = {QStringLiteral("webdav"), QStringLiteral("webdavs"),
                                        QStringLiteral("ftp"), QStringLiteral("ftps"), QStringLiteral("sftp"),
                                        QStringLiteral("mtp"), QStringLiteral("registry"), QStringLiteral("smb"),
                                        QStringLiteral("wsl"), QStringLiteral("libraries")};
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
        return createRegistryProvider(authority);
    }

    // Local-delegation providers: no credentials are consulted (SMB uses the
    // Windows logon session, WSL and Libraries are accessed as the current
    // user by construction), so they never prompt or abort creation.
    if (scheme == QStringLiteral("smb"))
    {
        return createSmbProvider(authority);
    }

    if (scheme == QStringLiteral("wsl"))
    {
        return createWslProvider(authority);
    }

    if (scheme == QStringLiteral("libraries"))
    {
        return createLibrariesProvider(authority);
    }

    if (scheme == QStringLiteral("mtp"))
    {
#ifdef FCWIN_HAVE_MTP
        return createMtpProvider(authority);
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
        return createWebDavProvider(QUrl(authority), *credentials);
    }

    if (scheme == QStringLiteral("ftp") || scheme == QStringLiteral("ftps"))
    {
#ifdef FCWIN_HAVE_FTP
        auto credentials = resolveCredentials();
        if (!credentials)
        {
            return std::unexpected(credentials.error());
        }
        return createFtpProvider(QUrl(authority), *credentials);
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
        return createSftpProvider(QUrl(authority), *credentials);
    }

    return std::unexpected(QStringLiteral("Unsupported virtual-filesystem scheme: %1").arg(scheme));
}

} // namespace fc::win
