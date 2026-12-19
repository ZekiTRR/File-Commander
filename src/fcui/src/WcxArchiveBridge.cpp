#include "fcui/WcxArchiveBridge.h"

#include "fpfs/ArchiveProvider.h"
#include "fpfs/PackerPluginBridge.h"

#include "fccore/CancelToken.h"
#include "fccore/Settings.h"

#include "fcwin/PluginSdk.h"
#include "fcwin/WcxHost.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QIODevice>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace fc {
namespace {

constexpr qsizetype wcxReadChunkSize = 64 * 1024;

// Converts one listed WCX entry to the fpfs entry shape: '/' separators, no
// leading or trailing '/'. Unsafe components ("..") are left for
// normalizeArchivePath() in the WCX backend to reject with a warning.
ArchiveEntry toArchiveEntry(const fc::win::WcxEntry& source)
{
    ArchiveEntry entry;
    QString path = source.path;
    path.replace(u'\\', u'/');
    for (;;) {
        if (path.startsWith(QStringLiteral("./"))) {
            path.remove(0, 2);
            continue;
        }
        if (path.startsWith(u'/')) {
            path.remove(0, 1);
            continue;
        }
        break;
    }
    entry.isDirectory = source.isDirectory || path.endsWith(u'/');
    while (path.endsWith(u'/')) {
        path.chop(1);
    }
    entry.path = std::move(path);
    entry.size = source.size;
    entry.modifiedTicks = source.modifiedTicks;
    entry.compressedSize = source.packedSize;
    entry.crc32 = source.crc;
    entry.isEncrypted = source.isEncrypted;
    entry.compressionMethod = QStringLiteral("wcx");
    return entry;
}

std::expected<std::vector<ArchiveEntry>, QString> listViaWcx(const QString& archivePath, const QString& password)
{
    fc::win::WcxPluginHost* host = fc::win::sharedPluginManager().wcxHostForFile(archivePath);
    if (host == nullptr) {
        return std::unexpected(QStringLiteral("No WCX plugin handles archive: %1").arg(archivePath));
    }
    std::expected<std::vector<fc::win::WcxEntry>, QString> listed = host->listArchive(archivePath, password);
    if (!listed) {
        return std::unexpected(listed.error());
    }
    std::vector<ArchiveEntry> entries;
    entries.reserve(listed->size());
    for (const fc::win::WcxEntry& source : *listed) {
        ArchiveEntry entry = toArchiveEntry(source);
        if (entry.path.isEmpty()) {
            continue;
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}

std::expected<void, QString> streamViaWcx(const QString& archivePath, const QString& innerPath,
                                          const QString& password, const ArchiveChunkCallback& sink,
                                          const CancelToken& cancel)
{
    if (!sink) {
        return std::unexpected(QStringLiteral("Chunk callback is required"));
    }
    if (cancel.isCancelled()) {
        return std::unexpected(QStringLiteral("Reading cancelled"));
    }
    fc::win::WcxPluginHost* host = fc::win::sharedPluginManager().wcxHostForFile(archivePath);
    if (host == nullptr) {
        return std::unexpected(QStringLiteral("No WCX plugin handles archive: %1").arg(archivePath));
    }

    // WCX extracts to a destination file; stream it through an exe-local
    // temporary directory (portable policy: the system temp dir is never
    // used). QTemporaryDir only creates the directory path, so no handle is
    // held open when the plugin writes the file on Windows.
    const QString tempBase = QDir(Settings::dataDirectory()).filePath(QStringLiteral("temp"));
    if (!QDir().mkpath(tempBase)) {
        return std::unexpected(
            QStringLiteral("Cannot create temporary directory under the executable folder: %1").arg(tempBase));
    }
    QTemporaryDir tempDir(QDir(tempBase).filePath(QStringLiteral("fc-wcx-XXXXXX")));
    if (!tempDir.isValid()) {
        return std::unexpected(
            QStringLiteral("Cannot create temporary directory for WCX extraction: %1").arg(tempDir.errorString()));
    }
    const QString extractedPath = QDir(tempDir.path()).filePath(QStringLiteral("entry.bin"));

    std::expected<void, QString> extracted =
        host->extractFile(archivePath, innerPath, extractedPath, password, nullptr);
    if (!extracted) {
        return std::unexpected(extracted.error());
    }
    if (cancel.isCancelled()) {
        return std::unexpected(QStringLiteral("Reading cancelled"));
    }

    QFile file(extractedPath);
    if (!file.open(QIODevice::ReadOnly)) {
        return std::unexpected(
            QStringLiteral("Cannot open extracted WCX entry %1: %2").arg(innerPath, file.errorString()));
    }
    while (true) {
        if (cancel.isCancelled()) {
            return std::unexpected(QStringLiteral("Reading cancelled"));
        }
        const QByteArray chunk = file.read(wcxReadChunkSize);
        if (chunk.isEmpty()) {
            if (file.error() != QFileDevice::NoError) {
                return std::unexpected(
                    QStringLiteral("Cannot read extracted WCX entry %1: %2").arg(innerPath, file.errorString()));
            }
            break;
        }
        if (auto pushed = sink(chunk); !pushed) {
            return pushed;
        }
    }
    file.close();
    return {};
}

QString normalizedPluginPath(const QString& path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path.trimmed())).toLower();
}

// Extension tokens from a pluginst.inf defaultExtension/extension value
// (mirrors PluginSdk.cpp's private parser: comma/semicolon/space separated,
// optional leading '*'/'.' stripped, lowercased, deduplicated).
QStringList extensionTokens(const QString& raw)
{
    QStringList result;
    QString current;
    const auto flush = [&result, &current]() {
        QString token = current.trimmed();
        current.clear();
        while (token.startsWith(u'*') || token.startsWith(u'.'))
        {
            token.remove(0, 1);
        }
        token = token.toLower();
        if (!token.isEmpty() && token != QStringLiteral("*") && !result.contains(token))
        {
            result.append(token);
        }
    };
    for (const QChar ch : raw)
    {
        if (ch == u',' || ch == u';' || ch.isSpace())
        {
            flush();
        }
        else
        {
            current.append(ch);
        }
    }
    flush();
    return result;
}

QStringList wcxHostExtensions(const QString& dllPath)
{
    const std::expected<fc::win::PluginstInf, QString> manifest = fc::win::readPluginstInf(dllPath);
    if (!manifest)
    {
        return {};
    }
    return extensionTokens(manifest->defaultExtension);
}

fc::win::WcxPluginHost* findWcxHostByName(const QString& pluginName)
{
    const QString trimmed = pluginName.trimmed();
    if (trimmed.isEmpty())
    {
        return nullptr;
    }
    const QString wantedPath = normalizedPluginPath(trimmed);
    for (const std::unique_ptr<fc::win::WcxPluginHost>& hostPtr : fc::win::sharedPluginManager().wcxHosts())
    {
        fc::win::WcxPluginHost* host = hostPtr.get();
        if (host == nullptr || !host->isLoaded())
        {
            continue;
        }
        const QString dllPath = host->dllPath();
        if (normalizedPluginPath(dllPath) == wantedPath)
        {
            return host;
        }
        const QFileInfo info(dllPath);
        if (info.fileName().compare(trimmed, Qt::CaseInsensitive) == 0
            || info.completeBaseName().compare(trimmed, Qt::CaseInsensitive) == 0)
        {
            return host;
        }
        const QString description = fc::win::pluginDescription(dllPath).trimmed();
        if (!description.isEmpty() && description.compare(trimmed, Qt::CaseInsensitive) == 0)
        {
            return host;
        }
    }
    return nullptr;
}

bool hostHandlesArchivePath(fc::win::WcxPluginHost& host, const QString& archivePath)
{
    const QString fileName = QFileInfo(archivePath).fileName();
    if (!fileName.isEmpty())
    {
        for (const QString& extension : wcxHostExtensions(host.dllPath()))
        {
            if (!extension.isEmpty() && fileName.endsWith(QStringLiteral(".") + extension, Qt::CaseInsensitive))
            {
                return true;
            }
        }
    }
    if (QFileInfo::exists(archivePath) && host.hasCanYouHandle() && host.canHandleFile(archivePath))
    {
        return true;
    }
    return false;
}

fc::win::WcxPluginHost* findPackHost(const QString& archivePath, const QString& pluginName)
{
    const QString trimmed = pluginName.trimmed();
    if (!trimmed.isEmpty())
    {
        fc::win::WcxPluginHost* host = findWcxHostByName(trimmed);
        if (host != nullptr && host->canPackNew())
        {
            return host;
        }
        return nullptr;
    }
    // New archives do not exist yet, so pick by the plugin's manifest
    // extension (or CanYouHandle for an existing target), preferring the
    // first plugin in preference order that supports PK_CAPS_NEW.
    for (const std::unique_ptr<fc::win::WcxPluginHost>& hostPtr : fc::win::sharedPluginManager().wcxHosts())
    {
        fc::win::WcxPluginHost* host = hostPtr.get();
        if (host == nullptr || !host->isLoaded() || !host->canPackNew())
        {
            continue;
        }
        if (hostHandlesArchivePath(*host, archivePath))
        {
            return host;
        }
    }
    return nullptr;
}

fc::win::WcxPluginHost* findDeleteHost(const QString& archivePath)
{
    for (const std::unique_ptr<fc::win::WcxPluginHost>& hostPtr : fc::win::sharedPluginManager().wcxHosts())
    {
        fc::win::WcxPluginHost* host = hostPtr.get();
        if (host == nullptr || !host->isLoaded() || !host->canDelete())
        {
            continue;
        }
        if (hostHandlesArchivePath(*host, archivePath))
        {
            return host;
        }
    }
    return nullptr;
}

std::expected<void, QString> packViaWcx(const QString& packedFile, const QString& pluginName, const QString& subPath,
                                        const QString& srcPath, const QStringList& addList, int flags,
                                        const CancelToken& cancel)
{
    if (cancel.isCancelled())
    {
        return std::unexpected(QStringLiteral("Packing cancelled"));
    }
    fc::win::WcxPluginHost* host = findPackHost(packedFile, pluginName);
    if (host == nullptr)
    {
        if (!pluginName.trimmed().isEmpty())
        {
            return std::unexpected(
                QStringLiteral("WCX plugin '%1' is not available or does not support creating archives (PK_CAPS_NEW)")
                    .arg(pluginName));
        }
        return std::unexpected(
            QStringLiteral("No WCX plugin supporting archive creation (PK_CAPS_NEW) handles: %1").arg(packedFile));
    }
    std::function<bool()> isCancelled = [cancel]() { return cancel.isCancelled(); };
    return host->packFiles(packedFile, subPath, srcPath, addList, flags, isCancelled);
}

std::expected<void, QString> deleteViaWcx(const QString& packedFile, const QStringList& deleteList, int flags,
                                         const CancelToken& cancel)
{
    if (cancel.isCancelled())
    {
        return std::unexpected(QStringLiteral("Deleting entries cancelled"));
    }
    fc::win::WcxPluginHost* host = findDeleteHost(packedFile);
    if (host == nullptr)
    {
        return std::unexpected(
            QStringLiteral("No WCX plugin supporting entry deletion (PK_CAPS_DELETE) handles: %1").arg(packedFile));
    }
    std::function<bool()> isCancelled = [cancel]() { return cancel.isCancelled(); };
    return host->deleteFiles(packedFile, deleteList, flags, isCancelled);
}

PackerPluginHooks makeWcxHooks()
{
    PackerPluginHooks hooks;
    hooks.canHandle = [](const QString& archivePath) -> bool {
        try {
            return fc::win::sharedPluginManager().wcxHostForFile(archivePath) != nullptr;
        } catch (...) {
            return false;
        }
    };
    hooks.listEntries = [](const QString& archivePath,
                           const QString& password) -> std::expected<std::vector<ArchiveEntry>, QString> {
        try {
            return listViaWcx(archivePath, password);
        } catch (const std::exception& error) {
            return std::unexpected(QStringLiteral("WCX plugin failed to list %1: %2")
                                       .arg(archivePath, QString::fromUtf8(error.what())));
        } catch (...) {
            return std::unexpected(QStringLiteral("WCX plugin failed to list %1").arg(archivePath));
        }
    };
    hooks.streamEntry = [](const QString& archivePath, const QString& innerPath, const QString& password,
                           const ArchiveChunkCallback& sink,
                           const CancelToken& cancel) -> std::expected<void, QString> {
        try {
            return streamViaWcx(archivePath, innerPath, password, sink, cancel);
        } catch (const std::exception& error) {
            return std::unexpected(QStringLiteral("WCX plugin failed to read %1: %2")
                                       .arg(innerPath, QString::fromUtf8(error.what())));
        } catch (...) {
            return std::unexpected(QStringLiteral("WCX plugin failed to read %1").arg(innerPath));
        }
    };
    hooks.canPackNew = [](const QString& archivePath, const QString& pluginName) -> bool {
        try {
            return findPackHost(archivePath, pluginName) != nullptr;
        } catch (...) {
            return false;
        }
    };
    hooks.packFiles = [](const QString& packedFile, const QString& pluginName, const QString& subPath,
                         const QString& srcPath, const QStringList& addList, int flags,
                         const CancelToken& cancel) -> std::expected<void, QString> {
        try {
            return packViaWcx(packedFile, pluginName, subPath, srcPath, addList, flags, cancel);
        } catch (const std::exception& error) {
            return std::unexpected(QStringLiteral("WCX plugin failed to pack %1: %2")
                                       .arg(packedFile, QString::fromUtf8(error.what())));
        } catch (...) {
            return std::unexpected(QStringLiteral("WCX plugin failed to pack %1").arg(packedFile));
        }
    };
    hooks.canDelete = [](const QString& archivePath) -> bool {
        try {
            return findDeleteHost(archivePath) != nullptr;
        } catch (...) {
            return false;
        }
    };
    hooks.deleteFiles = [](const QString& packedFile, const QStringList& deleteList, int flags,
                           const CancelToken& cancel) -> std::expected<void, QString> {
        try {
            return deleteViaWcx(packedFile, deleteList, flags, cancel);
        } catch (const std::exception& error) {
            return std::unexpected(QStringLiteral("WCX plugin failed to delete entries from %1: %2")
                                       .arg(packedFile, QString::fromUtf8(error.what())));
        } catch (...) {
            return std::unexpected(QStringLiteral("WCX plugin failed to delete entries from %1").arg(packedFile));
        }
    };
    return hooks;
}

}  // namespace

void installWcxArchiveBridge()
{
    static std::once_flag installed;
    std::call_once(installed, [] { setPackerPluginHooks(makeWcxHooks()); });
}

}  // namespace fc
