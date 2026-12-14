#include "fcwin/SmbProvider.h"

#include "fcwin/DirectoryReader.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include <windows.h>
#include <lm.h>

namespace fc::win {
namespace {

constexpr std::uint64_t defaultReadCap = 512ull * 1024ull * 1024ull; // 512 MiB when maxBytes == 0

QString winError(DWORD code, const QString& path)
{
    std::array<wchar_t, 512> buffer{};
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                        nullptr,
                                        code,
                                        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                        buffer.data(),
                                        static_cast<DWORD>(buffer.size()),
                                        nullptr);
    QString message = length > 0
                          ? QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(length)).trimmed()
                          : QStringLiteral("Windows error %1").arg(code);
    return path.isEmpty() ? message : QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(path), message);
}

// Server token of an "smb://server..." authority: userinfo and ":port" are
// dropped (a UNC path carries neither), bracketed IPv6 literals keep their
// brackets and lose only a following ":port".
QString serverFromAuthority(const QString& authority)
{
    QString token = authority.trimmed();
    const qsizetype schemeEnd = token.indexOf(QStringLiteral("://"));
    if (schemeEnd >= 0)
    {
        token = token.mid(schemeEnd + 3);
    }
    while (!token.isEmpty() && (token.front() == u'/' || token.front() == u'\\'))
    {
        token.remove(0, 1);
    }
    qsizetype tokenEnd = token.size();
    for (qsizetype i = 0; i < token.size(); ++i)
    {
        if (token.at(i) == u'/' || token.at(i) == u'\\')
        {
            tokenEnd = i;
            break;
        }
    }
    token = token.left(tokenEnd).trimmed();
    const qsizetype at = token.lastIndexOf(u'@');
    if (at >= 0)
    {
        token = token.mid(at + 1);
    }
    if (token.startsWith(u'['))
    {
        const qsizetype bracketEnd = token.indexOf(u']');
        if (bracketEnd > 0)
        {
            return token.left(bracketEnd + 1);
        }
        return token;
    }
    const qsizetype colon = token.lastIndexOf(u':');
    if (colon > 0)
    {
        bool portIsNumeric = true;
        for (qsizetype i = colon + 1; i < token.size(); ++i)
        {
            if (!token.at(i).isDigit())
            {
                portIsNumeric = false;
                break;
            }
        }
        if (portIsNumeric && colon + 1 < token.size())
        {
            token.truncate(colon);
        }
    }
    return token;
}

// Provider path -> segments on '/' and '\\'. Empty and "." segments are
// dropped; ".." and NUL are rejected so a path cannot escape the server.
std::expected<QStringList, QString> normalizedSegments(const QString& path)
{
    QStringList segments;
    QString current;
    QString error;
    const auto flushSegment = [&]() {
        if (current.isEmpty() || !error.isEmpty())
        {
            current.clear();
            return;
        }
        // Win32 strips trailing dots/spaces, so ".. " would become "..".
        QString comparable = current;
        while (!comparable.isEmpty() && (comparable.endsWith(u'.') || comparable.endsWith(u' ')))
        {
            comparable.chop(1);
        }
        if (comparable == QStringLiteral(".."))
        {
            error = QStringLiteral("smb path must not contain '..'");
        }
        else if (comparable != QStringLiteral("."))
        {
            segments.append(current);
        }
        current.clear();
    };
    for (const QChar ch : path)
    {
        if (ch == QChar('\0'))
        {
            return std::unexpected(QStringLiteral("smb path contains a null character"));
        }
        if (ch == u'/' || ch == u'\\')
        {
            flushSegment();
            if (!error.isEmpty())
            {
                return std::unexpected(error);
            }
        }
        else
        {
            current += ch;
        }
    }
    flushSegment();
    if (!error.isEmpty())
    {
        return std::unexpected(error);
    }
    return segments;
}

} // namespace

SmbProvider::SmbProvider(const QString& authority)
    : m_server(serverFromAuthority(authority))
{
}

std::expected<std::vector<VfsEntryInfo>, QString> SmbProvider::listDirectory(const QString& path)
{
    if (m_server.isEmpty())
    {
        return std::unexpected(QStringLiteral("smb provider has no server (authority named none)"));
    }
    const auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }

    if (segments->isEmpty())
    {
        // Server root: enumerate the disk shares NetShareEnum reports.
        std::wstring serverName = (QStringLiteral("\\\\") + m_server).toStdWString(); // mutable: NetShareEnum wants LPWSTR
        std::vector<VfsEntryInfo> entries;
        LPBYTE buffer = nullptr;
        DWORD entriesRead = 0;
        DWORD totalEntries = 0;
        DWORD resumeHandle = 0;
        NET_API_STATUS status = ERROR_SUCCESS;
        do
        {
            status = NetShareEnum(serverName.data(),
                                  1,
                                  &buffer,
                                  MAX_PREFERRED_LENGTH,
                                  &entriesRead,
                                  &totalEntries,
                                  &resumeHandle);
            if (status == ERROR_SUCCESS || status == ERROR_MORE_DATA)
            {
                const auto* shares = reinterpret_cast<const SHARE_INFO_1*>(buffer);
                for (DWORD i = 0; i < entriesRead; ++i)
                {
                    if (shares[i].shi1_netname == nullptr)
                    {
                        continue;
                    }
                    if ((shares[i].shi1_type & STYPE_MASK) != STYPE_DISKTREE)
                    {
                        continue; // printer / IPC / device shares are not folders
                    }
                    VfsEntryInfo entry;
                    entry.name = QString::fromWCharArray(shares[i].shi1_netname);
                    entry.isDirectory = true;
                    entry.size = 0;
                    entry.modifiedTicks = 0;
                    entry.attributes = FILE_ATTRIBUTE_DIRECTORY;
                    entry.kind = VfsEntryKind::Directory;
                    entries.push_back(std::move(entry));
                }
            }
            if (buffer != nullptr)
            {
                NetApiBufferFree(buffer);
                buffer = nullptr;
            }
        } while (status == ERROR_MORE_DATA && resumeHandle != 0);

        if (status != ERROR_SUCCESS && status != ERROR_MORE_DATA)
        {
            return std::unexpected(
                QStringLiteral("Cannot enumerate shares on %1 (NetShareEnum error %2)").arg(m_server).arg(status));
        }
        return entries;
    }

    QString localPath = QStringLiteral("\\\\") + m_server;
    for (const QString& segment : *segments)
    {
        localPath += QLatin1Char('\\') + segment;
    }

    const auto snapshot = readDirectory(localPath);
    if (!snapshot)
    {
        return std::unexpected(winError(static_cast<DWORD>(snapshot.error().code), localPath));
    }

    std::vector<VfsEntryInfo> entries;
    entries.reserve((*snapshot)->size());
    for (const Entry& source : (*snapshot)->entries())
    {
        VfsEntryInfo entry;
        entry.name = (*snapshot)->name(source).toString();
        entry.size = source.size;
        entry.modifiedTicks = source.times.modified;
        entry.attributes = source.attributes;
        switch (source.kind)
        {
        case EntryKind::Directory:
            entry.isDirectory = true;
            entry.kind = VfsEntryKind::Directory;
            break;
        case EntryKind::Symlink:
            entry.isLink = true;
            entry.kind = VfsEntryKind::SymbolicLink;
            entry.isDirectory = QFileInfo(localPath + QLatin1Char('\\') + entry.name).isDir();
            break;
        case EntryKind::File:
            entry.kind = VfsEntryKind::RegularFile;
            break;
        case EntryKind::Other:
            entry.kind = VfsEntryKind::Other;
            break;
        }
        if (entry.kind == VfsEntryKind::Directory)
        {
            entry.size = 0;
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}

std::expected<QByteArray, QString> SmbProvider::readFile(const QString& path, std::uint64_t maxBytes)
{
    if (m_server.isEmpty())
    {
        return std::unexpected(QStringLiteral("smb provider has no server (authority named none)"));
    }
    const auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    if (segments->isEmpty())
    {
        return std::unexpected(QStringLiteral("smb server root is not a file: %1").arg(path));
    }

    QString localPath = QStringLiteral("\\\\") + m_server;
    for (const QString& segment : *segments)
    {
        localPath += QLatin1Char('\\') + segment;
    }

    const QFileInfo info(localPath);
    if (!info.exists())
    {
        return std::unexpected(QStringLiteral("File not found: %1").arg(path));
    }
    if (info.isDir())
    {
        return std::unexpected(QStringLiteral("%1 is a directory").arg(path));
    }
    const std::uint64_t cap = maxBytes == 0 ? defaultReadCap : maxBytes;
    if (static_cast<std::uint64_t>(info.size()) > cap)
    {
        return std::unexpected(QStringLiteral("File '%1' exceeds the %2 byte read limit").arg(path).arg(cap));
    }

    QFile file(localPath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return std::unexpected(QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(localPath), file.errorString()));
    }
    QByteArray data = file.readAll();
    if (static_cast<std::uint64_t>(data.size()) > cap)
    {
        return std::unexpected(QStringLiteral("File '%1' exceeds the %2 byte read limit").arg(path).arg(cap));
    }
    return data;
}

std::expected<QByteArray, QString> SmbProvider::readRange(const QString& path, std::uint64_t offset,
                                                          std::uint64_t length)
{
    if (length == 0)
    {
        return QByteArray{};
    }
    if (m_server.isEmpty())
    {
        return std::unexpected(QStringLiteral("smb provider has no server (authority named none)"));
    }
    const auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    if (segments->isEmpty())
    {
        return std::unexpected(QStringLiteral("smb server root is not a file: %1").arg(path));
    }

    QString localPath = QStringLiteral("\\\\") + m_server;
    for (const QString& segment : *segments)
    {
        localPath += QLatin1Char('\\') + segment;
    }
    const QFileInfo info(localPath);
    if (!info.exists())
    {
        return std::unexpected(QStringLiteral("File not found: %1").arg(path));
    }
    if (info.isDir())
    {
        return std::unexpected(QStringLiteral("%1 is a directory").arg(path));
    }

    QFile file(localPath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return std::unexpected(QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(localPath), file.errorString()));
    }
    const std::uint64_t fileSize = static_cast<std::uint64_t>(info.size());
    if (offset >= fileSize)
    {
        return QByteArray{};
    }
    if (!file.seek(static_cast<qint64>(offset)))
    {
        return std::unexpected(QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(localPath), file.errorString()));
    }
    const std::uint64_t wanted = std::min(length, fileSize - offset);
    QByteArray data;
    data.reserve(static_cast<qsizetype>(wanted));
    while (static_cast<std::uint64_t>(data.size()) < wanted)
    {
        const QByteArray chunk = file.read(static_cast<qsizetype>(wanted - static_cast<std::uint64_t>(data.size())));
        if (chunk.isEmpty())
        {
            break;
        }
        data.append(chunk);
    }
    return data;
}

std::expected<void, QString> SmbProvider::writeFile(const QString& path, const QByteArray& data)
{
    if (m_server.isEmpty())
    {
        return std::unexpected(QStringLiteral("smb provider has no server (authority named none)"));
    }
    const auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    if (segments->isEmpty())
    {
        return std::unexpected(QStringLiteral("smb server root is not a file: %1").arg(path));
    }

    QString localPath = QStringLiteral("\\\\") + m_server;
    for (const QString& segment : *segments)
    {
        localPath += QLatin1Char('\\') + segment;
    }

    QFile file(localPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return std::unexpected(QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(localPath), file.errorString()));
    }
    if (file.write(data) != data.size())
    {
        return std::unexpected(QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(localPath), file.errorString()));
    }
    return {};
}

std::expected<void, QString> SmbProvider::makeDirectory(const QString& path)
{
    if (m_server.isEmpty())
    {
        return std::unexpected(QStringLiteral("smb provider has no server (authority named none)"));
    }
    const auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    if (segments->isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot create the smb server root"));
    }

    QString localPath = QStringLiteral("\\\\") + m_server;
    for (const QString& segment : *segments)
    {
        localPath += QLatin1Char('\\') + segment;
    }

    if (!QDir().mkpath(localPath))
    {
        return std::unexpected(QStringLiteral("Cannot create directory: %1").arg(QDir::toNativeSeparators(localPath)));
    }
    return {};
}

std::expected<void, QString> SmbProvider::removePath(const QString& path, bool recursive)
{
    if (m_server.isEmpty())
    {
        return std::unexpected(QStringLiteral("smb provider has no server (authority named none)"));
    }
    const auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    if (segments->isEmpty())
    {
        return std::unexpected(QStringLiteral("Refusing to remove the smb server root"));
    }
    if (segments->size() == 1)
    {
        return std::unexpected(QStringLiteral("Refusing to remove a share root through the smb provider: %1").arg(path));
    }

    QString localPath = QStringLiteral("\\\\") + m_server;
    for (const QString& segment : *segments)
    {
        localPath += QLatin1Char('\\') + segment;
    }

    const QFileInfo info(localPath);
    bool removed = false;
    if (info.isDir() && !info.isSymLink())
    {
        removed = recursive ? QDir(localPath).removeRecursively() : QDir().rmdir(localPath);
    }
    else
    {
        removed = QFile::remove(localPath);
    }
    if (!removed)
    {
        return std::unexpected(QStringLiteral("Cannot delete: %1").arg(QDir::toNativeSeparators(localPath)));
    }
    return {};
}

std::expected<void, QString> SmbProvider::renamePath(const QString& from, const QString& to)
{
    if (m_server.isEmpty())
    {
        return std::unexpected(QStringLiteral("smb provider has no server (authority named none)"));
    }
    const auto fromSegments = normalizedSegments(from);
    if (!fromSegments)
    {
        return std::unexpected(fromSegments.error());
    }
    const auto toSegments = normalizedSegments(to);
    if (!toSegments)
    {
        return std::unexpected(toSegments.error());
    }
    if (fromSegments->isEmpty() || toSegments->isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot rename the smb server root"));
    }
    if (fromSegments->size() == 1 || toSegments->size() == 1)
    {
        return std::unexpected(QStringLiteral("Share roots cannot be renamed through the smb provider"));
    }
    if (fromSegments->join(QLatin1Char('\\')).compare(toSegments->join(QLatin1Char('\\')), Qt::CaseInsensitive) == 0)
    {
        return {}; // renaming a path onto itself changes nothing
    }

    QString fromLocal = QStringLiteral("\\\\") + m_server;
    for (const QString& segment : *fromSegments)
    {
        fromLocal += QLatin1Char('\\') + segment;
    }
    QString toLocal = QStringLiteral("\\\\") + m_server;
    for (const QString& segment : *toSegments)
    {
        toLocal += QLatin1Char('\\') + segment;
    }

    if (MoveFileW(reinterpret_cast<LPCWSTR>(fromLocal.utf16()), reinterpret_cast<LPCWSTR>(toLocal.utf16())) == FALSE)
    {
        return std::unexpected(winError(GetLastError(), fromLocal));
    }
    return {};
}

std::unique_ptr<VfsProvider> createSmbProvider(const QString& authority)
{
    return std::make_unique<SmbProvider>(authority);
}

} // namespace fc::win
