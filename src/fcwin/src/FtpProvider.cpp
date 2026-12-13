#include "fcwin/FtpProvider.h"

#include <QByteArray>

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>
#include <wininet.h>

namespace fc::win {
namespace {

// --- Win32 error formatting (same pattern as DirectoryReader.cpp) ---

QString formatWinError(DWORD code)
{
    std::array<wchar_t, 512> buffer{};
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                        nullptr,
                                        code,
                                        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                        buffer.data(),
                                        static_cast<DWORD>(buffer.size()),
                                        nullptr);
    return length > 0
               ? QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(length)).trimmed()
               : QStringLiteral("Windows error %1").arg(code);
}

QString winErrorWithContext(const QString& context, DWORD code)
{
    const QString message = formatWinError(code);
    if (context.isEmpty())
    {
        return QStringLiteral("%1 (error %2)").arg(message).arg(code);
    }
    return QStringLiteral("%1: %2 (error %3)").arg(context, message).arg(code);
}

QString lastWinError(const QString& context)
{
    return winErrorWithContext(context, GetLastError());
}

// Text of the last FTP server response WinINet recorded (e.g. the "550 ..."
// behind a failed RETR/REST), empty when WinINet has none. Diagnostic only.
QString lastFtpServerResponse()
{
    DWORD errorNumber = 0;
    DWORD bufferLength = 0;
    if (InternetGetLastResponseInfoW(&errorNumber, nullptr, &bufferLength) == FALSE || bufferLength == 0 ||
        bufferLength > 64 * 1024)
    {
        return {};
    }
    std::vector<wchar_t> buffer(static_cast<std::size_t>(bufferLength) + 1, L'\0');
    DWORD size = static_cast<DWORD>(buffer.size());
    if (InternetGetLastResponseInfoW(&errorNumber, buffer.data(), &size) == FALSE)
    {
        return {};
    }
    return QString::fromWCharArray(buffer.data()).trimmed();
}

// RAII wrapper for a single HINTERNET handle (session, connect, find or
// open-file handle). Ownership is released explicitly for the write path,
// where a close failure must be reported instead of silently succeeding.
struct InternetHandleGuard
{
    explicit InternetHandleGuard(HINTERNET handleValue = nullptr) noexcept : handle(handleValue) {}
    ~InternetHandleGuard()
    {
        if (handle != nullptr)
        {
            InternetCloseHandle(handle);
        }
    }
    InternetHandleGuard(const InternetHandleGuard&) = delete;
    InternetHandleGuard& operator=(const InternetHandleGuard&) = delete;
    InternetHandleGuard(InternetHandleGuard&&) = delete;
    InternetHandleGuard& operator=(InternetHandleGuard&&) = delete;

    [[nodiscard]] HINTERNET get() const noexcept { return handle; }
    [[nodiscard]] HINTERNET release() noexcept
    {
        HINTERNET released = handle;
        handle = nullptr;
        return released;
    }
    [[nodiscard]] explicit operator bool() const noexcept { return handle != nullptr; }

    HINTERNET handle = nullptr;
};

constexpr std::uint64_t defaultReadCap = 512ull * 1024 * 1024; // maxBytes == 0
constexpr std::uint64_t listingCap = 16ull * 1024 * 1024; // sanity bound for LIST output

// --- Path handling ------------------------------------------------------
// Provider paths are '/'-separated and relative ("", "/" = root). Server
// paths, in contrast, are anchored at the login directory captured right
// after connecting: anchoring (instead of passing bare relative paths)
// keeps every operation correct regardless of where an earlier
// FtpSetCurrentDirectoryW left the session's working directory.

QString normalizeProviderPath(const QString& path)
{
    QString normalized = path;
    normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (!normalized.isEmpty() && normalized.startsWith(u'/'))
    {
        normalized.remove(0, 1);
    }
    while (normalized.startsWith(QStringLiteral("./")))
    {
        normalized = normalized.mid(2);
    }
    while (!normalized.isEmpty() && normalized.endsWith(u'/'))
    {
        normalized.chop(1);
    }
    if (normalized == QStringLiteral("."))
    {
        return {};
    }
    return normalized;
}

QString joinProviderPath(const QString& normalizedParent, const QString& leaf)
{
    if (normalizedParent.isEmpty())
    {
        return leaf;
    }
    return normalizedParent + QLatin1Char('/') + leaf;
}

QString normalizeServerRoot(QString path)
{
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (path.contains(QStringLiteral("//")))
    {
        path.replace(QStringLiteral("//"), QStringLiteral("/"));
    }
    while (path.size() > 1 && path.endsWith(u'/'))
    {
        path.chop(1);
    }
    if (path.isEmpty() || path == QStringLiteral("."))
    {
        return QStringLiteral("/");
    }
    if (!path.startsWith(u'/'))
    {
        path.prepend(u'/');
    }
    return path;
}

QString joinServerPath(const QString& rootPath, const QString& normalizedPath)
{
    if (normalizedPath.isEmpty())
    {
        return rootPath.isEmpty() ? QStringLiteral("/") : rootPath;
    }
    if (rootPath.isEmpty() || rootPath == QStringLiteral("/"))
    {
        return QStringLiteral("/") + normalizedPath;
    }
    return rootPath + QLatin1Char('/') + normalizedPath;
}

QString ftpLoginDirectory(HINTERNET connectHandle)
{
    std::vector<wchar_t> buffer(1024);
    for (int attempt = 0; attempt < 4; ++attempt)
    {
        DWORD size = static_cast<DWORD>(buffer.size());
        if (FtpGetCurrentDirectoryW(connectHandle, buffer.data(), &size) != FALSE)
        {
            return normalizeServerRoot(QString::fromWCharArray(buffer.data()));
        }
        const DWORD error = GetLastError();
        if (error != ERROR_INSUFFICIENT_BUFFER || size == 0 || size > 65536)
        {
            break;
        }
        buffer.assign(static_cast<std::size_t>(size) + 1, L'\0');
    }
    // Fall back to the conventional virtual root; most FTP servers map "/"
    // to the login directory.
    return QStringLiteral("/");
}

// --- FILETIME helpers ---------------------------------------------------

std::int64_t fileTimeToTicks(const FILETIME& time) noexcept
{
    ULARGE_INTEGER value{};
    value.LowPart = time.dwLowDateTime;
    value.HighPart = time.dwHighDateTime;
    return static_cast<std::int64_t>(value.QuadPart);
}

std::int64_t ticksFromSystemTime(const SYSTEMTIME& time) noexcept
{
    FILETIME fileTime{};
    if (SystemTimeToFileTime(&time, &fileTime) == FALSE)
    {
        return 0;
    }
    return fileTimeToTicks(fileTime);
}

// LIST timestamps carry no time zone; the wall-clock fields are fed to
// SystemTimeToFileTime as-is (i.e. treated as UTC), which is an
// approximation bounded by the server's UTC offset.
std::int64_t ticksFromDateTime(int year, int month, int day, int hour, int minute, int second) noexcept
{
    if (year < 1601 || year > 30827 || month < 1 || month > 12 || day < 1 || day > 31 || hour < 0 ||
        hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59)
    {
        return 0;
    }
    SYSTEMTIME time{};
    time.wYear = static_cast<WORD>(year);
    time.wMonth = static_cast<WORD>(month);
    time.wDay = static_cast<WORD>(day);
    time.wHour = static_cast<WORD>(hour);
    time.wMinute = static_cast<WORD>(minute);
    time.wSecond = static_cast<WORD>(second);
    return ticksFromSystemTime(time);
}

int currentLocalYear()
{
    SYSTEMTIME now{};
    GetLocalTime(&now);
    return static_cast<int>(now.wYear);
}

bool parseIntToken(const QString& text, int& value)
{
    bool ok = false;
    const int parsed = text.toInt(&ok);
    if (!ok)
    {
        return false;
    }
    value = parsed;
    return true;
}

bool parseUnsignedToken(const QString& text, std::uint64_t& value)
{
    QString cleaned = text;
    cleaned.remove(u',');
    if (cleaned.isEmpty())
    {
        return false;
    }
    bool ok = false;
    const unsigned long long parsed = cleaned.toULongLong(&ok);
    if (!ok)
    {
        return false;
    }
    value = static_cast<std::uint64_t>(parsed);
    return true;
}

// --- Read a whole WinINet handle (file or LIST data connection) ---------

[[nodiscard]] std::expected<QByteArray, QString> readAllFromInternetHandle(HINTERNET handle,
                                                                           std::uint64_t maxBytes,
                                                                           const QString& context)
{
    QByteArray data;
    const std::uint64_t reserveBytes = std::min<std::uint64_t>(maxBytes, 1024ull * 1024);
    if (reserveBytes <= static_cast<std::uint64_t>(std::numeric_limits<qsizetype>::max()))
    {
        data.reserve(static_cast<qsizetype>(reserveBytes));
    }

    std::array<char, 64 * 1024> buffer{};
    for (;;)
    {
        DWORD readBytes = 0;
        if (InternetReadFile(handle, buffer.data(), static_cast<DWORD>(buffer.size()), &readBytes) == FALSE)
        {
            return std::unexpected(lastWinError(context));
        }
        if (readBytes == 0)
        {
            break;
        }
        if (static_cast<std::uint64_t>(data.size()) + readBytes > maxBytes)
        {
            return std::unexpected(
                QStringLiteral("%1 exceeds the maximum size of %2 bytes").arg(context).arg(maxBytes));
        }
        data.append(buffer.data(), static_cast<qsizetype>(readBytes));
    }
    return data;
}

// --- Entries from a WinINet find handle ---------------------------------
// Takes ownership of findHandle (closed on every path).

[[nodiscard]] std::expected<std::vector<VfsEntryInfo>, QString>
entriesFromFindHandle(HINTERNET findHandle, const WIN32_FIND_DATAW& first, const QString& context)
{
    const InternetHandleGuard guard(findHandle);
    std::vector<VfsEntryInfo> entries;

    WIN32_FIND_DATAW data = first;
    do
    {
        const QString name = QString::fromWCharArray(data.cFileName);
        if (name == QStringLiteral(".") || name == QStringLiteral(".."))
        {
            continue;
        }
        VfsEntryInfo entry;
        entry.name = name;
        entry.isDirectory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        entry.size =
            (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | static_cast<std::uint64_t>(data.nFileSizeLow);
        entry.modifiedTicks = fileTimeToTicks(data.ftLastWriteTime);
        entry.attributes = data.dwFileAttributes;
        entry.isLink = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        entry.kind = entry.isLink ? VfsEntryKind::SymbolicLink
                                  : (entry.isDirectory ? VfsEntryKind::Directory : VfsEntryKind::RegularFile);
        entries.push_back(std::move(entry));
    } while (InternetFindNextFileW(guard.get(), &data) != FALSE);

    const DWORD error = GetLastError();
    if (error != ERROR_NO_MORE_FILES)
    {
        return std::unexpected(winErrorWithContext(context, error));
    }
    return entries;
}

// --- Manual LIST parsing -------------------------------------------------
// Some servers cannot be listed through FtpFindFirstFileW at all, so
// the raw output of the LIST command is parsed here. Supported formats:
//   UNIX: "drwxr-xr-x 1 user group 123 Jan 1 2024 name with spaces"
//         (also without a group field, and device entries with a
//         "major, minor" pair instead of a size; symlink targets after
//         " -> " are stripped)
//   DOS:  "01-01-24 12:34PM <DIR> dir name" / "01-01-2024 01:34PM 123 f.txt"
//         (also YYYY-MM-DD dates and a separate AM/PM token; the name is
//         the remainder after the <DIR>/size field, so spaces survive)
// Times are server-local wall clock with no zone information (see
// ticksFromDateTime), and UNIX lines that carry a time instead of a year
// get the current year, minus one when that lands in the future.

struct ListingToken
{
    QString text;
    qsizetype start = 0;
    qsizetype end = 0; // one past the last character
};

std::vector<ListingToken> scanListingTokens(const QString& line, std::size_t maxTokens)
{
    std::vector<ListingToken> tokens;
    qsizetype index = 0;
    while (index < line.size() && tokens.size() < maxTokens)
    {
        while (index < line.size() && line[index].isSpace())
        {
            ++index;
        }
        if (index >= line.size())
        {
            break;
        }
        const qsizetype start = index;
        while (index < line.size() && !line[index].isSpace())
        {
            ++index;
        }
        tokens.push_back(ListingToken{line.mid(start, index - start), start, index});
    }
    return tokens;
}

// Everything after `position`, leading whitespace skipped and trailing
// whitespace (including a stray '\r') trimmed. Interior spacing of the
// name is preserved verbatim.
QString remainderAfter(const QString& line, qsizetype position)
{
    qsizetype begin = position;
    while (begin < line.size() && line[begin].isSpace())
    {
        ++begin;
    }
    qsizetype end = line.size();
    while (end > begin && line[end - 1].isSpace())
    {
        --end;
    }
    return line.mid(begin, end - begin);
}

int monthFromName(const QString& token)
{
    if (token.size() < 3)
    {
        return 0;
    }
    const QString prefix = token.left(3).toLower();
    static constexpr std::array<const char*, 12> names = {"jan", "feb", "mar", "apr", "may", "jun",
                                                          "jul", "aug", "sep", "oct", "nov", "dec"};
    for (std::size_t i = 0; i < names.size(); ++i)
    {
        if (prefix == QLatin1String(names[i]))
        {
            return static_cast<int>(i) + 1;
        }
    }
    return 0;
}

std::optional<VfsEntryInfo> parseUnixListingLine(const QString& line)
{
    const std::vector<ListingToken> tokens = scanListingTokens(line, 10);
    if (tokens.size() < 2)
    {
        return std::nullopt;
    }

    const QString& permissions = tokens[0].text;
    if (permissions.size() < 10)
    {
        return std::nullopt;
    }
    const QChar type = permissions.at(0);
    if (!QStringLiteral("dlbcps-").contains(type))
    {
        return std::nullopt;
    }
    if (!QStringLiteral("rwxXsStT-").contains(permissions.at(1)))
    {
        return std::nullopt;
    }
    std::uint64_t linkCount = 0;
    if (!parseUnsignedToken(tokens[1].text, linkCount))
    {
        return std::nullopt;
    }

    struct UnixLayout
    {
        qsizetype sizeIndex;
        qsizetype monthIndex;
        qsizetype dayIndex;
        qsizetype dateIndex; // year or time token
        bool deviceMajorMinor;
    };
    // Standard (with group), device entries ("8, 0" instead of a size),
    // and the no-group variant, in that order of preference.
    static constexpr UnixLayout layouts[] = {{4, 5, 6, 7, false}, {5, 6, 7, 8, true}, {3, 4, 5, 6, false}};

    for (const UnixLayout& layout : layouts)
    {
        if (static_cast<qsizetype>(tokens.size()) <= layout.dateIndex)
        {
            continue;
        }
        const int month = monthFromName(tokens[static_cast<std::size_t>(layout.monthIndex)].text);
        if (month == 0)
        {
            continue;
        }
        int day = 0;
        if (!parseIntToken(tokens[static_cast<std::size_t>(layout.dayIndex)].text, day) || day < 1 || day > 31)
        {
            continue;
        }

        std::uint64_t size = 0;
        if (layout.deviceMajorMinor)
        {
            std::uint64_t minor = 0;
            if (!tokens[4].text.endsWith(u',') ||
                !parseUnsignedToken(tokens[static_cast<std::size_t>(layout.sizeIndex)].text, minor))
            {
                continue;
            }
        }
        else
        {
            const QString& sizeText = tokens[static_cast<std::size_t>(layout.sizeIndex)].text;
            if (sizeText != QStringLiteral("-") && !parseUnsignedToken(sizeText, size))
            {
                continue;
            }
        }

        QString name = remainderAfter(line, tokens[static_cast<std::size_t>(layout.dateIndex)].end);
        if (name.isEmpty())
        {
            continue;
        }
        QString linkTarget;
        if (type == u'l')
        {
            // Symlink: "name -> target" -- keep only the link name in
            // `name` and report the target separately.
            const qsizetype arrow = name.indexOf(QStringLiteral(" -> "));
            if (arrow >= 0)
            {
                linkTarget = name.mid(arrow + 4).trimmed();
                name = name.left(arrow);
            }
        }

        const QString& yearOrTime = tokens[static_cast<std::size_t>(layout.dateIndex)].text;
        int hour = 0;
        int minute = 0;
        int second = 0;
        int year = 0;
        std::int64_t modifiedTicks = 0;
        if (yearOrTime.contains(u':'))
        {
            const QStringList timeParts = yearOrTime.split(u':');
            if (timeParts.size() < 2 || timeParts.size() > 3 ||
                !parseIntToken(timeParts[0], hour) || !parseIntToken(timeParts[1], minute) ||
                (timeParts.size() == 3 && !parseIntToken(timeParts[2], second)))
            {
                continue;
            }
            year = currentLocalYear();
            modifiedTicks = ticksFromDateTime(year, month, day, hour, minute, second);
            // Compare in the same (local wall-clock) frame ticksFromDateTime
            // produced: GetLocalTime fields fed through the same conversion,
            // not UTC - mixing frames misjudged "future" dates near New Year
            // and in large-offset time zones.
            SYSTEMTIME nowLocal{};
            GetLocalTime(&nowLocal);
            const std::int64_t nowTicks = ticksFromSystemTime(nowLocal);
            if (modifiedTicks > 0 && nowTicks > 0 && modifiedTicks > nowTicks)
            {
                // A "future" date with this year's number is really from
                // the previous year (the year field was omitted).
                modifiedTicks = ticksFromDateTime(year - 1, month, day, hour, minute, second);
            }
        }
        else
        {
            if (!parseIntToken(yearOrTime, year))
            {
                continue;
            }
            modifiedTicks = ticksFromDateTime(year, month, day, hour, minute, second);
        }

        VfsEntryInfo entry;
        entry.name = std::move(name);
        entry.isDirectory = type == u'd';
        entry.size = size;
        entry.modifiedTicks = modifiedTicks;
        entry.isLink = type == u'l';
        entry.linkTarget = linkTarget;
        if (entry.isDirectory)
        {
            entry.kind = VfsEntryKind::Directory;
            entry.attributes = FILE_ATTRIBUTE_DIRECTORY;
        }
        else if (type == u'l')
        {
            entry.kind = VfsEntryKind::SymbolicLink;
            entry.attributes = FILE_ATTRIBUTE_REPARSE_POINT;
        }
        else if (type == u'-')
        {
            entry.kind = VfsEntryKind::RegularFile;
            entry.attributes = FILE_ATTRIBUTE_ARCHIVE;
        }
        else
        {
            entry.kind = VfsEntryKind::Other;
            entry.attributes = FILE_ATTRIBUTE_ARCHIVE;
        }
        return entry;
    }
    return std::nullopt;
}

std::optional<VfsEntryInfo> parseDosListingLine(const QString& line)
{
    const std::vector<ListingToken> tokens = scanListingTokens(line, 5);
    if (tokens.size() < 3)
    {
        return std::nullopt;
    }

    // Date: MM-DD-YY, MM-DD-YYYY or YYYY-MM-DD ('/' separators tolerated).
    const QChar separator = tokens[0].text.contains(u'-') ? u'-' : u'/';
    const QStringList dateParts = tokens[0].text.split(separator);
    if (dateParts.size() != 3)
    {
        return std::nullopt;
    }
    int year = 0;
    int month = 0;
    int day = 0;
    if (dateParts[0].size() == 4)
    {
        if (!parseIntToken(dateParts[0], year) || !parseIntToken(dateParts[1], month) ||
            !parseIntToken(dateParts[2], day))
        {
            return std::nullopt;
        }
    }
    else
    {
        int shortYear = 0;
        if (!parseIntToken(dateParts[0], month) || !parseIntToken(dateParts[1], day) ||
            !parseIntToken(dateParts[2], shortYear))
        {
            return std::nullopt;
        }
        if (dateParts[2].size() == 4)
        {
            year = shortYear;
        }
        else if (dateParts[2].size() <= 2)
        {
            // DOS pivot: 00-79 -> 2000+, 80-99 -> 1900+.
            year = shortYear < 80 ? 2000 + shortYear : 1900 + shortYear;
        }
        else
        {
            return std::nullopt;
        }
    }

    // Time: HH:MM[:SS] with an optional AM/PM suffix, attached to the time
    // token ("12:34PM") or as the following token ("12:34 PM").
    int hour = 0;
    int minute = 0;
    int second = 0;
    bool hasAmPm = false;
    bool isPm = false;
    QString timeText = tokens[1].text;
    const QString upperTime = timeText.toUpper();
    if (upperTime.endsWith(QStringLiteral("AM")) || upperTime.endsWith(QStringLiteral("PM")))
    {
        hasAmPm = true;
        isPm = upperTime.endsWith(QStringLiteral("PM"));
        timeText = timeText.left(timeText.size() - 2);
    }
    const QStringList timeParts = timeText.split(u':');
    if (timeParts.size() < 2 || timeParts.size() > 3 || !parseIntToken(timeParts[0], hour) ||
        !parseIntToken(timeParts[1], minute) ||
        (timeParts.size() == 3 && !parseIntToken(timeParts[2], second)))
    {
        return std::nullopt;
    }

    std::size_t sizeIndex = 2;
    if (!hasAmPm && tokens.size() > 3)
    {
        const QString marker = tokens[2].text.toUpper();
        std::uint64_t sizeProbe = 0;
        const bool thirdIsSize = tokens[3].text.compare(QStringLiteral("<DIR>"), Qt::CaseInsensitive) == 0 ||
                                 parseUnsignedToken(tokens[3].text, sizeProbe);
        if ((marker == QStringLiteral("AM") || marker == QStringLiteral("PM")) && thirdIsSize)
        {
            hasAmPm = true;
            isPm = marker == QStringLiteral("PM");
            sizeIndex = 3;
        }
    }
    if (hasAmPm)
    {
        if (isPm && hour < 12)
        {
            hour += 12;
        }
        else if (!isPm && hour == 12)
        {
            hour = 0;
        }
    }
    if (sizeIndex >= tokens.size())
    {
        return std::nullopt;
    }

    QString name = remainderAfter(line, tokens[sizeIndex].end);
    if (name.isEmpty())
    {
        return std::nullopt;
    }

    VfsEntryInfo entry;
    entry.name = std::move(name);
    if (tokens[sizeIndex].text.compare(QStringLiteral("<DIR>"), Qt::CaseInsensitive) == 0)
    {
        entry.isDirectory = true;
        entry.size = 0;
        entry.kind = VfsEntryKind::Directory;
        entry.attributes = FILE_ATTRIBUTE_DIRECTORY;
    }
    else
    {
        std::uint64_t size = 0;
        if (!parseUnsignedToken(tokens[sizeIndex].text, size))
        {
            return std::nullopt;
        }
        entry.isDirectory = false;
        entry.size = size;
        entry.kind = VfsEntryKind::RegularFile;
        entry.attributes = FILE_ATTRIBUTE_ARCHIVE;
    }
    entry.modifiedTicks = ticksFromDateTime(year, month, day, hour, minute, second);
    return entry;
}

std::optional<VfsEntryInfo> parseListingLine(const QString& line)
{
    qsizetype first = 0;
    while (first < line.size() && line[first].isSpace())
    {
        ++first;
    }
    if (first >= line.size())
    {
        return std::nullopt;
    }
    // DOS lines start with a digit (the date); UNIX lines start with the
    // permission type character. Try the other format as a fallback.
    if (line[first].isDigit())
    {
        if (std::optional<VfsEntryInfo> entry = parseDosListingLine(line))
        {
            return entry;
        }
        return parseUnixListingLine(line);
    }
    if (std::optional<VfsEntryInfo> entry = parseUnixListingLine(line))
    {
        return entry;
    }
    return parseDosListingLine(line);
}

QString decodeListingText(const QByteArray& bytes)
{
    QString text = QString::fromUtf8(bytes);
    if (text.contains(QChar(0xFFFD)))
    {
        // Not valid UTF-8 (e.g. a legacy ANSI code page name): Latin-1
        // keeps every byte and at least preserves the ASCII structure.
        text = QString::fromLatin1(bytes);
    }
    return text;
}

[[nodiscard]] std::expected<std::vector<VfsEntryInfo>, QString> parseListingText(const QByteArray& bytes)
{
    const QString text = decodeListingText(bytes);
    std::vector<VfsEntryInfo> entries;
    std::size_t contentLines = 0;
    std::size_t parsedLines = 0;

    const QStringList lines = text.split(QLatin1Char('\n'));
    for (QString line : lines)
    {
        if (line.endsWith(u'\r'))
        {
            line.chop(1);
        }
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QStringLiteral("total ")))
        {
            continue; // blank lines and the UNIX "total N" header
        }
        ++contentLines;
        std::optional<VfsEntryInfo> entry = parseListingLine(line);
        if (!entry)
        {
            continue;
        }
        ++parsedLines;
        if (entry->name == QStringLiteral(".") || entry->name == QStringLiteral(".."))
        {
            continue;
        }
        entries.push_back(std::move(*entry));
    }

    if (contentLines > 0 && parsedLines == 0)
    {
        return std::unexpected(
            QStringLiteral("Could not parse FTP directory listing (unrecognised LIST format)"));
    }
    return entries;
}

QString displayPath(const QString& normalizedPath)
{
    return normalizedPath.isEmpty() ? QStringLiteral("/") : normalizedPath;
}

} // namespace

FtpProvider::FtpProvider(const QUrl& authorityUrl, const VfsCredentials& credentials)
{
    openConnection(authorityUrl, credentials);
}

FtpProvider::~FtpProvider()
{
    if (m_connect != nullptr)
    {
        InternetCloseHandle(static_cast<HINTERNET>(m_connect));
        m_connect = nullptr;
    }
    if (m_session != nullptr)
    {
        InternetCloseHandle(static_cast<HINTERNET>(m_session));
        m_session = nullptr;
    }
}

void FtpProvider::openConnection(const QUrl& authorityUrl, const VfsCredentials& credentials)
{
    m_host = authorityUrl.host();
    m_useTls = authorityUrl.scheme().compare(QStringLiteral("ftps"), Qt::CaseInsensitive) == 0;
    m_port = authorityUrl.port(m_useTls ? 990 : 21);
    if (m_port < 1 || m_port > 65535)
    {
        m_connectionError =
            QStringLiteral("Invalid FTP port in authority URL: %1").arg(authorityUrl.toString());
        return;
    }
    if (m_host.isEmpty())
    {
        m_connectionError =
            QStringLiteral("FTP authority URL has no host: %1").arg(authorityUrl.toString());
        return;
    }

    // Explicit credentials win; otherwise fall back to URL userinfo (QUrl
    // hands those back percent-decoded). Empty means anonymous on connect.
    m_username = !credentials.username.isEmpty() ? credentials.username : authorityUrl.userName();
    m_password = !credentials.password.isEmpty() ? credentials.password : authorityUrl.password();

    InternetHandleGuard sessionGuard(
        InternetOpenW(L"FileCommander", INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0));
    if (!sessionGuard)
    {
        m_connectionError = lastWinError(QStringLiteral("Opening FTP session"));
        return;
    }

    // Bound connect/send/receive so a stalled server cannot wedge a worker
    // thread forever. Connect timeout must be set before InternetConnect;
    // the values are applied again on the connect handle below.
    DWORD timeoutMs = 30000;
    for (const DWORD option : {INTERNET_OPTION_CONNECT_TIMEOUT, INTERNET_OPTION_SEND_TIMEOUT,
                               INTERNET_OPTION_RECEIVE_TIMEOUT})
    {
        InternetSetOptionW(sessionGuard.get(), option, &timeoutMs, sizeof(timeoutMs));
    }

    const std::wstring hostWide = m_host.toStdWString();
    const std::wstring userWide = m_username.toStdWString();
    const std::wstring passwordWide = m_password.toStdWString();
    // ftps:// negotiates TLS via INTERNET_FLAG_SECURE (no IGNORE_* security
    // flags anywhere: WinINet verifies the certificate by default, and a
    // bad certificate fails here with no plaintext fallback).
    const DWORD connectFlags = m_useTls ? INTERNET_FLAG_SECURE : 0;
    const HINTERNET connectHandle = InternetConnectW(sessionGuard.get(),
                                                     hostWide.c_str(),
                                                     static_cast<INTERNET_PORT>(m_port),
                                                     m_username.isEmpty() ? nullptr : userWide.c_str(),
                                                     m_password.isEmpty() ? nullptr : passwordWide.c_str(),
                                                     INTERNET_SERVICE_FTP,
                                                     connectFlags,
                                                     0);
    if (connectHandle == nullptr)
    {
        m_connectionError = lastWinError(
            QStringLiteral("Connecting to FTP server %1:%2").arg(m_host).arg(m_port));
        return; // sessionGuard closes the session on the way out
    }

    m_session = sessionGuard.release();
    m_connect = connectHandle;
    for (const DWORD option : {INTERNET_OPTION_CONNECT_TIMEOUT, INTERNET_OPTION_SEND_TIMEOUT,
                               INTERNET_OPTION_RECEIVE_TIMEOUT})
    {
        InternetSetOptionW(static_cast<HINTERNET>(m_connect), option, &timeoutMs, sizeof(timeoutMs));
    }
    m_rootPath = ftpLoginDirectory(static_cast<HINTERNET>(m_connect));
}

std::expected<void, QString> FtpProvider::ensureConnected() const
{
    if (m_connect != nullptr && m_session != nullptr)
    {
        return {};
    }
    return std::unexpected(m_connectionError.isEmpty() ? QStringLiteral("FTP provider is not connected")
                                                       : m_connectionError);
}

QString FtpProvider::serverPathFor(const QString& providerPath) const
{
    return joinServerPath(m_rootPath, normalizeProviderPath(providerPath));
}

std::expected<std::vector<VfsEntryInfo>, QString>
FtpProvider::listDirectory(const QString& path)
{
    if (const std::expected<void, QString> connected = ensureConnected(); !connected)
    {
        return std::unexpected(connected.error());
    }
    const HINTERNET connectHandle = static_cast<HINTERNET>(m_connect);

    const QString normalized = normalizeProviderPath(path);
    const QString context = QStringLiteral("Listing FTP directory '%1'").arg(displayPath(normalized));

    // Root ("" or "/") resolves to the captured login directory anchor;
    // the serverPathFor() result is absolute, so this does not depend on
    // the session's previous working directory.
    const std::wstring serverDirWide = serverPathFor(normalized).toStdWString();
    if (FtpSetCurrentDirectoryW(connectHandle, serverDirWide.c_str()) == FALSE)
    {
        return std::unexpected(lastWinError(context));
    }

    WIN32_FIND_DATAW findData{};
    const DWORD findFlags = m_useTls ? (INTERNET_FLAG_SECURE | INTERNET_FLAG_PASSIVE) : 0;
    HINTERNET rawFind = FtpFindFirstFileW(connectHandle, L"*", &findData, findFlags, 0);
    if (rawFind != nullptr)
    {
        return entriesFromFindHandle(rawFind, findData, context);
    }
    const DWORD findError = GetLastError();
    if (findError == ERROR_NO_MORE_FILES)
    {
        return std::vector<VfsEntryInfo>{}; // empty directory: success, not an error
    }
    const QString findErrorText = winErrorWithContext(context, findError);

    // Some servers cannot be listed through the find-first search at all;
    // fall back to parsing raw LIST output by hand before giving up.
    std::expected<std::vector<VfsEntryInfo>, QString> listed = listViaListCommand(normalized);
    if (listed)
    {
        return listed;
    }
    return std::unexpected(
        QStringLiteral("%1; LIST fallback failed: %2").arg(findErrorText, listed.error()));
}

std::expected<std::vector<VfsEntryInfo>, QString>
FtpProvider::listViaListCommand(const QString& normalizedPath) const
{
    const HINTERNET connectHandle = static_cast<HINTERNET>(m_connect);
    const HINTERNET sessionHandle = static_cast<HINTERNET>(m_session);
    const QString context = QStringLiteral("Listing FTP directory '%1'").arg(displayPath(normalizedPath));

    const QString serverDir = serverPathFor(normalizedPath);
    const std::wstring serverDirWide = serverDir.toStdWString();
    if (FtpSetCurrentDirectoryW(connectHandle, serverDirWide.c_str()) == FALSE)
    {
        return std::unexpected(lastWinError(context));
    }

    // Primary fallback: ask the server for a raw LIST of the (already
    // selected) current directory and parse it ourselves.
    HINTERNET rawData = nullptr;
    const BOOL commandOk =
        FtpCommandW(connectHandle, TRUE, FTP_TRANSFER_TYPE_ASCII, L"LIST", 0, &rawData);
    if (commandOk != FALSE && rawData != nullptr)
    {
        const InternetHandleGuard dataGuard(rawData);
        std::expected<QByteArray, QString> bytes = readAllFromInternetHandle(
            dataGuard.get(), listingCap, QStringLiteral("Reading FTP LIST output for '%1'")
                                            .arg(displayPath(normalizedPath)));
        if (!bytes)
        {
            return std::unexpected(bytes.error());
        }
        return parseListingText(*bytes);
    }
    const QString commandErrorText =
        commandOk != FALSE ? QStringLiteral("FtpCommand LIST returned no data handle")
                           : lastWinError(QStringLiteral("Sending FTP LIST for '%1'")
                                              .arg(displayPath(normalizedPath)));
    if (rawData != nullptr)
    {
        InternetCloseHandle(rawData);
    }

    // Secondary fallback: open the directory as an ftp:// URL (WinINet
    // performs the listing itself) and parse whatever comes back the
    // same way. Credentials ride along in the URL, percent-encoded by
    // QUrl; they are deliberately kept out of any error text below.
    QUrl listingUrl;
    listingUrl.setScheme(m_useTls ? QStringLiteral("ftps") : QStringLiteral("ftp"));
    listingUrl.setHost(m_host);
    listingUrl.setPort(m_port);
    if (!m_username.isEmpty())
    {
        listingUrl.setUserName(m_username);
        if (!m_password.isEmpty())
        {
            listingUrl.setPassword(m_password);
        }
    }
    listingUrl.setPath(serverDir);
    const std::wstring listingUrlWide = listingUrl.toString(QUrl::FullyEncoded).toStdWString();

    HINTERNET rawListing = InternetOpenUrlW(sessionHandle,
                                            listingUrlWide.c_str(),
                                            nullptr,
                                            0,
                                            INTERNET_FLAG_PASSIVE | INTERNET_FLAG_RELOAD |
                                                INTERNET_FLAG_NO_CACHE_WRITE |
                                                (m_useTls ? INTERNET_FLAG_SECURE : 0),
                                            0);
    if (rawListing == nullptr)
    {
        const QString displayUrl =
            QStringLiteral("ftp://%1:%2%3").arg(m_host).arg(m_port).arg(serverDir);
        return std::unexpected(QStringLiteral("%1; opening listing URL %2 failed: %3")
                                   .arg(commandErrorText,
                                        displayUrl,
                                        lastWinError(QStringLiteral("Opening FTP listing URL"))));
    }

    const InternetHandleGuard listingGuard(rawListing);
    std::expected<QByteArray, QString> bytes = readAllFromInternetHandle(
        listingGuard.get(), listingCap,
        QStringLiteral("Reading FTP listing URL for '%1'").arg(displayPath(normalizedPath)));
    if (!bytes)
    {
        return std::unexpected(bytes.error());
    }
    return parseListingText(*bytes);
}

std::expected<QByteArray, QString> FtpProvider::readFile(const QString& path, std::uint64_t maxBytes)
{
    if (const std::expected<void, QString> connected = ensureConnected(); !connected)
    {
        return std::unexpected(connected.error());
    }
    const QString normalized = normalizeProviderPath(path);
    if (normalized.isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot read the FTP provider root as a file"));
    }

    const std::wstring serverPathWide = serverPathFor(normalized).toStdWString();
    HINTERNET rawFile = FtpOpenFileW(static_cast<HINTERNET>(m_connect),
                                     serverPathWide.c_str(),
                                     GENERIC_READ,
                                     INTERNET_FLAG_PASSIVE | INTERNET_FLAG_RELOAD |
                                         (m_useTls ? INTERNET_FLAG_SECURE : 0),
                                     0);
    if (rawFile == nullptr)
    {
        return std::unexpected(
            lastWinError(QStringLiteral("Opening FTP file '%1' for reading").arg(normalized)));
    }

    const InternetHandleGuard fileGuard(rawFile);
    const std::uint64_t cap = maxBytes == 0 ? defaultReadCap : maxBytes;
    return readAllFromInternetHandle(fileGuard.get(), cap,
                                     QStringLiteral("Reading FTP file '%1'").arg(normalized));
}

std::expected<QByteArray, QString> FtpProvider::readRange(const QString& path, std::uint64_t offset,
                                                          std::uint64_t length)
{
    if (length == 0)
    {
        return QByteArray{};
    }
    if (const std::expected<void, QString> connected = ensureConnected(); !connected)
    {
        return std::unexpected(connected.error());
    }
    const QString normalized = normalizeProviderPath(path);
    if (normalized.isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot read the FTP provider root as a file"));
    }

    const HINTERNET connectHandle = static_cast<HINTERNET>(m_connect);
    if (offset > 0)
    {
        // FtpOpenFileW has no offset parameter: hand the restart point to
        // the server first. REST takes no data connection (hence
        // fExpectResponse == FALSE and no data handle), and the RETR that
        // FtpOpenFileW issues next on this same control session starts at
        // the restart point. A server without REST answers the command
        // itself with an error, which is reported as-is -- there is no
        // whole-file fallback that could return wrong bytes.
        const std::wstring restCommand =
            (QStringLiteral("REST ") + QString::number(offset)).toStdWString();
        if (FtpCommandW(connectHandle, FALSE, FTP_TRANSFER_TYPE_BINARY, restCommand.c_str(), 0, nullptr) == FALSE)
        {
            const DWORD error = GetLastError();
            const QString response = lastFtpServerResponse();
            return std::unexpected(
                QStringLiteral("FTP server does not support REST offset reads for '%1' at offset %2: %3%4")
                    .arg(normalized)
                    .arg(offset)
                    .arg(winErrorWithContext(QStringLiteral("Sending REST"), error),
                         response.isEmpty() ? QString{} : QStringLiteral("; server response: ") + response));
        }
    }

    const std::wstring serverPathWide = serverPathFor(normalized).toStdWString();
    HINTERNET rawFile = FtpOpenFileW(connectHandle,
                                     serverPathWide.c_str(),
                                     GENERIC_READ,
                                     INTERNET_FLAG_PASSIVE | INTERNET_FLAG_RELOAD |
                                         (m_useTls ? INTERNET_FLAG_SECURE : 0),
                                     0);
    if (rawFile == nullptr)
    {
        const DWORD error = GetLastError();
        const QString response = lastFtpServerResponse();
        return std::unexpected(
            QStringLiteral("Opening FTP file '%1' for ranged reading at offset %2 failed: %3%4")
                .arg(normalized)
                .arg(offset)
                .arg(winErrorWithContext(QStringLiteral("Opening FTP file"), error),
                     response.isEmpty() ? QString{} : QStringLiteral("; server response: ") + response));
    }

    const InternetHandleGuard fileGuard(rawFile);
    const QString context =
        QStringLiteral("Reading FTP range of '%1' at offset %2").arg(normalized).arg(offset);
    QByteArray data;
    const std::uint64_t reserveBytes = std::min<std::uint64_t>(length, 1024ull * 1024);
    data.reserve(static_cast<qsizetype>(reserveBytes));

    std::array<char, 64 * 1024> buffer{};
    while (static_cast<std::uint64_t>(data.size()) < length)
    {
        const std::uint64_t remaining = length - static_cast<std::uint64_t>(data.size());
        const DWORD toRead =
            static_cast<DWORD>(std::min<std::uint64_t>(remaining, static_cast<std::uint64_t>(buffer.size())));
        DWORD readBytes = 0;
        if (InternetReadFile(fileGuard.get(), buffer.data(), toRead, &readBytes) == FALSE)
        {
            return std::unexpected(lastWinError(context));
        }
        if (readBytes == 0)
        {
            break; // EOF: a short result is the contract, not an error
        }
        data.append(buffer.data(), static_cast<qsizetype>(readBytes));
    }
    return data;
}

std::expected<void, QString> FtpProvider::writeFile(const QString& path, const QByteArray& data)
{
    if (const std::expected<void, QString> connected = ensureConnected(); !connected)
    {
        return std::unexpected(connected.error());
    }
    const QString normalized = normalizeProviderPath(path);
    if (normalized.isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot write the FTP provider root as a file"));
    }
    // The parent directory must already exist (the caller ensures it); a
    // missing parent surfaces as the server's error from FtpOpenFileW.

    const std::wstring serverPathWide = serverPathFor(normalized).toStdWString();
    HINTERNET rawFile = FtpOpenFileW(static_cast<HINTERNET>(m_connect),
                                     serverPathWide.c_str(),
                                     GENERIC_WRITE,
                                     INTERNET_FLAG_PASSIVE | (m_useTls ? INTERNET_FLAG_SECURE : 0),
                                     0);
    if (rawFile == nullptr)
    {
        return std::unexpected(
            lastWinError(QStringLiteral("Opening FTP file '%1' for writing").arg(normalized)));
    }

    InternetHandleGuard fileGuard(rawFile);
    const QString writeContext = QStringLiteral("Writing FTP file '%1'").arg(normalized);
    qsizetype offset = 0;
    while (offset < data.size())
    {
        const qsizetype remaining = data.size() - offset;
        const qsizetype chunk = std::min<qsizetype>(remaining, 64 * 1024);
        DWORD written = 0;
        if (InternetWriteFile(fileGuard.get(),
                              data.constData() + offset,
                              static_cast<DWORD>(chunk),
                              &written) == FALSE)
        {
            return std::unexpected(lastWinError(writeContext));
        }
        if (written == 0)
        {
            return std::unexpected(
                QStringLiteral("%1 made no progress (0 bytes written)").arg(writeContext));
        }
        offset += static_cast<qsizetype>(written);
    }

    // Close explicitly so a flush/commit failure is reported, not hidden.
    const HINTERNET handleToClose = fileGuard.release();
    if (InternetCloseHandle(handleToClose) == FALSE)
    {
        return std::unexpected(
            lastWinError(QStringLiteral("Closing FTP file '%1' after writing").arg(normalized)));
    }
    return {};
}

std::expected<void, QString> FtpProvider::makeDirectory(const QString& path)
{
    if (const std::expected<void, QString> connected = ensureConnected(); !connected)
    {
        return std::unexpected(connected.error());
    }
    const QString normalized = normalizeProviderPath(path);
    if (normalized.isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot create the FTP provider root directory"));
    }

    const std::wstring serverPathWide = serverPathFor(normalized).toStdWString();
    if (FtpCreateDirectoryW(static_cast<HINTERNET>(m_connect), serverPathWide.c_str()) == FALSE)
    {
        return std::unexpected(
            lastWinError(QStringLiteral("Creating FTP directory '%1'").arg(normalized)));
    }
    return {};
}

std::expected<void, QString> FtpProvider::removePath(const QString& path, bool recursive)
{
    if (const std::expected<void, QString> connected = ensureConnected(); !connected)
    {
        return std::unexpected(connected.error());
    }
    const QString normalized = normalizeProviderPath(path);
    if (normalized.isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot remove the FTP provider root"));
    }
    const HINTERNET connectHandle = static_cast<HINTERNET>(m_connect);
    const std::wstring serverPathWide = serverPathFor(normalized).toStdWString();

    if (!recursive)
    {
        // WinINet has no "stat" for FTP (no FtpGetFileAttributes), so try
        // the file deletion first and the directory removal second; a
        // plain file fails the second, an empty directory the first.
        if (FtpDeleteFileW(connectHandle, serverPathWide.c_str()) != FALSE)
        {
            return {};
        }
        const QString deleteErrorText =
            lastWinError(QStringLiteral("Deleting FTP file '%1'").arg(normalized));
        if (FtpRemoveDirectoryW(connectHandle, serverPathWide.c_str()) != FALSE)
        {
            return {};
        }
        return std::unexpected(
            QStringLiteral("%1; removing it as a directory also failed: %2")
                .arg(deleteErrorText,
                     lastWinError(QStringLiteral("Removing FTP directory '%1'").arg(normalized))));
    }

    // Recursive: listing succeeds only for directories, which also covers
    // the file case (fall through to a plain deletion below).
    std::expected<std::vector<VfsEntryInfo>, QString> listing = listDirectory(normalized);
    if (!listing)
    {
        const QString listErrorText = listing.error();
        if (FtpDeleteFileW(connectHandle, serverPathWide.c_str()) != FALSE)
        {
            return {};
        }
        return std::unexpected(
            QStringLiteral("Removing FTP path '%1' recursively failed: could not list it as a "
                           "directory (%2); deleting it as a file also failed: %3")
                .arg(normalized,
                     listErrorText,
                     lastWinError(QStringLiteral("Deleting FTP file '%1'").arg(normalized))));
    }

    for (const VfsEntryInfo& entry : *listing)
    {
        const QString childPath = joinProviderPath(normalized, entry.name);
        // Never descend through a link: delete the link itself instead.
        const bool descend = entry.isDirectory &&
                             (entry.attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
        std::expected<void, QString> removed = removePath(childPath, descend);
        if (!removed)
        {
            return removed;
        }
    }

    if (FtpRemoveDirectoryW(connectHandle, serverPathWide.c_str()) == FALSE)
    {
        return std::unexpected(
            lastWinError(QStringLiteral("Removing FTP directory '%1'").arg(normalized)));
    }
    return {};
}

std::expected<void, QString> FtpProvider::renamePath(const QString& from, const QString& to)
{
    if (const std::expected<void, QString> connected = ensureConnected(); !connected)
    {
        return std::unexpected(connected.error());
    }
    const QString fromNormalized = normalizeProviderPath(from);
    const QString toNormalized = normalizeProviderPath(to);
    if (fromNormalized.isEmpty() || toNormalized.isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot rename the FTP provider root"));
    }

    const std::wstring fromWide = serverPathFor(fromNormalized).toStdWString();
    const std::wstring toWide = serverPathFor(toNormalized).toStdWString();
    if (FtpRenameFileW(static_cast<HINTERNET>(m_connect), fromWide.c_str(), toWide.c_str()) == FALSE)
    {
        return std::unexpected(lastWinError(
            QStringLiteral("Renaming FTP path '%1' to '%2'").arg(fromNormalized, toNormalized)));
    }
    return {};
}

std::unique_ptr<VfsProvider> createFtpProvider(const QUrl& authorityUrl, const VfsCredentials& credentials)
{
    // Never null (see the class comment): a failed connect is reported by
    // every operation through the stored connection error.
    return std::make_unique<FtpProvider>(authorityUrl, credentials);
}

} // namespace fc::win
