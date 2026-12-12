#include "fcwin/DirectoryReader.h"

#include "fccore/PathUtils.h"

#include <QDebug>

#include <array>
#include <memory>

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

} // namespace

std::expected<DirectorySnapshotPtr, WinError> readDirectory(const QString& directory)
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

    do
    {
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

std::expected<DirectorySnapshotPtr, WinError> readDirectoryRecursive(const QString& directory,
                                                                       const CancelToken& cancel)
{
    // Safety bound so a pathological tree (or a junction loop through plain
    // directories) cannot grow the snapshot without limit.
    constexpr std::size_t maxTotalEntries = 250000;

    std::vector<Entry> entries;
    std::vector<char16_t> names;
    std::vector<std::pair<QString, QString>> pending; // (absolute path, relative prefix)
    pending.emplace_back(directory, QString{});

    bool isRoot = true;
    while (!pending.empty())
    {
        if (cancel.isCancelled())
        {
            return std::unexpected(makeWinError(ERROR_REQUEST_ABORTED));
        }
        auto [currentPath, prefix] = std::move(pending.back());
        pending.pop_back();

        std::expected<DirectorySnapshotPtr, WinError> level = readDirectory(currentPath);
        if (!level)
        {
            if (isRoot)
            {
                return level;
            }
            continue; // unreadable subdirectory: skip its subtree
        }
        isRoot = false;

        const DirectorySnapshotPtr snapshot = *level;
        for (const Entry& source : snapshot->entries())
        {
            if (entries.size() >= maxTotalEntries)
            {
                break;
            }
            const QString leaf = snapshot->name(source).toString();
            const QString relativeName = prefix + leaf;

            Entry entry = source;
            entry.nameOffset = static_cast<std::uint32_t>(names.size());
            entry.nameLength = static_cast<std::uint16_t>(relativeName.size());
            names.insert(names.end(), relativeName.utf16(), relativeName.utf16() + relativeName.size());
            entries.push_back(entry);

            // FILE_ATTRIBUTE_REPARSE_POINT (0x400): listed but not descended
            // into (matches the header contract; also prevents cycles).
            if (entry.kind == EntryKind::Directory && (entry.attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0)
            {
                pending.emplace_back(joinPath(currentPath, leaf), relativeName + u'/');
            }
        }
        if (entries.size() >= maxTotalEntries)
        {
            qWarning() << "readDirectoryRecursive: entry cap reached for" << directory
                       << "- snapshot is truncated";
            break;
        }
    }

    return std::make_shared<const DirectorySnapshot>(std::move(entries), std::move(names));
}

} // namespace fc::win
