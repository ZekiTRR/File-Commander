#include "fcwin/WebDavProvider.h"

#include <QDateTime>
#include <QTimeZone>
#include <QXmlStreamReader>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <windows.h>
#include <winhttp.h>

namespace fc::win {
namespace {

// Hard cap for readFile bodies (see readFile).
constexpr std::uint64_t kMaxReadBytes = 512ULL * 1024 * 1024;
constexpr DWORD kChunkBytes = 64 * 1024;

bool isSecureScheme(const QUrl& url)
{
    const QString scheme = url.scheme().toLower();
    // "webdav" is plain HTTP; the TLS spellings are webdavs/https (and wss).
    return scheme == QStringLiteral("webdavs") || scheme == QStringLiteral("https") ||
           scheme == QStringLiteral("wss");
}

int defaultPort(bool secure)
{
    return secure ? 443 : 80;
}

// Synchronous WinHTTP calls report failures via GetLastError() (there is no
// WinGetLastError export); the code is captured immediately after a failure.
QString transportError(const QString& method, const QString& plainPath, DWORD code)
{
    return QStringLiteral("WebDAV transport error for %1 %2 (WinGetLastError=%3)")
        .arg(method, plainPath, QString::number(code));
}

// RAII for HINTERNET handles (same idiom as FileMetadata.cpp).
struct InternetHandleDeleter
{
    void operator()(void* handle) const noexcept
    {
        if (handle != nullptr)
        {
            WinHttpCloseHandle(static_cast<HINTERNET>(handle));
        }
    }
};

using InternetHandle = std::unique_ptr<void, InternetHandleDeleter>;

// RFC 1123 GMT date -> FILETIME ticks (100-ns intervals since 1601-01-01 UTC).
std::int64_t fileTimeTicksFromHttpDate(const QString& text)
{
    const QString trimmed = text.trimmed();
    QDateTime dateTime = QDateTime::fromString(trimmed, QStringLiteral("ddd, dd MMM yyyy hh:mm:ss GMT"));
    if (!dateTime.isValid())
    {
        dateTime = QDateTime::fromString(trimmed, QStringLiteral("ddd, dd MMM yyyy hh:mm:ss 'GMT'"));
    }
    if (!dateTime.isValid())
    {
        dateTime = QDateTime::fromString(trimmed, Qt::ISODateWithMs); // some servers emit ISO 8601
    }
    if (!dateTime.isValid())
    {
        return 0;
    }
    dateTime.setTimeZone(QTimeZone::utc());
    const qint64 millis = dateTime.toMSecsSinceEpoch();
    return (millis + 11644473600000LL) * 10000LL;
}

} // namespace

WebDavProvider::WebDavProvider(const QUrl& authorityUrl, const VfsCredentials& credentials)
{
    m_authorityUrl = authorityUrl;
    if (!credentials.username.isEmpty())
    {
        // Basic auth is set manually on every request. This works over both
        // http and https, but only a TLS endpoint actually protects the
        // credentials on the wire.
        const QByteArray token = (credentials.username + u':' + credentials.password).toUtf8().toBase64();
        m_authorizationHeader = QStringLiteral("Authorization: Basic ") + QString::fromUtf8(token);
    }
    m_session = WinHttpOpen(L"FileCommander/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                            WINHTTP_NO_PROXY_BYPASS, 0);
    if (m_session == nullptr)
    {
        m_sessionError = GetLastError();
    }
}

WebDavProvider::~WebDavProvider()
{
    if (m_session != nullptr)
    {
        WinHttpCloseHandle(static_cast<HINTERNET>(m_session));
    }
}

QString WebDavProvider::normalizedPath(const QString& path, bool collection)
{
    if (path.isEmpty())
    {
        return QStringLiteral("/");
    }
    QString result = path;
    if (!result.startsWith(u'/'))
    {
        result.prepend(u'/');
    }
    while (result.size() > 1 && result.endsWith(u'/'))
    {
        result.chop(1);
    }
    if (collection && result != QStringLiteral("/"))
    {
        result.append(u'/');
    }
    return result;
}

QString WebDavProvider::encodedPath(const QString& normalizedPlainPath)
{
    const QStringList segments = normalizedPlainPath.split(u'/');
    QStringList encoded;
    encoded.reserve(segments.size());
    for (const QString& segment : segments)
    {
        encoded.push_back(QString::fromUtf8(QUrl::toPercentEncoding(segment)));
    }
    return encoded.join(u'/');
}

QString WebDavProvider::origin() const
{
    const bool secure = isSecureScheme(m_authorityUrl);
    QString host = m_authorityUrl.host();
    if (host.contains(u':') && !host.startsWith(u'['))
    {
        host = u'[' + host + u']'; // IPv6 literal
    }
    QString result = (secure ? QStringLiteral("https://") : QStringLiteral("http://")) + host;
    const int port = m_authorityUrl.port(defaultPort(secure));
    if (port != defaultPort(secure))
    {
        result += u':' + QString::number(port);
    }
    return result;
}

QString WebDavProvider::absoluteUrl(const QString& path, bool collection) const
{
    return origin() + encodedPath(normalizedPath(path, collection));
}

std::expected<QByteArray, QString> WebDavProvider::performRequest(const QString& method, const QString& path,
                                                                  bool collection, const QByteArray& requestBody,
                                                                  const QStringList& extraHeaders,
                                                                  std::optional<std::uint64_t> maxResponseBytes,
                                                                  bool overflowIsError) const
{
    const QString plainPath = normalizedPath(path, collection);
    if (m_session == nullptr)
    {
        return std::unexpected(transportError(method, plainPath, m_sessionError));
    }

    const bool secure = isSecureScheme(m_authorityUrl);
    const QString host = m_authorityUrl.host();
    const int port = m_authorityUrl.port(defaultPort(secure));
    const std::wstring hostWide = host.toStdWString();

    InternetHandle connect(WinHttpConnect(static_cast<HINTERNET>(m_session), hostWide.c_str(),
                                          static_cast<INTERNET_PORT>(port), 0));
    if (connect == nullptr)
    {
        const DWORD code = GetLastError();
        return std::unexpected(transportError(method, plainPath, code));
    }

    const std::wstring methodWide = method.toStdWString();
    const std::wstring pathWide = encodedPath(plainPath).toStdWString();
    // Redirects keep WinHTTP's default policy (followed for GET/HEAD).
    InternetHandle request(WinHttpOpenRequest(connect.get(), methodWide.c_str(), pathWide.c_str(), nullptr,
                                              WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              secure ? WINHTTP_FLAG_SECURE : 0));
    if (request == nullptr)
    {
        const DWORD code = GetLastError();
        return std::unexpected(transportError(method, plainPath, code));
    }

    QStringList headers = extraHeaders;
    if (!m_authorizationHeader.isEmpty())
    {
        headers.push_back(m_authorizationHeader);
    }
    const bool hasContentLength =
        std::any_of(headers.cbegin(), headers.cend(),
                    [](const QString& header) { return header.startsWith(QStringLiteral("Content-Length:"), Qt::CaseInsensitive); });
    if (!hasContentLength && (!requestBody.isEmpty() || method == QStringLiteral("PUT")))
    {
        headers.push_back(QStringLiteral("Content-Length: %1").arg(requestBody.size()));
    }
    QString headersText;
    for (const QString& header : headers)
    {
        headersText += header + QStringLiteral("\r\n");
    }
    const std::wstring headersWide = headersText.toStdWString();

    if (!WinHttpSendRequest(request.get(), headersWide.empty() ? nullptr : headersWide.c_str(),
                            headersWide.empty() ? 0 : static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0,
                            static_cast<DWORD>(requestBody.size()), 0))
    {
        const DWORD code = GetLastError();
        return std::unexpected(transportError(method, plainPath, code));
    }

    qsizetype offset = 0;
    while (offset < requestBody.size())
    {
        const DWORD toWrite = static_cast<DWORD>(
            std::min<qsizetype>(requestBody.size() - offset, static_cast<qsizetype>(kChunkBytes)));
        DWORD written = 0;
        if (!WinHttpWriteData(request.get(), requestBody.constData() + offset, toWrite, &written))
        {
            const DWORD code = GetLastError();
            return std::unexpected(transportError(method, plainPath, code));
        }
        if (written == 0)
        {
            return std::unexpected(transportError(method, plainPath, ERROR_WRITE_FAULT));
        }
        offset += static_cast<qsizetype>(written);
    }

    if (!WinHttpReceiveResponse(request.get(), nullptr))
    {
        const DWORD code = GetLastError();
        return std::unexpected(transportError(method, plainPath, code));
    }

    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX))
    {
        const DWORD code = GetLastError();
        return std::unexpected(transportError(method, plainPath, code));
    }
    if (status >= 400)
    {
        return std::unexpected(
            QStringLiteral("WebDAV HTTP %1 for %2 %3").arg(status).arg(method, plainPath));
    }

    QByteArray response;
    std::array<char, kChunkBytes> buffer{};
    while (true)
    {
        DWORD available = static_cast<DWORD>(buffer.size());
        if (!WinHttpReadData(request.get(), buffer.data(), available, &available))
        {
            const DWORD code = GetLastError();
            return std::unexpected(transportError(method, plainPath, code));
        }
        if (available == 0)
        {
            break;
        }
        if (maxResponseBytes.has_value() &&
            static_cast<std::uint64_t>(response.size()) + available > *maxResponseBytes)
        {
            if (overflowIsError)
            {
                return std::unexpected(QStringLiteral("WebDAV response for %1 %2 exceeds %3 bytes")
                                           .arg(method, plainPath, QString::number(*maxResponseBytes)));
            }
            const std::uint64_t room = *maxResponseBytes - static_cast<std::uint64_t>(response.size());
            response.append(buffer.data(), static_cast<qsizetype>(std::min<std::uint64_t>(available, room)));
            break;
        }
        response.append(buffer.data(), static_cast<qsizetype>(available));
    }
    return response;
}

std::expected<std::vector<VfsEntryInfo>, QString> WebDavProvider::listDirectory(const QString& path)
{
    const QByteArray body =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<D:propfind xmlns:D=\"DAV:\"><D:prop>"
        "<D:displayname/><D:resourcetype/><D:getcontentlength/><D:getlastmodified/>"
        "</D:prop></D:propfind>";
    const std::expected<QByteArray, QString> result =
        performRequest(QStringLiteral("PROPFIND"), path, /*collection=*/true, body,
                       {QStringLiteral("Depth: 1"), QStringLiteral("Content-Type: application/xml; charset=utf-8")});
    if (!result)
    {
        return std::unexpected(result.error());
    }

    const QByteArray xml = *result;
    QXmlStreamReader reader(xml);
    std::vector<VfsEntryInfo> entries;
    bool inResponse = false;
    VfsEntryInfo current;
    QString href;
    QString displayName;

    while (!reader.atEnd())
    {
        const QXmlStreamReader::TokenType token = reader.readNext();
        if (token == QXmlStreamReader::StartElement)
        {
            const QString element = reader.name().toString();
            if (element == QStringLiteral("response"))
            {
                inResponse = true;
                current = VfsEntryInfo{};
                href.clear();
                displayName.clear();
            }
            else if (inResponse)
            {
                if (element == QStringLiteral("href"))
                {
                    href = reader.readElementText().trimmed();
                }
                else if (element == QStringLiteral("displayname"))
                {
                    displayName = reader.readElementText().trimmed();
                }
                else if (element == QStringLiteral("collection"))
                {
                    current.isDirectory = true; // <D:collection/> inside resourcetype
                }
                else if (element == QStringLiteral("getcontentlength"))
                {
                    bool ok = false;
                    const std::uint64_t size = reader.readElementText().trimmed().toULongLong(&ok);
                    if (ok)
                    {
                        current.size = size;
                    }
                }
                else if (element == QStringLiteral("getlastmodified"))
                {
                    current.modifiedTicks = fileTimeTicksFromHttpDate(reader.readElementText());
                }
            }
        }
        else if (token == QXmlStreamReader::EndElement && inResponse &&
                 reader.name().toString() == QStringLiteral("response"))
        {
            inResponse = false;
            QString hrefPath = href;
            if (hrefPath.contains(QStringLiteral("://")))
            {
                const QUrl hrefUrl(hrefPath);
                if (!hrefUrl.path().isEmpty())
                {
                    hrefPath = hrefUrl.path();
                }
            }
            const QString decoded = QUrl::fromPercentEncoding(hrefPath.toUtf8());
            // Skip the self entry (the listed collection itself).
            if (normalizedPath(decoded, false) == normalizedPath(path, false))
            {
                continue;
            }
            QString trimmed = decoded;
            while (trimmed.size() > 1 && trimmed.endsWith(u'/'))
            {
                trimmed.chop(1);
            }
            const qsizetype slash = trimmed.lastIndexOf(u'/');
            QString leaf = slash >= 0 ? trimmed.mid(slash + 1) : trimmed;
            if (leaf.isEmpty())
            {
                leaf = displayName;
            }
            if (leaf.isEmpty())
            {
                continue;
            }
            current.name = leaf;
            current.attributes = current.isDirectory ? FILE_ATTRIBUTE_DIRECTORY : 0;
            entries.push_back(current);
        }
    }
    if (reader.hasError() && reader.error() != QXmlStreamReader::PrematureEndOfDocumentError)
    {
        return std::unexpected(QStringLiteral("WebDAV XML parse error for PROPFIND %1: %2")
                                   .arg(normalizedPath(path, true), reader.errorString()));
    }
    return entries;
}

std::expected<QByteArray, QString> WebDavProvider::readFile(const QString& path, std::uint64_t maxBytes)
{
    // maxBytes == 0 means unlimited, but the total read is hard-capped at
    // 512 MB and any body beyond the cap is an error. A positive maxBytes
    // at or below the cap simply truncates the result.
    std::optional<std::uint64_t> limit;
    bool overflowIsError = false;
    if (maxBytes == 0 || maxBytes > kMaxReadBytes)
    {
        limit = kMaxReadBytes;
        overflowIsError = true;
    }
    else
    {
        limit = maxBytes;
    }
    return performRequest(QStringLiteral("GET"), path, /*collection=*/false, {}, {}, limit, overflowIsError);
}

std::expected<void, QString> WebDavProvider::writeFile(const QString& path, const QByteArray& data)
{
    const std::expected<QByteArray, QString> result = performRequest(
        QStringLiteral("PUT"), path, /*collection=*/false, data,
        {QStringLiteral("Content-Type: application/octet-stream"),
         QStringLiteral("Content-Length: %1").arg(data.size())});
    if (!result)
    {
        return std::unexpected(result.error());
    }
    return std::expected<void, QString>{};
}

std::expected<void, QString> WebDavProvider::makeDirectory(const QString& path)
{
    const std::expected<QByteArray, QString> result =
        performRequest(QStringLiteral("MKCOL"), path, /*collection=*/true, {}, {});
    if (!result)
    {
        return std::unexpected(result.error());
    }
    return std::expected<void, QString>{};
}

std::expected<void, QString> WebDavProvider::removePath(const QString& path, bool recursive)
{
    const QStringList headers =
        recursive ? QStringList{QStringLiteral("Depth: infinity")} : QStringList{};
    const std::expected<QByteArray, QString> result =
        performRequest(QStringLiteral("DELETE"), path, /*collection=*/true, {}, headers);
    if (!result)
    {
        return std::unexpected(result.error());
    }
    return std::expected<void, QString>{};
}

std::expected<void, QString> WebDavProvider::renamePath(const QString& from, const QString& to)
{
    const std::expected<QByteArray, QString> result =
        performRequest(QStringLiteral("MOVE"), from, /*collection=*/false, {},
                       {QStringLiteral("Destination: ") + absoluteUrl(to, false)});
    if (!result)
    {
        return std::unexpected(result.error());
    }
    return std::expected<void, QString>{};
}

std::unique_ptr<VfsProvider> createWebDavProvider(const QUrl& authorityUrl, const VfsCredentials& credentials)
{
    return std::make_unique<WebDavProvider>(authorityUrl, credentials);
}

} // namespace fc::win
