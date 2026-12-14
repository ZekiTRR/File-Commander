#include "fcwin/WslProvider.h"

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

namespace fc::win {
namespace {

constexpr std::uint64_t defaultReadCap = 512ull * 1024ull * 1024ull; // 512 MiB when maxBytes == 0
constexpr char16_t wslLocalhostRoot[] = u"\\\\wsl.localhost";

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

// Distribution token of a "wsl://<distro>" authority, taken verbatim up to
// the first separator (spaces are legal in distribution names).
QString distroFromAuthority(const QString& authority)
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
    return token.left(tokenEnd).trimmed();
}

bool isValidDistroName(const QString& name)
{
    if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral(".."))
    {
        return false;
    }
    for (const QChar ch : name)
    {
        if (ch == QChar('\0') || ch == u'/' || ch == u'\\' || ch == u':')
        {
            return false;
        }
    }
    return true;
}

// Provider path -> segments on '/' and '\\'. Empty and "." segments are
// dropped; ".." and NUL are rejected so a path cannot escape the bound
// distribution.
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
            error = QStringLiteral("wsl path must not contain '..'");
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
            return std::unexpected(QStringLiteral("wsl path contains a null character"));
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

struct ResolvedPath
{
    QString localPath;       // \\wsl.localhost\<distro>\<inner...>
    QString distro;          // distribution actually addressed ("" = UNC root listing)
    QStringList innerSegments; // path inside the distribution ("" = its root)
};

std::expected<ResolvedPath, QString> resolvePath(const QString& boundDistro, const QString& path)
{
    const auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }

    ResolvedPath resolved;
    QStringList inner;
    if (!boundDistro.isEmpty())
    {
        resolved.distro = boundDistro;
        inner = *segments;
    }
    else if (!segments->isEmpty())
    {
        resolved.distro = segments->first();
        inner = segments->mid(1);
    }
    if (!resolved.distro.isEmpty() && !isValidDistroName(resolved.distro))
    {
        return std::unexpected(QStringLiteral("Invalid WSL distribution name: %1").arg(resolved.distro));
    }

    resolved.innerSegments = inner;
    resolved.localPath = QString::fromUtf16(reinterpret_cast<const char16_t*>(wslLocalhostRoot),
                                            static_cast<qsizetype>(sizeof(wslLocalhostRoot) / sizeof(char16_t) - 1));
    if (!resolved.distro.isEmpty())
    {
        resolved.localPath += QLatin1Char('\\') + resolved.distro;
    }
    for (const QString& segment : inner)
    {
        resolved.localPath += QLatin1Char('\\') + segment;
    }
    return resolved;
}

std::expected<QByteArray, QString> readLocalFile(const QString& localPath, const QString& providerPath,
                                                 std::uint64_t maxBytes)
{
    const QFileInfo info(localPath);
    if (!info.exists())
    {
        return std::unexpected(QStringLiteral("File not found: %1").arg(providerPath));
    }
    if (info.isDir())
    {
        return std::unexpected(QStringLiteral("%1 is a directory").arg(providerPath));
    }
    const std::uint64_t cap = maxBytes == 0 ? defaultReadCap : maxBytes;
    if (static_cast<std::uint64_t>(info.size()) > cap)
    {
        return std::unexpected(QStringLiteral("File '%1' exceeds the %2 byte read limit").arg(providerPath).arg(cap));
    }

    QFile file(localPath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return std::unexpected(QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(localPath), file.errorString()));
    }
    QByteArray data = file.readAll();
    if (static_cast<std::uint64_t>(data.size()) > cap)
    {
        return std::unexpected(QStringLiteral("File '%1' exceeds the %2 byte read limit").arg(providerPath).arg(cap));
    }
    return data;
}

std::expected<QByteArray, QString> readLocalRange(const QString& localPath, const QString& providerPath,
                                                  std::uint64_t offset, std::uint64_t length)
{
    const QFileInfo info(localPath);
    if (!info.exists())
    {
        return std::unexpected(QStringLiteral("File not found: %1").arg(providerPath));
    }
    if (info.isDir())
    {
        return std::unexpected(QStringLiteral("%1 is a directory").arg(providerPath));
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

} // namespace

WslProvider::WslProvider(const QString& authority)
    : m_distro(distroFromAuthority(authority))
{
}

std::expected<std::vector<VfsEntryInfo>, QString> WslProvider::listDirectory(const QString& path)
{
    const auto resolved = resolvePath(m_distro, path);
    if (!resolved)
    {
        return std::unexpected(resolved.error());
    }

    const auto snapshot = readDirectory(resolved->localPath);
    if (!snapshot)
    {
        return std::unexpected(winError(static_cast<DWORD>(snapshot.error().code), resolved->localPath));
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
            entry.isDirectory = QFileInfo(resolved->localPath + QLatin1Char('\\') + entry.name).isDir();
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

std::expected<QByteArray, QString> WslProvider::readFile(const QString& path, std::uint64_t maxBytes)
{
    const auto resolved = resolvePath(m_distro, path);
    if (!resolved)
    {
        return std::unexpected(resolved.error());
    }
    if (resolved->innerSegments.isEmpty())
    {
        return std::unexpected(QStringLiteral("wsl root is not a file: %1").arg(path));
    }
    return readLocalFile(resolved->localPath, path, maxBytes);
}

std::expected<QByteArray, QString> WslProvider::readRange(const QString& path, std::uint64_t offset,
                                                          std::uint64_t length)
{
    if (length == 0)
    {
        return QByteArray{};
    }
    const auto resolved = resolvePath(m_distro, path);
    if (!resolved)
    {
        return std::unexpected(resolved.error());
    }
    if (resolved->innerSegments.isEmpty())
    {
        return std::unexpected(QStringLiteral("wsl root is not a file: %1").arg(path));
    }
    return readLocalRange(resolved->localPath, path, offset, length);
}

std::expected<void, QString> WslProvider::writeFile(const QString& path, const QByteArray& data)
{
    const auto resolved = resolvePath(m_distro, path);
    if (!resolved)
    {
        return std::unexpected(resolved.error());
    }
    if (resolved->innerSegments.isEmpty())
    {
        return std::unexpected(QStringLiteral("wsl root is not a file: %1").arg(path));
    }

    QFile file(resolved->localPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return std::unexpected(
            QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(resolved->localPath), file.errorString()));
    }
    if (file.write(data) != data.size())
    {
        return std::unexpected(
            QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(resolved->localPath), file.errorString()));
    }
    return {};
}

std::expected<void, QString> WslProvider::makeDirectory(const QString& path)
{
    const auto resolved = resolvePath(m_distro, path);
    if (!resolved)
    {
        return std::unexpected(resolved.error());
    }
    if (resolved->innerSegments.isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot create the wsl root or a distribution root"));
    }
    if (!QDir().mkpath(resolved->localPath))
    {
        return std::unexpected(
            QStringLiteral("Cannot create directory: %1").arg(QDir::toNativeSeparators(resolved->localPath)));
    }
    return {};
}

std::expected<void, QString> WslProvider::removePath(const QString& path, bool recursive)
{
    const auto resolved = resolvePath(m_distro, path);
    if (!resolved)
    {
        return std::unexpected(resolved.error());
    }
    if (resolved->innerSegments.isEmpty())
    {
        return std::unexpected(resolved->distro.isEmpty()
                                   ? QStringLiteral("Refusing to remove the \\\\wsl.localhost root")
                                   : QStringLiteral("Refusing to remove a distribution root through the wsl provider: %1")
                                         .arg(path));
    }

    const QFileInfo info(resolved->localPath);
    bool removed = false;
    if (info.isDir() && !info.isSymLink())
    {
        removed = recursive ? QDir(resolved->localPath).removeRecursively() : QDir().rmdir(resolved->localPath);
    }
    else
    {
        removed = QFile::remove(resolved->localPath);
    }
    if (!removed)
    {
        return std::unexpected(
            QStringLiteral("Cannot delete: %1").arg(QDir::toNativeSeparators(resolved->localPath)));
    }
    return {};
}

std::expected<void, QString> WslProvider::renamePath(const QString& from, const QString& to)
{
    const auto resolvedFrom = resolvePath(m_distro, from);
    if (!resolvedFrom)
    {
        return std::unexpected(resolvedFrom.error());
    }
    const auto resolvedTo = resolvePath(m_distro, to);
    if (!resolvedTo)
    {
        return std::unexpected(resolvedTo.error());
    }
    if (resolvedFrom->innerSegments.isEmpty() || resolvedTo->innerSegments.isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot rename the wsl root or a distribution root"));
    }
    if (resolvedFrom->distro.compare(resolvedTo->distro, Qt::CaseInsensitive) != 0)
    {
        return std::unexpected(QStringLiteral("Renaming across WSL distributions is not supported: %1 -> %2")
                                   .arg(from, to));
    }
    if (resolvedFrom->innerSegments.join(QLatin1Char('\\'))
            .compare(resolvedTo->innerSegments.join(QLatin1Char('\\')), Qt::CaseInsensitive)
        == 0)
    {
        return {}; // renaming a path onto itself changes nothing
    }

    if (MoveFileW(reinterpret_cast<LPCWSTR>(resolvedFrom->localPath.utf16()),
                  reinterpret_cast<LPCWSTR>(resolvedTo->localPath.utf16()))
        == FALSE)
    {
        return std::unexpected(winError(GetLastError(), resolvedFrom->localPath));
    }
    return {};
}

std::unique_ptr<VfsProvider> createWslProvider(const QString& authority)
{
    return std::make_unique<WslProvider>(authority);
}

} // namespace fc::win
