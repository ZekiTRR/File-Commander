#include "fcwin/LibrariesProvider.h"

#include "fcwin/DirectoryReader.h"
#include "fccore/TimeUtils.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <wrl/client.h>

#include <windows.h>
#include <knownfolders.h>
#include <shlobj_core.h>
#include <shobjidl_core.h>

namespace fc::win {
namespace {

constexpr std::uint64_t defaultReadCap = 512ull * 1024ull * 1024ull; // 512 MiB when maxBytes == 0

// One COM apartment per thread, initialized on first use and torn down when
// the thread exits (same pattern as MtpProvider.cpp).
struct ComScope
{
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~ComScope()
    {
        if (SUCCEEDED(result))
        {
            CoUninitialize();
        }
    }
};

void ensureComInitialized()
{
    thread_local ComScope scope;
    (void)scope;
}

QString errorForHr(const QString& context, HRESULT hr)
{
    QString message;
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM
                                             | FORMAT_MESSAGE_IGNORE_INSERTS,
                                         nullptr,
                                         static_cast<DWORD>(hr),
                                         MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                         reinterpret_cast<LPWSTR>(&buffer),
                                         0,
                                         nullptr);
    if (length > 0 && buffer != nullptr)
    {
        message = QString::fromWCharArray(buffer, static_cast<qsizetype>(length)).trimmed();
    }
    if (buffer != nullptr)
    {
        LocalFree(buffer);
    }

    const QString hex = QStringLiteral("%1").arg(static_cast<quint32>(hr), 8, 16, QLatin1Char('0'));
    if (message.isEmpty())
    {
        return QStringLiteral("%1 failed (0x%2)").arg(context, hex);
    }
    return QStringLiteral("%1 failed (0x%2): %3").arg(context, hex, message);
}

struct CoTaskStringFree
{
    void operator()(LPWSTR value) const noexcept
    {
        if (value != nullptr)
        {
            CoTaskMemFree(value);
        }
    }
};

using ShellString = std::unique_ptr<wchar_t, CoTaskStringFree>;

// Library token of a "libraries://<name>" authority, taken verbatim up to
// the first separator (spaces are legal in library names).
QString libraryFromAuthority(const QString& authority)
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

QString stripLibraryExtension(QString name)
{
    const QString extension = QStringLiteral(".library-ms");
    if (name.endsWith(extension, Qt::CaseInsensitive))
    {
        name.chop(static_cast<qsizetype>(extension.size()));
    }
    return name;
}

// Provider path -> segments on '/' and '\\'. Empty and "." segments are
// dropped; ".." and NUL are rejected so a path cannot escape its library.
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
        if (current == QStringLiteral(".."))
        {
            error = QStringLiteral("libraries path must not contain '..'");
        }
        else if (current != QStringLiteral("."))
        {
            segments.append(current);
        }
        current.clear();
    };
    for (const QChar ch : path)
    {
        if (ch == QChar('\0'))
        {
            return std::unexpected(QStringLiteral("libraries path contains a null character"));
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

struct LibraryDef
{
    QString filePath;
    QString baseName;    // .library-ms file name without extension
    QString displayName; // shell display name (extension stripped), baseName when unavailable
    std::vector<QString> folders; // filesystem folders, in library order
    bool loaded = false;
};

LibraryDef loadLibraryDef(const QString& filePath)
{
    LibraryDef def;
    def.filePath = filePath;
    def.baseName = QFileInfo(filePath).completeBaseName();
    def.displayName = def.baseName;

    ensureComInitialized();
    Microsoft::WRL::ComPtr<IShellItem> item;
    const std::wstring widePath = filePath.toStdWString();
    HRESULT hr = SHCreateItemFromParsingName(widePath.c_str(), nullptr, IID_PPV_ARGS(&item));
    if (FAILED(hr))
    {
        return def;
    }
    {
        LPWSTR rawName = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &rawName)))
        {
            const ShellString name(rawName);
            const QString display = stripLibraryExtension(QString::fromWCharArray(name.get()).trimmed());
            if (!display.isEmpty())
            {
                def.displayName = display;
            }
        }
    }

    Microsoft::WRL::ComPtr<IShellLibrary> library;
    hr = SHLoadLibraryFromItem(item.Get(), STGM_READ, IID_PPV_ARGS(&library));
    if (FAILED(hr) || library == nullptr)
    {
        return def;
    }
    def.loaded = true;

    Microsoft::WRL::ComPtr<IShellItemArray> folderItems;
    hr = library->GetFolders(LFF_FORCEFILESYSTEM, IID_PPV_ARGS(&folderItems));
    if (FAILED(hr) || folderItems == nullptr)
    {
        return def; // loaded, but no enumerable filesystem folders
    }
    DWORD count = 0;
    if (FAILED(folderItems->GetCount(&count)))
    {
        return def;
    }
    for (DWORD i = 0; i < count; ++i)
    {
        Microsoft::WRL::ComPtr<IShellItem> folderItem;
        if (FAILED(folderItems->GetItemAt(i, folderItem.ReleaseAndGetAddressOf())) || folderItem == nullptr)
        {
            continue;
        }
        LPWSTR rawPath = nullptr;
        if (FAILED(folderItem->GetDisplayName(SIGDN_FILESYSPATH, &rawPath)))
        {
            continue; // virtual/non-filesystem folder: skipped by design
        }
        const ShellString folderPath(rawPath);
        const QString path = QString::fromWCharArray(folderPath.get()).trimmed();
        if (!path.isEmpty())
        {
            def.folders.push_back(path);
        }
    }
    return def;
}

std::expected<std::vector<LibraryDef>, QString> enumerateLibraryDefs()
{
    ensureComInitialized();
    PWSTR rawPath = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(FOLDERID_Libraries, 0, nullptr, &rawPath);
    if (FAILED(hr) || rawPath == nullptr)
    {
        return std::unexpected(errorForHr(QStringLiteral("Cannot locate the Libraries known folder"), hr));
    }
    const ShellString knownFolder(rawPath);
    const QString folderPath = QString::fromWCharArray(knownFolder.get());

    std::vector<LibraryDef> defs;
    const QFileInfoList files =
        QDir(folderPath).entryInfoList(QStringList{QStringLiteral("*.library-ms")}, QDir::Files, QDir::Name);
    defs.reserve(static_cast<std::size_t>(files.size()));
    for (const QFileInfo& file : files)
    {
        defs.push_back(loadLibraryDef(file.filePath()));
    }
    return defs;
}

// Filesystem folders of the named library, matched case-insensitively by
// display name or .library-ms base name (a trailing ".library-ms" on the
// requested name is tolerated).
std::expected<std::vector<QString>, QString> resolveLibraryFolders(const QString& requestedName)
{
    const auto defs = enumerateLibraryDefs();
    if (!defs)
    {
        return std::unexpected(defs.error());
    }
    const QString wanted = stripLibraryExtension(requestedName.trimmed());
    std::optional<QString> unloadedMatch;
    for (const LibraryDef& def : *defs)
    {
        const bool matches = def.displayName.compare(wanted, Qt::CaseInsensitive) == 0
                             || def.baseName.compare(wanted, Qt::CaseInsensitive) == 0;
        if (!matches)
        {
            continue;
        }
        if (!def.loaded)
        {
            unloadedMatch = def.filePath;
            continue;
        }
        if (def.folders.empty())
        {
            return std::unexpected(QStringLiteral("Library '%1' has no filesystem folders").arg(requestedName));
        }
        return def.folders;
    }
    if (unloadedMatch)
    {
        return std::unexpected(
            QStringLiteral("Cannot load library '%1' (%2)").arg(requestedName, QDir::toNativeSeparators(*unloadedMatch)));
    }
    return std::unexpected(QStringLiteral("Library not found: %1").arg(requestedName));
}

struct OperationTarget
{
    bool isLibraryList = false;
    QString libraryName;
    QStringList innerSegments;
};

std::expected<OperationTarget, QString> resolveTarget(const QString& boundLibrary, const QString& path)
{
    const auto segments = normalizedSegments(path);
    if (!segments)
    {
        return std::unexpected(segments.error());
    }
    OperationTarget target;
    if (!boundLibrary.isEmpty())
    {
        target.libraryName = boundLibrary;
        target.innerSegments = *segments;
    }
    else if (segments->isEmpty())
    {
        target.isLibraryList = true;
    }
    else
    {
        target.libraryName = segments->first();
        target.innerSegments = segments->mid(1);
    }
    return target;
}

QString candidateFor(const QString& folder, const QStringList& innerSegments)
{
    QString candidate = folder;
    for (const QString& segment : innerSegments)
    {
        candidate += QLatin1Char('\\') + segment;
    }
    return candidate;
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

QString readOnlyError(const QString& operation)
{
    return QStringLiteral("Libraries provider is read-only: %1 is not supported (copy files out of the library instead)")
        .arg(operation);
}

} // namespace

LibrariesProvider::LibrariesProvider(const QString& authority)
    : m_libraryName(libraryFromAuthority(authority))
{
}

std::expected<std::vector<VfsEntryInfo>, QString> LibrariesProvider::listDirectory(const QString& path)
{
    const auto target = resolveTarget(m_libraryName, path);
    if (!target)
    {
        return std::unexpected(target.error());
    }

    if (target->isLibraryList)
    {
        const auto defs = enumerateLibraryDefs();
        if (!defs)
        {
            return std::unexpected(defs.error());
        }
        std::vector<VfsEntryInfo> entries;
        for (const LibraryDef& def : *defs)
        {
            if (!def.loaded)
            {
                continue;
            }
            VfsEntryInfo entry;
            entry.name = def.displayName.isEmpty() ? def.baseName : def.displayName;
            entry.isDirectory = true;
            entry.size = 0;
            entry.modifiedTicks = dateTimeToFileTime(QFileInfo(def.filePath).lastModified());
            entry.attributes = FILE_ATTRIBUTE_DIRECTORY;
            entry.kind = VfsEntryKind::Directory;
            entries.push_back(std::move(entry));
        }
        return entries;
    }

    const auto folders = resolveLibraryFolders(target->libraryName);
    if (!folders)
    {
        return std::unexpected(folders.error());
    }

    std::vector<VfsEntryInfo> entries;
    QHash<QString, qsizetype> indexByLowerName;
    std::optional<QString> firstError;
    bool listedAnySource = false;
    bool sawFile = false;
    for (const QString& folder : *folders)
    {
        const QString candidate = candidateFor(folder, target->innerSegments);
        const QFileInfo info(candidate);
        if (!info.exists())
        {
            continue;
        }
        if (!info.isDir())
        {
            sawFile = true;
            continue;
        }
        const auto snapshot = readDirectory(candidate);
        if (!snapshot)
        {
            if (!firstError)
            {
                firstError = QStringLiteral("%1: %2")
                                 .arg(QDir::toNativeSeparators(candidate), snapshot.error().message);
            }
            continue;
        }
        listedAnySource = true;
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
                entry.isDirectory = QFileInfo(candidate + QLatin1Char('\\') + entry.name).isDir();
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
            // Union merge: the first library folder wins for a repeated
            // name. Two directories of the same name still merge at
            // deeper levels because every deeper listing resolves
            // against all folder locations again.
            const QString key = entry.name.toLower();
            if (!indexByLowerName.contains(key))
            {
                indexByLowerName.insert(key, static_cast<qsizetype>(entries.size()));
                entries.push_back(std::move(entry));
            }
        }
    }

    if (!listedAnySource)
    {
        if (sawFile)
        {
            return std::unexpected(QStringLiteral("%1 is a directory").arg(path));
        }
        if (firstError)
        {
            return std::unexpected(*firstError);
        }
        return std::unexpected(QStringLiteral("Library path not found: %1").arg(path));
    }
    return entries;
}

std::expected<QByteArray, QString> LibrariesProvider::readFile(const QString& path, std::uint64_t maxBytes)
{
    const auto target = resolveTarget(m_libraryName, path);
    if (!target)
    {
        return std::unexpected(target.error());
    }
    if (target->isLibraryList || target->innerSegments.isEmpty())
    {
        return std::unexpected(
            target->isLibraryList ? QStringLiteral("libraries root is not a file")
                                  : QStringLiteral("library root is not a file: %1").arg(path));
    }

    const auto folders = resolveLibraryFolders(target->libraryName);
    if (!folders)
    {
        return std::unexpected(folders.error());
    }
    bool sawDirectory = false;
    for (const QString& folder : *folders)
    {
        const QString candidate = candidateFor(folder, target->innerSegments);
        const QFileInfo info(candidate);
        if (!info.exists())
        {
            continue;
        }
        if (info.isDir())
        {
            sawDirectory = true;
            continue;
        }
        return readLocalFile(candidate, path, maxBytes);
    }
    if (sawDirectory)
    {
        return std::unexpected(QStringLiteral("%1 is a directory").arg(path));
    }
    return std::unexpected(QStringLiteral("Library path not found: %1").arg(path));
}

std::expected<QByteArray, QString> LibrariesProvider::readRange(const QString& path, std::uint64_t offset,
                                                                std::uint64_t length)
{
    if (length == 0)
    {
        return QByteArray{};
    }
    const auto target = resolveTarget(m_libraryName, path);
    if (!target)
    {
        return std::unexpected(target.error());
    }
    if (target->isLibraryList || target->innerSegments.isEmpty())
    {
        return std::unexpected(
            target->isLibraryList ? QStringLiteral("libraries root is not a file")
                                  : QStringLiteral("library root is not a file: %1").arg(path));
    }

    const auto folders = resolveLibraryFolders(target->libraryName);
    if (!folders)
    {
        return std::unexpected(folders.error());
    }
    bool sawDirectory = false;
    for (const QString& folder : *folders)
    {
        const QString candidate = candidateFor(folder, target->innerSegments);
        const QFileInfo info(candidate);
        if (!info.exists())
        {
            continue;
        }
        if (info.isDir())
        {
            sawDirectory = true;
            continue;
        }
        return readLocalRange(candidate, path, offset, length);
    }
    if (sawDirectory)
    {
        return std::unexpected(QStringLiteral("%1 is a directory").arg(path));
    }
    return std::unexpected(QStringLiteral("Library path not found: %1").arg(path));
}

std::expected<void, QString> LibrariesProvider::writeFile(const QString&, const QByteArray&)
{
    return std::unexpected(readOnlyError(QStringLiteral("writeFile")));
}

std::expected<void, QString> LibrariesProvider::makeDirectory(const QString&)
{
    return std::unexpected(readOnlyError(QStringLiteral("makeDirectory")));
}

std::expected<void, QString> LibrariesProvider::removePath(const QString&, bool)
{
    return std::unexpected(readOnlyError(QStringLiteral("removePath")));
}

std::expected<void, QString> LibrariesProvider::renamePath(const QString&, const QString&)
{
    return std::unexpected(readOnlyError(QStringLiteral("renamePath")));
}

std::unique_ptr<VfsProvider> createLibrariesProvider(const QString& authority)
{
    return std::make_unique<LibrariesProvider>(authority);
}

} // namespace fc::win
