#include "fcwin/WebDavProvider.h"

#include <QDateTime>
#include <QTimeZone>
#include <QXmlStreamReader>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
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

// Basic credentials may ride over TLS or to a loopback host only; plain
// HTTP to a remote host has never protected them (see WebDavProvider.h).
bool isLocalHostName(const QString& host)
{
    const QString lowered = host.toLower();
    return lowered == QStringLiteral("localhost") || lowered == QStringLiteral("127.0.0.1") ||
           lowered == QStringLiteral("::1") || lowered == QStringLiteral("[::1]");
}

// Reads a response header as text; nullopt on absence or transport error.
std::optional<QString> queryHeaderText(HINTERNET request, DWORD infoLevel)
{
    std::vector<wchar_t> buffer(1024, L'\0');
    for (int attempt = 0; attempt < 4; ++attempt)
    {
        DWORD size = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
        if (WinHttpQueryHeaders(request, infoLevel, WINHTTP_HEADER_NAME_BY_INDEX, buffer.data(), &size,
                                WINHTTP_NO_HEADER_INDEX))
        {
            return QString::fromWCharArray(buffer.data());
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0 || size > 64 * 1024)
        {
            return std::nullopt;
        }
        buffer.assign(size / sizeof(wchar_t) + 1, L'\0');
    }
    return std::nullopt;
}

// Leading byte offset of a Content-Range header value
// ("bytes <first>-<last>/<total|*>"); false when it does not parse.
bool parseContentRangeStart(const QString& headerText, std::uint64_t& start)
{
    const QString trimmed = headerText.trimmed();
    const qsizetype space = trimmed.indexOf(u' ');
    if (space <= 0 || trimmed.left(space).compare(QStringLiteral("bytes"), Qt::CaseInsensitive) != 0)
    {
        return false;
    }
    const QString range = trimmed.mid(space + 1).trimmed();
    const qsizetype dash = range.indexOf(u'-');
    if (dash <= 0)
    {
        return false;
    }
    bool ok = false;
    start = range.left(dash).trimmed().toULongLong(&ok);
    return ok;
}

QString bracketedHost(const QString& host)
{
    if (host.contains(u':') && !host.startsWith(u'['))
    {
        return u'[' + host + u']'; // IPv6 literal
    }
    return host;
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
        // The Basic token is precomputed here but only sent by
        // performRequest over TLS or to localhost (see isLocalHostName).
        const QByteArray token = (credentials.username + u':' + credentials.password).toUtf8().toBase64();
        m_authorizationHeader = QStringLiteral("Authorization: Basic ") + QString::fromUtf8(token);
    }
    m_session = WinHttpOpen(L"FileCommander/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                            WINHTTP_NO_PROXY_BYPASS, 0);
    if (m_session == nullptr)
    {
        m_sessionError = GetLastError();
    }
    else
    {
        // Bounded resolve/connect/send/receive so a stalled server cannot
        // wedge a worker thread. Receive timeout applies per read, so
        // long downloads with steady progress are unaffected.
        WinHttpSetTimeouts(static_cast<HINTERNET>(m_session), 10000, 10000, 30000, 30000);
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
                                                                  bool overflowIsError,
                                                                  std::optional<std::uint64_t> rangeStart) const
{
    const QString plainPath = normalizedPath(path, collection);
    if (m_session == nullptr)
    {
        return std::unexpected(transportError(method, plainPath, m_sessionError));
    }

    // Redirects are followed manually for GET/PROPFIND only: WinHTTP's
    // automatic policy does not replay PROPFIND, and manual handling lets
    // us keep the Authorization header on the original origin while never
    // leaking it to a different host or an https->http downgrade.
    const bool manualRedirects =
        method == QStringLiteral("GET") || method == QStringLiteral("PROPFIND");
    constexpr int maxRedirects = 5;

    bool currentSecure = isSecureScheme(m_authorityUrl);
    QString currentHost = m_authorityUrl.host();
    int currentPort = m_authorityUrl.port(defaultPort(currentSecure));
    QString currentTarget = encodedPath(plainPath); // path plus optional "?query"

    const bool originSecure = currentSecure;
    const QString originHost = currentHost;
    const int originPort = currentPort;
    const auto sameOrigin = [&](bool secure, const QString& host, int port) {
        return secure == originSecure && host.compare(originHost, Qt::CaseInsensitive) == 0 && port == originPort;
    };
    const auto authAllowed = [&](bool secure, const QString& host, int port) {
        return sameOrigin(secure, host, port) && (secure || isLocalHostName(host));
    };

    // Ranged GET (readRange): bounded by maxResponseBytes when the caller
    // gave one, open-ended otherwise. Re-sent verbatim on every redirect hop.
    QString rangeHeader;
    if (rangeStart)
    {
        if (maxResponseBytes && *maxResponseBytes > 0)
        {
            const std::uint64_t lastByte = *rangeStart >
                                                   std::numeric_limits<std::uint64_t>::max() - *maxResponseBytes
                                               ? std::numeric_limits<std::uint64_t>::max()
                                               : *rangeStart + *maxResponseBytes - 1;
            rangeHeader = QStringLiteral("Range: bytes=%1-%2")
                              .arg(QString::number(*rangeStart), QString::number(lastByte));
        }
        else
        {
            rangeHeader = QStringLiteral("Range: bytes=%1-").arg(QString::number(*rangeStart));
        }
    }

    for (int hop = 0;; ++hop)
    {
        const std::wstring hostWide = currentHost.toStdWString();
        InternetHandle connect(WinHttpConnect(static_cast<HINTERNET>(m_session), hostWide.c_str(),
                                              static_cast<INTERNET_PORT>(currentPort), 0));
        if (connect == nullptr)
        {
            const DWORD code = GetLastError();
            return std::unexpected(transportError(method, plainPath, code));
        }

        const std::wstring methodWide = method.toStdWString();
        const std::wstring pathWide = currentTarget.toStdWString();
        InternetHandle request(WinHttpOpenRequest(connect.get(), methodWide.c_str(), pathWide.c_str(), nullptr,
                                                  WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                  currentSecure ? WINHTTP_FLAG_SECURE : 0));
        if (request == nullptr)
        {
            const DWORD code = GetLastError();
            return std::unexpected(transportError(method, plainPath, code));
        }

        if (manualRedirects)
        {
            // Fail closed: without the NEVER policy WinHTTP could follow a
            // GET redirect itself and replay our Authorization header to a
            // foreign origin before we ever saw the 3xx.
            DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
            if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)))
            {
                const DWORD code = GetLastError();
                return std::unexpected(transportError(method, plainPath, code));
            }
        }

        QStringList headers = extraHeaders;
        if (!rangeHeader.isEmpty())
        {
            headers.push_back(rangeHeader);
        }
        if (!m_authorizationHeader.isEmpty() && authAllowed(currentSecure, currentHost, currentPort))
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

        if (manualRedirects && (status == 301 || status == 307 || status == 308))
        {
            if (hop >= maxRedirects)
            {
                return std::unexpected(
                    QStringLiteral("WebDAV too many redirects for %1 %2").arg(method, plainPath));
            }
            const std::optional<QString> location =
                queryHeaderText(request.get(), WINHTTP_QUERY_LOCATION);
            if (!location || location->trimmed().isEmpty())
            {
                return std::unexpected(
                    QStringLiteral("WebDAV HTTP %1 without Location for %2 %3").arg(status).arg(method, plainPath));
            }
            const QString base = QStringLiteral("%1://%2%3%4")
                                     .arg(currentSecure ? QStringLiteral("https") : QStringLiteral("http"),
                                          bracketedHost(currentHost),
                                          currentPort != defaultPort(currentSecure)
                                              ? QStringLiteral(":%1").arg(currentPort)
                                              : QString{},
                                          currentTarget);
            const QUrl next = QUrl(base).resolved(QUrl(location->trimmed()));
            const QString nextScheme = next.scheme().toLower();
            if ((nextScheme != QStringLiteral("http") && nextScheme != QStringLiteral("https"))
                || next.host().isEmpty())
            {
                return std::unexpected(
                    QStringLiteral("WebDAV redirect to unsupported URL for %1 %2").arg(method, plainPath));
            }
            currentSecure = nextScheme == QStringLiteral("https");
            currentHost = next.host();
            currentPort = next.port(defaultPort(currentSecure));
            currentTarget = next.path(QUrl::FullyEncoded)
                + (next.query(QUrl::FullyEncoded).isEmpty()
                       ? QString{}
                       : u'?' + next.query(QUrl::FullyEncoded));
            continue; // re-issue method+body; auth re-evaluated per hop
        }

        // Ranged read: decide, from the final status, where the body starts.
        // 206 honours Range (validate its Content-Range start when sent);
        // 200 ignored it, so the requested offset is skipped streamingly
        // below instead of returning the file's leading bytes as the slice;
        // 416 is the customary "offset at/past EOF" answer and is an empty
        // success. Anything else is an error, never a guessed slice.
        std::uint64_t skipBytes = 0;
        if (rangeStart)
        {
            if (status == 416)
            {
                return QByteArray{};
            }
            if (status != 200 && status != 206)
            {
                return std::unexpected(
                    QStringLiteral("WebDAV HTTP %1 for %2 %3 (range request)").arg(status).arg(method, plainPath));
            }
            const std::optional<QString> contentRange =
                queryHeaderText(request.get(), WINHTTP_QUERY_CONTENT_RANGE);
            std::uint64_t contentRangeStart = 0;
            const bool hasContentRange = contentRange.has_value()
                                         && parseContentRangeStart(*contentRange, contentRangeStart);
            if (status == 206)
            {
                if (contentRange && (!hasContentRange || contentRangeStart != *rangeStart))
                {
                    return std::unexpected(QStringLiteral("WebDAV unexpected Content-Range '%1' for %2 %3")
                                               .arg(contentRange->trimmed(), method, plainPath));
                }
            }
            else // 200: the server ignored Range and sends the whole entity
            {
                if (contentRange && (!hasContentRange || contentRangeStart != 0))
                {
                    return std::unexpected(QStringLiteral("WebDAV unexpected Content-Range '%1' for %2 %3")
                                               .arg(contentRange->trimmed(), method, plainPath));
                }
                skipBytes = *rangeStart;
            }
        }

        if (status >= 300)
        {
            // Includes HTTP errors and any redirect not handled above
            // (302/303, or redirects on methods we do not replay).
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
            // Ranged read against a Range-ignoring server (HTTP 200): drop
            // the leading `skipBytes` of the body streamingly. Skipped
            // bytes never count towards maxResponseBytes, which bounds the
            // returned slice in range mode.
            DWORD appendOffset = 0;
            DWORD appendCount = available;
            if (skipBytes > 0)
            {
                const std::uint64_t skipped =
                    std::min<std::uint64_t>(skipBytes, static_cast<std::uint64_t>(available));
                skipBytes -= skipped;
                appendOffset += static_cast<DWORD>(skipped);
                appendCount -= static_cast<DWORD>(skipped);
                if (appendCount == 0)
                {
                    continue;
                }
            }
            if (maxResponseBytes.has_value() &&
                static_cast<std::uint64_t>(response.size()) + appendCount > *maxResponseBytes)
            {
                if (overflowIsError)
                {
                    return std::unexpected(QStringLiteral("WebDAV response for %1 %2 exceeds %3 bytes")
                                               .arg(method, plainPath, QString::number(*maxResponseBytes)));
                }
                const std::uint64_t room = *maxResponseBytes - static_cast<std::uint64_t>(response.size());
                response.append(buffer.data() + appendOffset,
                                static_cast<qsizetype>(std::min<std::uint64_t>(appendCount, room)));
                break;
            }
            response.append(buffer.data() + appendOffset, static_cast<qsizetype>(appendCount));
        }
        return response;
    }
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
            current.kind = current.isDirectory ? VfsEntryKind::Directory : VfsEntryKind::RegularFile;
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
    // Unified VfsProvider contract (see VfsProvider.h): maxBytes is a hard
    // cap and exceeding it is an error, never a silent truncation. With
    // maxBytes == 0 the provider's own 512 MiB cap applies instead.
    std::optional<std::uint64_t> limit;
    const bool overflowIsError = true;
    if (maxBytes == 0 || maxBytes > kMaxReadBytes)
    {
        limit = kMaxReadBytes;
    }
    else
    {
        limit = maxBytes;
    }
    return performRequest(QStringLiteral("GET"), path, /*collection=*/false, {}, {}, limit, overflowIsError);
}

std::expected<QByteArray, QString> WebDavProvider::readRange(const QString& path, std::uint64_t offset,
                                                             std::uint64_t length)
{
    if (length == 0)
    {
        return QByteArray{};
    }
    // One ranged GET: performRequest() adds the Range header on every hop
    // (auth rules unchanged), validates a 206 Content-Range, streams past
    // `offset` when a server answers 200 instead, maps 416 to EOF, and
    // truncates the returned slice at `length` without a whole-file cap.
    return performRequest(QStringLiteral("GET"), path, /*collection=*/false, {}, {}, length,
                          /*overflowIsError=*/false, offset);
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
