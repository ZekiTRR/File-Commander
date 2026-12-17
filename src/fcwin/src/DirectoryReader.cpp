#include "fcwin/DirectoryReader.h"

#include "fccore/PathUtils.h"

#include <QDebug>
#include <QFileInfo>
#include <QSet>

#include <array>
#include <memory>
#include <utility>
#include <vector>

#include <windows.h>

namespace fc::win {
namespace {

struct FindCloseDeleter
{
    void operator()(void* handle) const noexcept
    {
        FindClose(handle);
    }
};

using FindHandle = std::unique_ptr<void, FindCloseDeleter>;

EntryKind kindFromAttributes(DWORD attributes) noexcept
{
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
    {
        return EntryKind::Directory;
    }
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
    {
        return EntryKind::Symlink;
    }
    if ((attributes & FILE_ATTRIBUTE_DEVICE) != 0)
    {
        return EntryKind::Other;
    }
    return EntryKind::File;
}

std::int64_t fileTimeToTicks(const FILETIME& time) noexcept
{
    ULARGE_INTEGER value{};
    value.LowPart = time.dwLowDateTime;
    value.HighPart = time.dwHighDateTime;
    return static_cast<std::int64_t>(value.QuadPart);
}

WinError makeWinError(unsigned long code)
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
    return WinError{code, std::move(message)};
}

bool isDotEntry(const wchar_t* name) noexcept
{
    if (name[0] != L'.')
    {
        return false;
    }
    if (name[1] == L'\0')
    {
        return true;
    }
    return name[1] == L'.' && name[2] == L'\0';
}

// Identity key for cycle detection when reparse points are followed: the
// target directory's FILE_ID (volume serial + file index) obtained through
// a handle opened without FILE_FLAG_OPEN_REPARSE_POINT, so a junction and
// its target share one key. Falls back to the canonical path when no usable
// FILE_ID exists (some network filesystems report a zero index). Empty when
// neither is available; callers then simply cannot deduplicate that path.
QString directoryIdentity(const QString& path)
{
    const QString win32Path = toWin32Path(path);
    HANDLE raw = CreateFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16()),
                             0,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr,
                             OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS,
                             nullptr);
    if (raw != INVALID_HANDLE_VALUE)
    {
        BY_HANDLE_FILE_INFORMATION info{};
        const BOOL ok = GetFileInformationByHandle(raw, &info);
        CloseHandle(raw);
        if (ok != FALSE && (info.nFileIndexHigh != 0 || info.nFileIndexLow != 0))
        {
            return QStringLiteral("id:%1:%2:%3")
                .arg(info.dwVolumeSerialNumber)
                .arg(info.nFileIndexHigh)
                .arg(info.nFileIndexLow);
        }
    }
    const QString canonical = QFileInfo(path).canonicalFilePath();
    return canonical.isEmpty() ? QString{} : QStringLiteral("path:") + canonical.toLower();
}

} // namespace

std::uint64_t directoryChangeStamp(const QString& directory)
{
    if (directory.trimmed().isEmpty())
    {
        return 0;
    }
    const QString win32Path = toWin32Path(directory);
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (GetFileAttributesExW(reinterpret_cast<LPCWSTR>(win32Path.utf16()), GetFileExInfoStandard, &data) == FALSE
        || (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
    {
        return 0;
    }
    return static_cast<std::uint64_t>(fileTimeToTicks(data.ftLastWriteTime));
}

std::expected<DirectorySnapshotPtr, WinError> readDirectory(const QString& directory)
{
    return readDirectoryWithCancel(directory, CancelToken{});
}

std::expected<DirectorySnapshotPtr, WinError> readDirectoryWithCancel(const QString& directory,
                                                                       const CancelToken& cancel)
{
    const QString pattern = toWin32Path(joinPath(directory, QStringLiteral("*")));

    WIN32_FIND_DATAW data{};
    HANDLE raw = FindFirstFileExW(reinterpret_cast<LPCWSTR>(pattern.utf16()),
                                 FindExInfoBasic,
                                 &data,
                                 FindExSearchNameMatch,
                                 nullptr,
                                 FIND_FIRST_EX_LARGE_FETCH);
    if (raw == INVALID_HANDLE_VALUE)
    {
        return std::unexpected(makeWinError(GetLastError()));
    }
    const FindHandle handle(raw);

    std::vector<Entry> entries;
    std::vector<char16_t> names;
    // Rough initial reserve (typical folder); both vectors grow as needed.
    entries.reserve(256);
    names.reserve(256 * 16);

    std::size_t scanned = 0;
    do
    {
        // Check at most every 256 records: cheap enough not to slow the
        // enumeration down, responsive enough to abandon a huge listing.
        if ((scanned & 0xFFu) == 0 && cancel.isCancelled())
        {
            return std::unexpected(makeWinError(ERROR_REQUEST_ABORTED));
        }
        ++scanned;
        if (isDotEntry(data.cFileName))
        {
            continue;
        }

        const std::size_t length = wcsnlen(data.cFileName, MAX_PATH);
        Entry entry;
        entry.size = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
        entry.times.creation = fileTimeToTicks(data.ftCreationTime);
        entry.times.modified = fileTimeToTicks(data.ftLastWriteTime);
        entry.times.accessed = fileTimeToTicks(data.ftLastAccessTime);
        entry.attributes = data.dwFileAttributes;
        entry.nameOffset = static_cast<std::uint32_t>(names.size());
        entry.nameLength = static_cast<std::uint16_t>(length);
        entry.kind = kindFromAttributes(data.dwFileAttributes);

        for (std::size_t i = 0; i < length; ++i)
        {
            names.push_back(static_cast<char16_t>(data.cFileName[i]));
        }
        entries.push_back(entry);
    } while (FindNextFileW(handle.get(), &data) != FALSE);

    const DWORD lastError = GetLastError();
    if (lastError != ERROR_NO_MORE_FILES)
    {
        return std::unexpected(makeWinError(lastError));
    }

    return std::make_shared<const DirectorySnapshot>(std::move(entries), std::move(names));
}

std::expected<RecursiveReadResult, WinError> readDirectoryRecursiveDetailed(const QString& directory,
                                                                               const CancelToken& cancel,
                                                                               const RecursiveReadOptions& options)
{
    std::vector<Entry> entries;
    std::vector<char16_t> names;
    std::vector<std::pair<QString, QString>> pending; // (absolute path, relative prefix)
    pending.emplace_back(directory, QString{});

    // Cycle guard, only needed when reparse points are followed: a junction
    // back to an ancestor (or two junctions to one target) must not walk
    // the same directory twice. The explicitly requested root is always
    // read; its identity seeds the set.
    QSet<QString> visited;
    if (options.followReparsePoints)
    {
        const QString rootIdentity = directoryIdentity(directory);
        if (!rootIdentity.isEmpty())
        {
            visited.insert(rootIdentity);
        }
    }

    bool truncated = false;
    bool isRoot = true;
    while (!pending.empty() && !truncated)
    {
        if (cancel.isCancelled())
        {
            return std::unexpected(makeWinError(ERROR_REQUEST_ABORTED));
        }
        auto [currentPath, prefix] = std::move(pending.back());
        pending.pop_back();

        std::expected<DirectorySnapshotPtr, WinError> level = readDirectoryWithCancel(currentPath, cancel);
        if (!level)
        {
            if (isRoot)
            {
                return std::unexpected(level.error());
            }
            continue; // unreadable subdirectory: skip its subtree
        }
        isRoot = false;

        const DirectorySnapshotPtr snapshot = *level;
        for (const Entry& source : snapshot->entries())
        {
            if (options.maxTotalEntries > 0 && entries.size() >= options.maxTotalEntries)
            {
                truncated = true;
                break;
            }
            const QString leaf = snapshot->name(source).toString();
            const QString relativeName = prefix + leaf;

            Entry entry = source;
            entry.nameOffset = static_cast<std::uint32_t>(names.size());
            entry.nameLength = static_cast<std::uint16_t>(relativeName.size());
            names.insert(names.end(), relativeName.utf16(), relativeName.utf16() + relativeName.size());
            entries.push_back(entry);

            // FILE_ATTRIBUTE_REPARSE_POINT (0x400): listed but descended
            // into only under the explicit follow policy. Without it no
            // cycles are possible (real directories form a tree); with it
            // the visited set drops identities already walked.
            const bool isReparsePoint = (entry.attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
            if (entry.kind == EntryKind::Directory && (!isReparsePoint || options.followReparsePoints))
            {
                const QString childPath = joinPath(currentPath, leaf);
                if (options.followReparsePoints)
                {
                    const QString identity = directoryIdentity(childPath);
                    if (!identity.isEmpty())
                    {
                        if (visited.contains(identity))
                        {
                            continue;
                        }
                        visited.insert(identity);
                    }
                }
                pending.emplace_back(childPath, relativeName + u'/');
            }
        }
        if (!truncated && options.maxTotalEntries > 0 && entries.size() >= options.maxTotalEntries
            && !pending.empty())
        {
            // Cap reached exactly at a directory boundary, but unread
            // subdirectories remain: their contents are missing.
            truncated = true;
        }
    }

    RecursiveReadResult result;
    result.snapshot = std::make_shared<const DirectorySnapshot>(std::move(entries), std::move(names));
    result.truncated = truncated;
    return result;
}

std::expected<DirectorySnapshotPtr, WinError> readDirectoryRecursive(const QString& directory,
                                                                       const CancelToken& cancel)
{
    auto result = readDirectoryRecursiveDetailed(directory, cancel);
    if (!result)
    {
        return std::unexpected(result.error());
    }
    if (result->truncated)
    {
        qWarning() << "readDirectoryRecursive: entry cap reached for" << directory
                   << "- snapshot is truncated (use readDirectoryRecursiveDetailed for the flag)";
    }
    return result->snapshot;
}

} // namespace fc::win
