#include "fcwin/WfxVfsProvider.h"

#include "fccore/Settings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>
#include <QTemporaryDir>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <memory>
#include <utility>
#include <vector>

namespace fc::win {
namespace {

constexpr std::uint64_t defaultReadCap = 512ull * 1024ull * 1024ull; // 512 MiB when maxBytes == 0

// Provider path -> segments on '/' and '\\'. Empty and "." segments are
// dropped; ".." and NUL are rejected so a path cannot escape the plugin root.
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
        // Windows plugins may strip trailing dots/spaces, so ".. " could
        // become "..".
        QString comparable = current;
        while (!comparable.isEmpty() && (comparable.endsWith(u'.') || comparable.endsWith(u' ')))
        {
            comparable.chop(1);
        }
        if (comparable == QStringLiteral(".."))
        {
            error = QStringLiteral("wfx path must not contain '..'");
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
            return std::unexpected(QStringLiteral("wfx path contains a null character"));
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

QString remotePathOf(const QStringList& segments)
{
    return segments.join(u'/');
}

bool hostLoaded(const WfxPluginHost* host)
{
    return host != nullptr && host->isLoaded();
}

} // namespace

WfxVfsProvider::WfxVfsProvider(WfxPluginHost* host, VfsCredentials credentials)
    : m_host(host), m_credentials(std::move(credentials))
{
    if (m_host != nullptr)
    {
        m_host->setCredentials(m_credentials);
    }
}

std::expected<std::vector<VfsEntryInfo>, QString> WfxVfsProvider::listDirectory(const QString& path)
{
    if (!hostLoaded(m_host))
    {
        return std::unexpected(QStringLiteral("WFX plugin is not loaded"));
    }
    const auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }

    const std::expected<std::vector<WfxEntry>, QString> listed = m_host->listDirectory(remotePathOf(*segments));
    if (!listed)
    {
        return std::unexpected(listed.error());
    }

    std::vector<VfsEntryInfo> entries;
    entries.reserve(listed->size());
    for (const WfxEntry& source : *listed)
    {
        if (source.name.isEmpty() || source.name == QStringLiteral(".") || source.name == QStringLiteral(".."))
        {
            continue;
        }
        VfsEntryInfo entry;
        entry.name = source.name;
        entry.isDirectory = source.isDirectory;
        entry.size = source.isDirectory ? 0 : source.size;
        entry.modifiedTicks = source.modifiedTicks;
        entry.attributes = source.attributes;
        entry.isLink = source.isLink;
        if (source.isLink)
        {
            entry.kind = VfsEntryKind::SymbolicLink;
        }
        else if (source.isDirectory)
        {
            entry.kind = VfsEntryKind::Directory;
        }
        else
        {
            entry.kind = VfsEntryKind::RegularFile;
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}

std::expected<QByteArray, QString> WfxVfsProvider::readFile(const QString& path, std::uint64_t maxBytes)
{
    if (!hostLoaded(m_host))
    {
        return std::unexpected(QStringLiteral("WFX plugin is not loaded"));
    }
    const auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    if (segments->isEmpty())
    {
        return std::unexpected(QStringLiteral("WFX root is not a file: %1").arg(path));
    }

    const QString tempBase = QDir(Settings::dataDirectory()).filePath(QStringLiteral("temp"));
    if (!QDir().mkpath(tempBase))
    {
        return std::unexpected(
            QStringLiteral("Cannot create temporary directory under the executable folder: %1").arg(tempBase));
    }
    QTemporaryDir tempDir(QDir(tempBase).filePath(QStringLiteral("fc-wfx-XXXXXX")));
    if (!tempDir.isValid())
    {
        return std::unexpected(
            QStringLiteral("Cannot create temporary directory for WFX download: %1").arg(tempDir.errorString()));
    }
    const QString localPath = QDir(tempDir.path()).filePath(QStringLiteral("entry.bin"));

    const std::expected<void, QString> downloaded =
        m_host->getFile(remotePathOf(*segments), localPath, FS_COPYFLAGS_OVERWRITE);
    if (!downloaded)
    {
        return std::unexpected(downloaded.error());
    }

    const QFileInfo info(localPath);
    if (!info.exists())
    {
        return std::unexpected(QStringLiteral("WFX plugin did not download '%1'").arg(path));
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

std::expected<void, QString> WfxVfsProvider::writeFile(const QString& path, const QByteArray& data)
{
    if (!hostLoaded(m_host))
    {
        return std::unexpected(QStringLiteral("WFX plugin is not loaded"));
    }
    const auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    if (segments->isEmpty())
    {
        return std::unexpected(QStringLiteral("WFX root is not a file: %1").arg(path));
    }

    const QString tempBase = QDir(Settings::dataDirectory()).filePath(QStringLiteral("temp"));
    if (!QDir().mkpath(tempBase))
    {
        return std::unexpected(
            QStringLiteral("Cannot create temporary directory under the executable folder: %1").arg(tempBase));
    }
    QTemporaryDir tempDir(QDir(tempBase).filePath(QStringLiteral("fc-wfx-XXXXXX")));
    if (!tempDir.isValid())
    {
        return std::unexpected(
            QStringLiteral("Cannot create temporary directory for WFX upload: %1").arg(tempDir.errorString()));
    }
    const QString localPath = QDir(tempDir.path()).filePath(QStringLiteral("entry.bin"));

    QFile file(localPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return std::unexpected(QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(localPath), file.errorString()));
    }
    if (file.write(data) != data.size())
    {
        return std::unexpected(QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(localPath), file.errorString()));
    }
    file.close();

    const std::expected<void, QString> uploaded =
        m_host->putFile(localPath, remotePathOf(*segments), FS_COPYFLAGS_OVERWRITE);
    if (!uploaded)
    {
        return std::unexpected(uploaded.error());
    }
    return {};
}

std::expected<void, QString> WfxVfsProvider::makeDirectory(const QString& path)
{
    if (!hostLoaded(m_host))
    {
        return std::unexpected(QStringLiteral("WFX plugin is not loaded"));
    }
    const auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    if (segments->isEmpty())
    {
        return std::unexpected(QStringLiteral("Cannot create the WFX root directory"));
    }
    return m_host->makeDirectory(remotePathOf(*segments));
}

std::expected<void, QString> WfxVfsProvider::removePath(const QString& path, bool recursive)
{
    if (!hostLoaded(m_host))
    {
        return std::unexpected(QStringLiteral("WFX plugin is not loaded"));
    }
    const auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    if (segments->isEmpty())
    {
        return std::unexpected(QStringLiteral("Refusing to remove the WFX root"));
    }

    const QString remote = remotePathOf(*segments);
    const std::expected<std::vector<WfxEntry>, QString> listed = m_host->listDirectory(remote);
    if (listed)
    {
        if (!recursive)
        {
            if (!listed->empty())
            {
                return std::unexpected(QStringLiteral("Cannot remove non-empty WFX directory: %1").arg(remote));
            }
            return m_host->removeDirectory(remote);
        }
        for (const WfxEntry& child : *listed)
        {
            if (child.name.isEmpty() || child.name == QStringLiteral(".") || child.name == QStringLiteral(".."))
            {
                continue;
            }
            const std::expected<void, QString> removed = removePath(remote + u'/' + child.name, true);
            if (!removed)
            {
                return removed;
            }
        }
        return m_host->removeDirectory(remote);
    }

    // Listing failed: treat the path as a file; fall back to removeDirectory
    // for empty/unknown directories or plugins without FsDeleteFile.
    const std::expected<void, QString> deleted = m_host->deleteFile(remote);
    if (deleted)
    {
        return {};
    }
    return m_host->removeDirectory(remote);
}

std::expected<void, QString> WfxVfsProvider::renamePath(const QString& from, const QString& to)
{
    if (!hostLoaded(m_host))
    {
        return std::unexpected(QStringLiteral("WFX plugin is not loaded"));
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
        return std::unexpected(QStringLiteral("Cannot rename the WFX root"));
    }

    const QString fromRemote = remotePathOf(*fromSegments);
    const QString toRemote = remotePathOf(*toSegments);
    if (fromRemote.compare(toRemote, Qt::CaseInsensitive) == 0)
    {
        return {}; // renaming a path onto itself changes nothing
    }
    return m_host->rename(fromRemote, toRemote, true, true);
}

bool WfxVfsProvider::execute(const QString& path, const QString& verb, void* mainWindowHwnd, QString* error)
{
    if (error != nullptr)
    {
        error->clear();
    }
    if (!hostLoaded(m_host))
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("WFX plugin is not loaded");
        }
        return false;
    }
    const auto segments = normalizedSegments(path);
    if (!segments)
    {
        if (error != nullptr)
        {
            *error = segments.error();
        }
        return false;
    }
    return m_host->executeFile(mainWindowHwnd, remotePathOf(*segments), verb, error);
}

std::unique_ptr<VfsProvider> createWfxVfsProvider(WfxPluginHost* host, VfsCredentials credentials)
{
    return std::make_unique<WfxVfsProvider>(host, std::move(credentials));
}

} // namespace fc::win
