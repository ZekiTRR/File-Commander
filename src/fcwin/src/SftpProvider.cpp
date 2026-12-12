#include "fcwin/SftpProvider.h"

#include "fccore/Settings.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>

#include <winsock2.h>
#include <ws2tcpip.h>

#include <windows.h>

#include <libssh2.h>
#include <libssh2_sftp.h>

#include <array>
#include <cstdlib>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace fc::win {
namespace {

constexpr std::uint64_t defaultReadCap = 512ull * 1024ull * 1024ull; // 512 MiB when maxBytes == 0
constexpr std::int64_t fileTimeEpochOffsetSeconds = 11644473600ll; // 1601-01-01 -> 1970-01-01

struct SftpHandleDeleter
{
    void operator()(LIBSSH2_SFTP_HANDLE* handle) const noexcept
    {
        if (handle != nullptr)
        {
            libssh2_sftp_close_handle(handle);
        }
    }
};

using SftpHandle = std::unique_ptr<LIBSSH2_SFTP_HANDLE, SftpHandleDeleter>;

// libssh2 global initialization, done once per process: libssh2_init(0) plus
// libssh2_exit() registered with std::atexit so crypto state is released at
// process shutdown.
std::expected<void, QString> ensureLibssh2Initialized()
{
    static std::once_flag once;
    static int initResult = -1;
    std::call_once(once, [] {
        initResult = libssh2_init(0);
        if (initResult == 0)
        {
            std::atexit([] { libssh2_exit(); });
        }
    });
    if (initResult != 0)
    {
        return std::unexpected(QStringLiteral("libssh2_init failed (error %1)").arg(initResult));
    }
    return {};
}

QString sessionErrorMessage(LIBSSH2_SESSION* session)
{
    if (session == nullptr)
    {
        return {};
    }
    char* message = nullptr;
    int messageLength = 0;
    if (libssh2_session_last_error(session, &message, &messageLength, 0) == 0 && message != nullptr)
    {
        return messageLength > 0 ? QString::fromUtf8(message, messageLength) : QString::fromUtf8(message);
    }
    return {};
}

QString sessionError(LIBSSH2_SESSION* session, const QString& context, int errorCode)
{
    QString detail = sessionErrorMessage(session);
    if (detail.isEmpty())
    {
        detail = QStringLiteral("libssh2 error %1").arg(errorCode);
    }
    return QStringLiteral("%1 failed: %2").arg(context, detail);
}

QString sftpError(LIBSSH2_SFTP* sftp, LIBSSH2_SESSION* session, const QString& context, int errorCode)
{
    const unsigned long code = sftp != nullptr ? libssh2_sftp_last_error(sftp) : 0;
    const QString detail = sessionErrorMessage(session);
    if (detail.isEmpty())
    {
        return QStringLiteral("%1 failed (SFTP error %2, libssh2 error %3)").arg(context).arg(code).arg(errorCode);
    }
    return QStringLiteral("%1 failed (SFTP error %2): %3").arg(context).arg(code).arg(detail);
}

// Provider-relative paths go to the server as-is (leading '/' kept), except
// that the empty path means the server's home/current directory.
QByteArray sftpPathBytes(const QString& path)
{
    if (path.isEmpty())
    {
        return QByteArrayLiteral(".");
    }
    return path.toUtf8();
}

QString joinProviderPath(const QString& base, const QString& leaf)
{
    if (base.endsWith(u'/'))
    {
        return base + leaf;
    }
    return base + u'/' + leaf;
}

std::int64_t unixSecondsToFileTimeTicks(unsigned long mtime) noexcept
{
    return (static_cast<std::int64_t>(mtime) + fileTimeEpochOffsetSeconds) * 10000000ll;
}

struct KnownHostsDeleter
{
    void operator()(LIBSSH2_KNOWNHOSTS* hosts) const noexcept
    {
        if (hosts != nullptr)
        {
            libssh2_knownhost_free(hosts);
        }
    }
};

using KnownHosts = std::unique_ptr<LIBSSH2_KNOWNHOSTS, KnownHostsDeleter>;

// OpenSSH-style fingerprint: "SHA256:" + base64(sha256(key blob)) sans padding.
QString hostKeyFingerprint(const char* key, std::size_t length)
{
    const QByteArray digest = QCryptographicHash::hash(QByteArray(key, static_cast<qsizetype>(length)),
                                                       QCryptographicHash::Sha256);
    QString encoded = QString::fromLatin1(digest.toBase64());
    while (encoded.endsWith(u'='))
    {
        encoded.chop(1);
    }
    return QStringLiteral("SHA256:") + encoded;
}

bool isDirectoryAttributes(const LIBSSH2_SFTP_ATTRIBUTES& attributes)
{
    // LIBSSH2_SFTP_S_ISDIR is ((m & 0170000) == 0040000) using the SFTP
    // mode bits reproduced in libssh2_sftp.h.
    return (attributes.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) != 0 && LIBSSH2_SFTP_S_ISDIR(attributes.permissions);
}

} // namespace

SftpProvider::SftpProvider(QString host, int port, VfsCredentials credentials)
    : host_(std::move(host)), port_(port), credentials_(std::move(credentials))
{
}

SftpProvider::~SftpProvider()
{
    disconnect();
}

std::expected<void, QString> SftpProvider::verifyHostKey()
{
    if (!Settings::instance().value(QStringLiteral("sftp/verifyHostKeys"), true).toBool())
    {
        return {};
    }

    auto* session = static_cast<LIBSSH2_SESSION*>(session_);
    std::size_t keyLength = 0;
    int keyType = 0;
    const char* key = libssh2_session_hostkey(session, &keyLength, &keyType);
    if (key == nullptr || keyLength == 0)
    {
        return std::unexpected(
            QStringLiteral("SSH server at '%1' port %2 did not present a host key").arg(host_).arg(port_));
    }

    int keyKind = LIBSSH2_KNOWNHOST_KEY_UNKNOWN;
    switch (keyType)
    {
    case LIBSSH2_HOSTKEY_TYPE_RSA:
        keyKind = LIBSSH2_KNOWNHOST_KEY_SSHRSA;
        break;
    case LIBSSH2_HOSTKEY_TYPE_ECDSA_256:
        keyKind = LIBSSH2_KNOWNHOST_KEY_ECDSA_256;
        break;
    case LIBSSH2_HOSTKEY_TYPE_ECDSA_384:
        keyKind = LIBSSH2_KNOWNHOST_KEY_ECDSA_384;
        break;
    case LIBSSH2_HOSTKEY_TYPE_ECDSA_521:
        keyKind = LIBSSH2_KNOWNHOST_KEY_ECDSA_521;
        break;
    case LIBSSH2_HOSTKEY_TYPE_ED25519:
        keyKind = LIBSSH2_KNOWNHOST_KEY_ED25519;
        break;
    default:
        break;
    }
    const int typemask = LIBSSH2_KNOWNHOST_TYPE_PLAIN | LIBSSH2_KNOWNHOST_KEYENC_RAW | keyKind;

    KnownHosts hosts(libssh2_knownhost_init(session));
    if (!hosts)
    {
        return std::unexpected(QStringLiteral("Cannot initialize known-hosts store for '%1'").arg(host_));
    }
    const QString knownHostsPath =
        QDir(Settings::dataDirectory()).filePath(QStringLiteral("known_hosts"));
    const QByteArray knownHostsBytes = knownHostsPath.toUtf8();
    if (QFileInfo::exists(knownHostsPath))
    {
        const int readResult = libssh2_knownhost_readfile(
            hosts.get(), knownHostsBytes.constData(), LIBSSH2_KNOWNHOST_FILE_OPENSSH);
        if (readResult < 0)
        {
            return std::unexpected(QStringLiteral("Cannot read known_hosts at %1 (libssh2 error %2)")
                                       .arg(QDir::toNativeSeparators(knownHostsPath))
                                       .arg(readResult));
        }
    }

    struct libssh2_knownhost* stored = nullptr;
    const QByteArray hostBytes = host_.toUtf8();
    const int check = libssh2_knownhost_checkp(hosts.get(), hostBytes.constData(), port_, key, keyLength,
                                               typemask, &stored);
    if (check == LIBSSH2_KNOWNHOST_CHECK_MATCH)
    {
        return {};
    }
    if (check == LIBSSH2_KNOWNHOST_CHECK_NOTFOUND)
    {
        // Trust on first use: record the key in OpenSSH format ([host]:port
        // for non-default ports) and accept this connection.
        const QString storedName =
            port_ == 22 ? host_ : QStringLiteral("[%1]:%2").arg(host_).arg(port_);
        const QByteArray nameBytes = storedName.toUtf8();
        const int addResult = libssh2_knownhost_addc(hosts.get(), nameBytes.constData(), nullptr, key,
                                                     keyLength, nullptr, 0, typemask, nullptr);
        if (addResult < 0 || libssh2_knownhost_writefile(hosts.get(), knownHostsBytes.constData(),
                                                         LIBSSH2_KNOWNHOST_FILE_OPENSSH) < 0)
        {
            return std::unexpected(
                QStringLiteral("Cannot record host key for '%1' in %2").arg(host_, QDir::toNativeSeparators(knownHostsPath)));
        }
        return {};
    }
    if (check == LIBSSH2_KNOWNHOST_CHECK_MISMATCH)
    {
        QString expectedFingerprint = QStringLiteral("<unknown>");
        if (stored != nullptr && stored->key != nullptr)
        {
            const QByteArray blob = QByteArray::fromBase64(QByteArray(stored->key));
            if (!blob.isEmpty())
            {
                expectedFingerprint = hostKeyFingerprint(blob.constData(), static_cast<std::size_t>(blob.size()));
            }
        }
        return std::unexpected(
            QStringLiteral("Host key mismatch for '%1' port %2: stored %3, presented %4. "
                           "Refusing to connect; remove the entry from %5 only if the new key is expected.")
                .arg(host_)
                .arg(port_)
                .arg(expectedFingerprint, hostKeyFingerprint(key, keyLength),
                     QDir::toNativeSeparators(knownHostsPath)));
    }
    return std::unexpected(
        QStringLiteral("Host key check failed for '%1' port %2 (libssh2 error %3)").arg(host_).arg(port_).arg(check));
}

std::expected<void, QString> SftpProvider::ensureConnected()
{
    if (sftp_ != nullptr && session_ != nullptr)
    {
        return {};
    }
    disconnect(); // clear any partial state left by a failed attempt

    if (auto initialized = ensureLibssh2Initialized(); !initialized)
    {
        return initialized;
    }

    WSADATA wsaData{};
    const int wsaResult = WSAStartup(MAKEWORD(2, 2), &wsaData);
    if (wsaResult != 0)
    {
        return std::unexpected(QStringLiteral("WSAStartup failed (Winsock error %1)").arg(wsaResult));
    }
    wsaStarted_ = true;

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    const QByteArray hostBytes = host_.toUtf8();
    const std::string service = std::to_string(port_);
    addrinfo* addresses = nullptr;
    const int resolveResult = getaddrinfo(hostBytes.constData(), service.c_str(), &hints, &addresses);
    if (resolveResult != 0 || addresses == nullptr)
    {
        QString message = QStringLiteral("Cannot resolve SFTP host '%1'").arg(host_);
        if (resolveResult != 0)
        {
            message += QStringLiteral(": %1").arg(QString::fromLatin1(gai_strerrorA(resolveResult)));
        }
        if (addresses != nullptr)
        {
            freeaddrinfo(addresses);
        }
        disconnect();
        return std::unexpected(message);
    }

    SOCKET sock = INVALID_SOCKET;
    for (addrinfo* address = addresses; address != nullptr; address = address->ai_next)
    {
        sock = WSASocketW(address->ai_family, address->ai_socktype, address->ai_protocol, nullptr, 0, 0);
        if (sock == INVALID_SOCKET)
        {
            continue;
        }
        // Bound every blocking operation so a stalled server cannot wedge
        // a worker thread forever.
        DWORD timeoutMs = 30000;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
        if (connect(sock, address->ai_addr, static_cast<int>(address->ai_addrlen)) == 0)
        {
            break;
        }
        closesocket(sock);
        sock = INVALID_SOCKET;
    }
    const int connectError = WSAGetLastError();
    freeaddrinfo(addresses);

    if (sock == INVALID_SOCKET)
    {
        disconnect();
        return std::unexpected(
            QStringLiteral("Cannot connect to SFTP host '%1' port %2 (Winsock error %3)")
                .arg(host_)
                .arg(port_)
                .arg(connectError));
    }
    socket_ = reinterpret_cast<void*>(static_cast<std::uintptr_t>(sock));

    LIBSSH2_SESSION* session = libssh2_session_init_ex(nullptr, nullptr, nullptr, nullptr);
    if (session == nullptr)
    {
        disconnect();
        return std::unexpected(QStringLiteral("libssh2_session_init_ex failed for '%1'").arg(host_));
    }
    session_ = session;
    libssh2_session_set_blocking(session, 1);
    libssh2_session_set_timeout(session, 30000);

    int result = libssh2_session_handshake(session, sock);
    if (result != 0)
    {
        const QString message = sessionError(session, QStringLiteral("SSH handshake with '%1'").arg(host_), result);
        disconnect();
        return std::unexpected(message);
    }

    if (auto verified = verifyHostKey(); !verified)
    {
        disconnect();
        return verified;
    }

    const QByteArray usernameBytes = credentials_.username.toUtf8();
    const QByteArray passwordBytes = credentials_.password.toUtf8();
    result = libssh2_userauth_password_ex(session,
                                          usernameBytes.constData(),
                                          static_cast<unsigned int>(usernameBytes.size()),
                                          passwordBytes.constData(),
                                          static_cast<unsigned int>(passwordBytes.size()),
                                          nullptr);
    if (result != 0)
    {
        const QString message =
            sessionError(session,
                         QStringLiteral("Password authentication for '%1' at '%2'")
                             .arg(credentials_.username, host_),
                         result);
        disconnect();
        return std::unexpected(message);
    }

    LIBSSH2_SFTP* sftp = libssh2_sftp_init(session);
    if (sftp == nullptr)
    {
        const QString message = sessionError(session, QStringLiteral("SFTP subsystem init at '%1'").arg(host_), result);
        disconnect();
        return std::unexpected(message);
    }
    sftp_ = sftp;
    return {};
}

void SftpProvider::disconnect()
{
    if (sftp_ != nullptr)
    {
        libssh2_sftp_shutdown(static_cast<LIBSSH2_SFTP*>(sftp_));
        sftp_ = nullptr;
    }
    if (session_ != nullptr)
    {
        auto* session = static_cast<LIBSSH2_SESSION*>(session_);
        session_ = nullptr;
        libssh2_session_disconnect(session, "");
        libssh2_session_free(session);
    }
    if (socket_ != nullptr)
    {
        const auto sock = static_cast<SOCKET>(reinterpret_cast<std::uintptr_t>(socket_));
        socket_ = nullptr;
        closesocket(sock);
    }
    if (wsaStarted_)
    {
        wsaStarted_ = false;
        WSACleanup();
    }
}

std::expected<std::vector<VfsEntryInfo>, QString> SftpProvider::listDirectory(const QString& path)
{
    if (auto connected = ensureConnected(); !connected)
    {
        return std::unexpected(connected.error());
    }

    auto* sftp = static_cast<LIBSSH2_SFTP*>(sftp_);
    auto* session = static_cast<LIBSSH2_SESSION*>(session_);

    const QByteArray pathBytes = sftpPathBytes(path);
    LIBSSH2_SFTP_HANDLE* rawHandle = libssh2_sftp_open_ex(sftp,
                                                         pathBytes.constData(),
                                                         static_cast<unsigned int>(pathBytes.size()),
                                                         0,
                                                         0,
                                                         LIBSSH2_SFTP_OPENDIR);
    if (rawHandle == nullptr)
    {
        return std::unexpected(
            sftpError(sftp, session, QStringLiteral("Open directory '%1'").arg(path), -1));
    }
    const SftpHandle handle(rawHandle);

    std::vector<VfsEntryInfo> entries;
    std::array<char, 512> buffer{};
    while (true)
    {
        LIBSSH2_SFTP_ATTRIBUTES attributes{};
        const int count = libssh2_sftp_readdir_ex(handle.get(), buffer.data(), buffer.size(), nullptr, 0, &attributes);
        if (count == 0)
        {
            break;
        }
        if (count < 0)
        {
            return std::unexpected(
                sftpError(sftp, session, QStringLiteral("Read directory '%1'").arg(path), count));
        }

        const QString name = QString::fromUtf8(buffer.data(), count);
        if (name == QStringLiteral(".") || name == QStringLiteral(".."))
        {
            continue;
        }

        VfsEntryInfo entry;
        entry.name = name;
        entry.isDirectory = isDirectoryAttributes(attributes);
        entry.size = (attributes.flags & LIBSSH2_SFTP_ATTR_SIZE) != 0
                         ? static_cast<std::uint64_t>(attributes.filesize)
                         : 0;
        entry.modifiedTicks = (attributes.flags & LIBSSH2_SFTP_ATTR_ACMODTIME) != 0
                                  ? unixSecondsToFileTimeTicks(attributes.mtime)
                                  : 0;
        entry.attributes = entry.isDirectory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        entries.push_back(std::move(entry));
    }
    return entries;
}

std::expected<QByteArray, QString> SftpProvider::readFile(const QString& path, std::uint64_t maxBytes)
{
    if (auto connected = ensureConnected(); !connected)
    {
        return std::unexpected(connected.error());
    }

    auto* sftp = static_cast<LIBSSH2_SFTP*>(sftp_);
    auto* session = static_cast<LIBSSH2_SESSION*>(session_);
    const std::uint64_t cap = maxBytes == 0 ? defaultReadCap : maxBytes;

    const QByteArray pathBytes = sftpPathBytes(path);
    LIBSSH2_SFTP_HANDLE* rawHandle = libssh2_sftp_open_ex(sftp,
                                                         pathBytes.constData(),
                                                         static_cast<unsigned int>(pathBytes.size()),
                                                         LIBSSH2_FXF_READ,
                                                         0,
                                                         LIBSSH2_SFTP_OPENFILE);
    if (rawHandle == nullptr)
    {
        return std::unexpected(sftpError(sftp, session, QStringLiteral("Open file '%1'").arg(path), -1));
    }
    const SftpHandle handle(rawHandle);

    QByteArray result;
    std::array<char, 64 * 1024> buffer{};
    while (true)
    {
        const ssize_t count = libssh2_sftp_read(handle.get(), buffer.data(), buffer.size());
        if (count < 0)
        {
            return std::unexpected(
                sftpError(sftp, session, QStringLiteral("Read file '%1'").arg(path), static_cast<int>(count)));
        }
        if (count == 0)
        {
            break;
        }
        if (static_cast<std::uint64_t>(result.size()) + static_cast<std::uint64_t>(count) > cap)
        {
            return std::unexpected(QStringLiteral("File '%1' exceeds the %2 byte read limit").arg(path).arg(cap));
        }
        result.append(buffer.data(), static_cast<qsizetype>(count));
    }
    return result;
}

std::expected<void, QString> SftpProvider::writeFile(const QString& path, const QByteArray& data)
{
    if (auto connected = ensureConnected(); !connected)
    {
        return connected;
    }

    auto* sftp = static_cast<LIBSSH2_SFTP*>(sftp_);
    auto* session = static_cast<LIBSSH2_SESSION*>(session_);

    const QByteArray pathBytes = sftpPathBytes(path);
    LIBSSH2_SFTP_HANDLE* rawHandle = libssh2_sftp_open_ex(sftp,
                                                         pathBytes.constData(),
                                                         static_cast<unsigned int>(pathBytes.size()),
                                                         LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | LIBSSH2_FXF_TRUNC,
                                                         0644,
                                                         LIBSSH2_SFTP_OPENFILE);
    if (rawHandle == nullptr)
    {
        return std::unexpected(sftpError(sftp, session, QStringLiteral("Create file '%1'").arg(path), -1));
    }
    const SftpHandle handle(rawHandle);

    qsizetype offset = 0;
    while (offset < data.size())
    {
        const ssize_t count = libssh2_sftp_write(handle.get(),
                                                 data.constData() + offset,
                                                 static_cast<std::size_t>(data.size() - offset));
        if (count < 0)
        {
            return std::unexpected(
                sftpError(sftp, session, QStringLiteral("Write file '%1'").arg(path), static_cast<int>(count)));
        }
        if (count == 0)
        {
            return std::unexpected(QStringLiteral("Write file '%1' failed: no progress").arg(path));
        }
        offset += static_cast<qsizetype>(count);
    }
    return {};
}

std::expected<void, QString> SftpProvider::makeDirectory(const QString& path)
{
    if (auto connected = ensureConnected(); !connected)
    {
        return connected;
    }

    auto* sftp = static_cast<LIBSSH2_SFTP*>(sftp_);
    auto* session = static_cast<LIBSSH2_SESSION*>(session_);

    const QByteArray pathBytes = sftpPathBytes(path);
    const int result = libssh2_sftp_mkdir_ex(sftp,
                                             pathBytes.constData(),
                                             static_cast<unsigned int>(pathBytes.size()),
                                             0755);
    if (result < 0)
    {
        return std::unexpected(
            sftpError(sftp, session, QStringLiteral("Create directory '%1'").arg(path), result));
    }
    return {};
}

std::expected<void, QString> SftpProvider::removePath(const QString& path, bool recursive)
{
    if (auto connected = ensureConnected(); !connected)
    {
        return connected;
    }

    if (path.isEmpty() || path == QStringLiteral("/") || path == QStringLiteral("."))
    {
        return std::unexpected(QStringLiteral("Refusing to remove the SFTP provider root"));
    }

    auto* sftp = static_cast<LIBSSH2_SFTP*>(sftp_);
    auto* session = static_cast<LIBSSH2_SESSION*>(session_);

    const QByteArray pathBytes = sftpPathBytes(path);
    LIBSSH2_SFTP_ATTRIBUTES attributes{};
    const int statResult = libssh2_sftp_stat_ex(sftp,
                                                pathBytes.constData(),
                                                static_cast<unsigned int>(pathBytes.size()),
                                                LIBSSH2_SFTP_LSTAT,
                                                &attributes);
    if (statResult < 0)
    {
        return std::unexpected(sftpError(sftp, session, QStringLiteral("Stat '%1'").arg(path), statResult));
    }

    if (!isDirectoryAttributes(attributes))
    {
        const int result = libssh2_sftp_unlink_ex(sftp,
                                                  pathBytes.constData(),
                                                  static_cast<unsigned int>(pathBytes.size()));
        if (result < 0)
        {
            return std::unexpected(
                sftpError(sftp, session, QStringLiteral("Remove file '%1'").arg(path), result));
        }
        return {};
    }

    if (!recursive)
    {
        // The server reports e.g. LIBSSH2_FX_DIR_NOT_EMPTY for a non-empty
        // directory; propagate that error unchanged.
        const int result = libssh2_sftp_rmdir_ex(sftp,
                                                 pathBytes.constData(),
                                                 static_cast<unsigned int>(pathBytes.size()));
        if (result < 0)
        {
            return std::unexpected(
                sftpError(sftp, session, QStringLiteral("Remove directory '%1'").arg(path), result));
        }
        return {};
    }

    return removeDirectoryRecursive(path);
}

std::expected<void, QString> SftpProvider::removeDirectoryRecursive(const QString& path)
{
    // Assumes ensureConnected() has succeeded (called from removePath, and
    // listDirectory below re-checks it as a no-op). Directory entries coming
    // from readdir describe the link itself, so symlinks to directories are
    // unlinked rather than descended into.
    auto listed = listDirectory(path);
    if (!listed)
    {
        return std::unexpected(listed.error());
    }

    auto* sftp = static_cast<LIBSSH2_SFTP*>(sftp_);
    auto* session = static_cast<LIBSSH2_SESSION*>(session_);

    for (const VfsEntryInfo& entry : *listed)
    {
        const QString childPath = joinProviderPath(path, entry.name);
        if (entry.isDirectory)
        {
            if (auto removed = removeDirectoryRecursive(childPath); !removed)
            {
                return removed;
            }
            continue;
        }
        const QByteArray childBytes = sftpPathBytes(childPath);
        const int result = libssh2_sftp_unlink_ex(sftp,
                                                  childBytes.constData(),
                                                  static_cast<unsigned int>(childBytes.size()));
        if (result < 0)
        {
            return std::unexpected(
                sftpError(sftp, session, QStringLiteral("Remove file '%1'").arg(childPath), result));
        }
    }

    const QByteArray pathBytes = sftpPathBytes(path);
    const int result = libssh2_sftp_rmdir_ex(sftp,
                                             pathBytes.constData(),
                                             static_cast<unsigned int>(pathBytes.size()));
    if (result < 0)
    {
        return std::unexpected(
            sftpError(sftp, session, QStringLiteral("Remove directory '%1'").arg(path), result));
    }
    return {};
}

std::expected<void, QString> SftpProvider::renamePath(const QString& from, const QString& to)
{
    if (auto connected = ensureConnected(); !connected)
    {
        return connected;
    }

    auto* sftp = static_cast<LIBSSH2_SFTP*>(sftp_);
    auto* session = static_cast<LIBSSH2_SESSION*>(session_);

    const QByteArray fromBytes = sftpPathBytes(from);
    const QByteArray toBytes = sftpPathBytes(to);
    // Same flag combination as the libssh2_sftp_rename() macro.
    const int result = libssh2_sftp_rename_ex(sftp,
                                              fromBytes.constData(),
                                              static_cast<unsigned int>(fromBytes.size()),
                                              toBytes.constData(),
                                              static_cast<unsigned int>(toBytes.size()),
                                              LIBSSH2_SFTP_RENAME_OVERWRITE | LIBSSH2_SFTP_RENAME_ATOMIC |
                                                  LIBSSH2_SFTP_RENAME_NATIVE);
    if (result < 0)
    {
        return std::unexpected(
            sftpError(sftp, session, QStringLiteral("Rename '%1' to '%2'").arg(from, to), result));
    }
    return {};
}

std::unique_ptr<VfsProvider> createSftpProvider(const QUrl& authorityUrl, const VfsCredentials& credentials)
{
    VfsCredentials effectiveCredentials = credentials;
    if (effectiveCredentials.username.isEmpty())
    {
        effectiveCredentials.username = authorityUrl.userName();
    }
    if (effectiveCredentials.password.isEmpty())
    {
        effectiveCredentials.password = authorityUrl.password();
    }

    int port = authorityUrl.port(22);
    if (port <= 0 || port > 65535)
    {
        port = 22;
    }
    return std::make_unique<SftpProvider>(authorityUrl.host(), port, effectiveCredentials);
}

} // namespace fc::win
