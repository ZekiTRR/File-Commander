#include "fcwin/FileOps.h"

#include "fccore/PathUtils.h"
#include "fccore/TimeUtils.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QUuid>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

#include <wrl/client.h>

#include <windows.h>
#include <aclapi.h>
#include <knownfolders.h>
#include <propidl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlobj_core.h>
#include <shobjidl_core.h>
#include <shobjidl.h>

namespace fc::win {
namespace {

FileOpError makeFileOpError(long code, const QString& path)
{
    std::array<wchar_t, 512> buffer{};
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                       nullptr,
                                       static_cast<DWORD>(code),
                                       MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                       buffer.data(),
                                       static_cast<DWORD>(buffer.size()),
                                       nullptr);
    QString message = length > 0
                          ? QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(length)).trimmed()
                          : QStringLiteral("error 0x%1").arg(static_cast<unsigned long>(code), 8, 16, QLatin1Char('0'));
    if (!path.isEmpty())
    {
        message = path + QStringLiteral(": ") + message;
    }
    return FileOpError{static_cast<unsigned long>(code), std::move(message)};
}

struct CopyContext
{
    const ProgressFunction* progress = nullptr;
};

COPYFILE2_MESSAGE_ACTION CALLBACK copyProgressRoutine(const COPYFILE2_MESSAGE* message, PVOID context)
{
    const auto* copyContext = static_cast<const CopyContext*>(context);
    if (copyContext == nullptr || copyContext->progress == nullptr || !*copyContext->progress)
    {
        return COPYFILE2_PROGRESS_CONTINUE;
    }

    switch (message->Type)
    {
    case COPYFILE2_CALLBACK_CHUNK_FINISHED:
    {
        const auto& info = message->Info.ChunkFinished;
        if (!(*copyContext->progress)(info.uliTotalBytesTransferred.QuadPart, info.uliTotalFileSize.QuadPart))
        {
            return COPYFILE2_PROGRESS_CANCEL;
        }
        return COPYFILE2_PROGRESS_CONTINUE;
    }
    case COPYFILE2_CALLBACK_ERROR:
    {
        const auto& info = message->Info.Error;
        (void)(*copyContext->progress)(info.uliTotalBytesTransferred.QuadPart, info.uliTotalFileSize.QuadPart);
        return COPYFILE2_PROGRESS_CONTINUE;
    }
    default:
        return COPYFILE2_PROGRESS_CONTINUE;
    }
}

// Clears only the read-only bit (hidden/system/etc. are preserved).
// Returns false when the entry is not read-only or clearing failed; callers
// treat that as "nothing changed" and surface the original removal error.
bool clearReadOnlyAttribute(const QString& win32Path, DWORD attributes)
{
    if ((attributes & FILE_ATTRIBUTE_READONLY) == 0)
    {
        return false;
    }
    return SetFileAttributesW(reinterpret_cast<LPCWSTR>(win32Path.utf16()),
                              attributes & ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY)) != 0;
}

std::expected<void, FileOpError> deleteRecursiveEntry(const QString& path, const QString& win32Path,
                                                      DWORD attributes, std::uint64_t size,
                                                      const ProgressFunction& progress, std::uint64_t& deleted)
{
    // Reparse points (junctions/symlinks): remove the link itself only,
    // never recurse through it into the target tree. The link entry is
    // removed regardless of the target's own attributes, and clearing
    // attributes through a reparse point could hit the target instead, so
    // there is deliberately no read-only retry on this branch.
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
    {
        const bool isDirectory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const bool removed = isDirectory ? RemoveDirectoryW(reinterpret_cast<LPCWSTR>(win32Path.utf16())) != 0
                                         : DeleteFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16())) != 0;
        if (!removed)
        {
            return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
        }
        if (!progress(deleted, 0))
        {
            return std::unexpected(makeFileOpError(ERROR_REQUEST_ABORTED, path));
        }
        return {};
    }

    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
    {
        const auto removeFile = [&win32Path]() -> DWORD {
            return DeleteFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16())) != 0 ? ERROR_SUCCESS : GetLastError();
        };
        const DWORD removeError = removeFile();
        if (removeError == ERROR_ACCESS_DENIED && clearReadOnlyAttribute(win32Path, attributes)
            && removeFile() == ERROR_SUCCESS)
        {
            deleted += size;
            if (!progress(deleted, 0))
            {
                return std::unexpected(makeFileOpError(ERROR_REQUEST_ABORTED, path));
            }
            return {};
        }
        if (removeError != ERROR_SUCCESS)
        {
            return std::unexpected(makeFileOpError(static_cast<long>(removeError), path));
        }
        deleted += size;
        if (!progress(deleted, 0))
        {
            return std::unexpected(makeFileOpError(ERROR_REQUEST_ABORTED, path));
        }
        return {};
    }

    // Read-only directory: entries cannot be removed from inside it, so
    // clear the bit up front. A failure is not fatal yet (the removal is
    // still attempted below), but it is remembered: when the bit cannot be
    // cleared the error must surface instead of a silent success.
    DWORD clearReadOnlyError = ERROR_SUCCESS;
    if ((attributes & FILE_ATTRIBUTE_READONLY) != 0 && !clearReadOnlyAttribute(win32Path, attributes))
    {
        clearReadOnlyError = GetLastError();
    }

    {
        const QString pattern = win32Path + QStringLiteral("\\*");
        WIN32_FIND_DATAW data{};
        HANDLE handle = FindFirstFileW(reinterpret_cast<LPCWSTR>(pattern.utf16()), &data);
        if (handle != INVALID_HANDLE_VALUE)
        {
            DWORD enumError = ERROR_SUCCESS;
            do
            {
                if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0)
                {
                    continue;
                }
                const QString name = QString::fromWCharArray(data.cFileName);
                const QString child = path + u'\\' + name;
                const QString childWin32 = win32Path + u'\\' + name;
                const std::uint64_t childSize =
                    (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0
                        ? 0
                        : (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
                if (auto result = deleteRecursiveEntry(child, childWin32, data.dwFileAttributes, childSize, progress,
                                                       deleted);
                    !result)
                {
                    FindClose(handle);
                    return result;
                }
            } while (FindNextFileW(handle, &data) != 0);
            enumError = GetLastError();
            FindClose(handle);
            if (enumError != ERROR_NO_MORE_FILES)
            {
                return std::unexpected(makeFileOpError(static_cast<long>(enumError), path));
            }
        }
        else
        {
            // An empty directory makes FindFirstFile fail with
            // ERROR_FILE_NOT_FOUND; anything else is a real listing error
            // and must not fall through to a misleading "not empty" from
            // RemoveDirectoryW.
            const DWORD firstError = GetLastError();
            if (firstError != ERROR_FILE_NOT_FOUND)
            {
                return std::unexpected(makeFileOpError(static_cast<long>(firstError), path));
            }
        }
    }

    const auto removeDirectory = [&win32Path]() -> DWORD {
        if (RemoveDirectoryW(reinterpret_cast<LPCWSTR>(win32Path.utf16())) != 0)
        {
            return ERROR_SUCCESS;
        }
        return GetLastError();
    };
    DWORD removeError = removeDirectory();
    if (removeError == ERROR_ACCESS_DENIED)
    {
        // Analogous to the file branch: a read-only directory that became
        // (or stayed) read-only gets one retry after clearing the bit.
        const DWORD freshAttributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(win32Path.utf16()));
        if (freshAttributes != INVALID_FILE_ATTRIBUTES && clearReadOnlyAttribute(win32Path, freshAttributes))
        {
            clearReadOnlyError = ERROR_SUCCESS; // the bit was cleared after all
            const DWORD retryError = removeDirectory();
            if (retryError != ERROR_SUCCESS)
            {
                removeError = retryError;
            }
            else
            {
                removeError = ERROR_SUCCESS;
            }
        }
    }
    if (removeError != ERROR_SUCCESS)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(removeError), path));
    }
    if (clearReadOnlyError != ERROR_SUCCESS)
    {
        // RemoveDirectoryW either succeeded despite the read-only bit or the
        // directory is gone some other way; the failed attribute update is
        // still reported with its Win32 error instead of a silent success.
        return std::unexpected(makeFileOpError(static_cast<long>(clearReadOnlyError), path));
    }
    if (!progress(deleted, 0))
    {
        return std::unexpected(makeFileOpError(ERROR_REQUEST_ABORTED, path));
    }
    return {};
}

std::expected<void, FileOpError> deleteRecursive(const QString& path, const ProgressFunction& progress, std::uint64_t& deleted)
{
    const QString win32Path = toWin32Path(path);
    // One stat for the root (attributes + size together); children inherit
    // both from the parent's FindFirstFile listing.
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (GetFileAttributesExW(reinterpret_cast<LPCWSTR>(win32Path.utf16()), GetFileExInfoStandard, &data) == 0)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
    }
    const std::uint64_t size = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
    return deleteRecursiveEntry(path, win32Path, data.dwFileAttributes, size, progress, deleted);
}

// STA RAII, copied from ShellContextMenu.cpp (not exposed in a header).
class ComApartment final
{
public:
    ComApartment()
        : m_result(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))
    {
    }

    ~ComApartment()
    {
        if (SUCCEEDED(m_result))
        {
            CoUninitialize();
        }
    }

    ComApartment(const ComApartment&) = delete;
    ComApartment& operator=(const ComApartment&) = delete;

    [[nodiscard]] HRESULT result() const noexcept
    {
        return m_result;
    }

    [[nodiscard]] bool usable() const noexcept
    {
        // RPC_E_CHANGED_MODE means the thread is already in another apartment
        // (MTA); existing COM objects still work, we just must not uninit.
        return SUCCEEDED(m_result) || m_result == RPC_E_CHANGED_MODE;
    }

private:
    HRESULT m_result;
};

std::int64_t fileTimeToTicks(const FILETIME& value)
{
    return (static_cast<std::int64_t>(value.dwHighDateTime) << 32) | static_cast<std::int64_t>(value.dwLowDateTime);
}

FILETIME ticksToFileTime(std::int64_t ticks)
{
    FILETIME value{};
    value.dwLowDateTime = static_cast<DWORD>(ticks & 0xFFFFFFFFLL);
    value.dwHighDateTime = static_cast<DWORD>((ticks >> 32) & 0xFFFFFFFFLL);
    return value;
}

struct HandleGuard
{
    HANDLE handle = INVALID_HANDLE_VALUE;
    ~HandleGuard()
    {
        if (handle != INVALID_HANDLE_VALUE)
        {
            CloseHandle(handle);
        }
    }
    HandleGuard() = default;
    HandleGuard(const HandleGuard&) = delete;
    HandleGuard& operator=(const HandleGuard&) = delete;
};

QString displayNameOf(IShellFolder* folder, PCUITEMID_CHILD child, DWORD flags)
{
    STRRET text{};
    if (FAILED(folder->GetDisplayNameOf(child, flags, &text)))
    {
        return {};
    }
    if (text.uType == STRRET_WSTR)
    {
        const QString result = QString::fromWCharArray(text.pOleStr);
        CoTaskMemFree(text.pOleStr);
        return result;
    }
    if (text.uType == STRRET_OFFSET)
    {
        // Offset (in wchar_t's) into the child PIDL's inline string.
        const auto* base = reinterpret_cast<const wchar_t*>(child);
        return QString::fromWCharArray(base + text.uOffset);
    }
    return {};
}

QString shellItemDisplayName(IShellItem* item, SIGDN kind)
{
    LPWSTR raw = nullptr;
    if (FAILED(item->GetDisplayName(kind, &raw)) || raw == nullptr)
    {
        return {};
    }
    const QString result = QString::fromWCharArray(raw);
    CoTaskMemFree(raw);
    return result;
}

// Displaced (Recycle Bin) property keys. Primary keys use the SDK
// definitions in shlguid.h: PSGUID_DISPLACED = {9B174B33-40FF-11D2-A27E-
// 00C04FC30871}, PID_DISPLACED_FROM = 2, PID_DISPLACED_DATE = 3. Two
// fallback keys carry the GUIDs named in the original task spec
// ({F29F85E0-...} is PSGUID_SUMMARYINFORMATION and {B725F130-47CE-...} a
// storage-variant GUID); they are tried only if the SDK keys yield nothing.
constexpr PROPERTYKEY kOriginalLocationKey{
    {0x9B174B33u, 0x40FFu, 0x11D2u, {0xA2, 0x7E, 0x00, 0xC0, 0x4F, 0xC3, 0x08, 0x71}}, 2 /*PID_DISPLACED_FROM*/};
constexpr PROPERTYKEY kDateDeletedKey{
    {0x9B174B33u, 0x40FFu, 0x11D2u, {0xA2, 0x7E, 0x00, 0xC0, 0x4F, 0xC3, 0x08, 0x71}}, 3 /*PID_DISPLACED_DATE*/};
constexpr PROPERTYKEY kOriginalLocationAltKey{
    {0xF29F85E0u, 0x4FF9u, 0x1068u, {0xAB, 0x91, 0x08, 0x00, 0x2B, 0x27, 0xB3, 0xD9}}, 2};
constexpr PROPERTYKEY kDateDeletedAltKey{
    {0xB725F130u, 0x47CEu, 0x101Au, {0xA5, 0xF1, 0x02, 0x60, 0x8C, 0x9E, 0x44, 0xE2}}, 3};

struct PropVariantGuard
{
    PROPVARIANT value{};
    ~PropVariantGuard()
    {
        PropVariantClear(&value);
    }
    PropVariantGuard() = default;
    PropVariantGuard(const PropVariantGuard&) = delete;
    PropVariantGuard& operator=(const PropVariantGuard&) = delete;
};

bool propVariantToString(const PROPVARIANT& value, QString& out)
{
    switch (value.vt)
    {
    case VT_LPWSTR:
        if (value.pwszVal != nullptr)
        {
            out = QString::fromWCharArray(value.pwszVal);
        }
        return !out.isEmpty();
    case VT_BSTR:
        if (value.bstrVal != nullptr)
        {
            out = QString::fromWCharArray(value.bstrVal, static_cast<qsizetype>(SysStringLen(value.bstrVal)));
        }
        return !out.isEmpty();
    case VT_LPSTR:
        if (value.pszVal != nullptr)
        {
            out = QString::fromLocal8Bit(value.pszVal);
        }
        return !out.isEmpty();
    default:
        return false;
    }
}

bool propVariantToDateTime(const PROPVARIANT& value, QDateTime& out)
{
    if (value.vt == VT_FILETIME)
    {
        const std::int64_t ticks =
            (static_cast<std::int64_t>(value.filetime.dwHighDateTime) << 32) |
            static_cast<std::int64_t>(value.filetime.dwLowDateTime);
        out = fileTimeToDateTime(ticks);
        return out.isValid();
    }
    if (value.vt == VT_DATE)
    {
        // OLE Automation date: days since 1899-12-30. 25569 days = Unix epoch.
        const std::int64_t millis = static_cast<std::int64_t>((value.date + 25569.0) * 86400000.0);
        out = QDateTime::fromMSecsSinceEpoch(millis);
        return out.isValid();
    }
    return false;
}

// IShellFolder2::GetDetailsEx yields VARIANT (not PROPVARIANT): strings come
// back as VT_BSTR and times as VT_DATE (OLE Automation dates).
bool comVariantToString(const VARIANT& value, QString& out)
{
    if (value.vt != VT_BSTR || value.bstrVal == nullptr)
    {
        return false;
    }
    out = QString::fromWCharArray(value.bstrVal, static_cast<qsizetype>(SysStringLen(value.bstrVal)));
    return !out.isEmpty();
}

bool comVariantToDateTime(const VARIANT& value, QDateTime& out)
{
    if (value.vt != VT_DATE)
    {
        return false;
    }
    const std::int64_t millis = static_cast<std::int64_t>((value.date + 25569.0) * 86400000.0);
    out = QDateTime::fromMSecsSinceEpoch(millis);
    return out.isValid();
}

std::uint64_t readLittleEndian64(const QByteArray& data, qsizetype offset)
{
    std::uint64_t value = 0;
    for (qsizetype index = 0; index < 8; ++index)
    {
        value |= static_cast<std::uint64_t>(static_cast<unsigned char>(data.at(offset + index))) << (index * 8);
    }
    return value;
}

// Parses one Recycle Bin $I* sidecar (the info file next to its $R* data
// file). Layout, all little-endian: int64 version (1 or 2), int64 original
// file size, FILETIME deletion time, then (v2 only) a uint32 item count,
// then the original path as a NUL-terminated UTF-16LE string. Everything is
// validated before use: version, header/path bounds, an even path byte
// count, no embedded NULs, a sane absolute path. Returns true only when a
// valid original path was extracted; `dateDeleted` is filled only then and
// only when the caller has no deletion date yet.
bool readRecycleBinInfoFile(const QString& infoPath, QString& originalPath, QDateTime& dateDeleted)
{
    constexpr qsizetype maxInfoFileBytes = 1024 * 1024;
    constexpr qsizetype headerSizeV1 = 24;
    constexpr qsizetype headerSizeV2 = 28;

    QFile file(infoPath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return false;
    }
    const qsizetype fileSize = file.size();
    if (fileSize < headerSizeV1 || fileSize > maxInfoFileBytes)
    {
        return false;
    }
    const QByteArray data = file.readAll();
    if (data.size() != fileSize)
    {
        return false;
    }

    const std::uint64_t version = readLittleEndian64(data, 0);
    if (version != 1 && version != 2)
    {
        return false;
    }
    const qsizetype headerSize = version == 2 ? headerSizeV2 : headerSizeV1;
    qsizetype pathBytes = data.size() - headerSize;
    pathBytes -= pathBytes % 2;
    if (pathBytes < 2)
    {
        return false;
    }

    std::vector<char16_t> units(static_cast<std::size_t>(pathBytes / 2));
    std::memcpy(units.data(), data.constData() + headerSize, static_cast<std::size_t>(pathBytes));
    while (!units.empty() && units.back() == 0)
    {
        units.pop_back();
    }
    if (units.empty() || units.size() > 32767)
    {
        return false;
    }
    for (const char16_t unit : units)
    {
        if (unit == 0)
        {
            return false;
        }
    }

    const QString parsed = QDir::cleanPath(
        QDir::fromNativeSeparators(QString::fromUtf16(units.data(), static_cast<qsizetype>(units.size()))));
    if (parsed.isEmpty() || parsed == QStringLiteral(".") || !QFileInfo(parsed).isAbsolute())
    {
        return false;
    }

    originalPath = parsed;
    if (!dateDeleted.isValid())
    {
        const auto ticks = static_cast<std::int64_t>(readLittleEndian64(data, 16));
        const QDateTime deleted = fileTimeToDateTime(ticks);
        if (deleted.isValid())
        {
            dateDeleted = deleted;
        }
    }
    return true;
}

} // namespace

std::expected<std::vector<DirectoryEntry>, FileOpError> listDirectory(const QString& directory)
{
    const QString win32Dir = toWin32Path(directory);
    QString pattern = win32Dir;
    if (!pattern.endsWith(u'\\'))
    {
        pattern += u'\\';
    }
    pattern += u'*';

    WIN32_FIND_DATAW data{};
    // FindExInfoBasic skips 8.3 short names (a per-entry cost); the large
    // fetch hint batches the listing on local volumes.
    HANDLE handle = FindFirstFileExW(reinterpret_cast<LPCWSTR>(pattern.utf16()), FindExInfoBasic, &data,
                                     FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (handle == INVALID_HANDLE_VALUE)
    {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_NO_MORE_FILES)
        {
            return std::vector<DirectoryEntry>{};
        }
        return std::unexpected(makeFileOpError(static_cast<long>(error), directory));
    }

    std::vector<DirectoryEntry> entries;
    do
    {
        if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0)
        {
            continue;
        }
        DirectoryEntry entry;
        entry.name = QString::fromWCharArray(data.cFileName);
        entry.attributes = data.dwFileAttributes;
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
        {
            entry.size = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
        }
        entries.push_back(std::move(entry));
    } while (FindNextFileW(handle, &data) != 0);
    const DWORD enumError = GetLastError();
    FindClose(handle);
    if (enumError != ERROR_NO_MORE_FILES)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(enumError), directory));
    }
    return entries;
}

std::expected<void, FileOpError> deleteEntry(const QString& path, std::optional<std::uint32_t> attributes)
{
    const QString win32Path = toWin32Path(path);
    DWORD resolved = INVALID_FILE_ATTRIBUTES;
    if (attributes.has_value())
    {
        resolved = *attributes;
    }
    else
    {
        resolved = GetFileAttributesW(reinterpret_cast<LPCWSTR>(win32Path.utf16()));
        if (resolved == INVALID_FILE_ATTRIBUTES)
        {
            return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
        }
    }

    const bool isDirectory = (resolved & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const bool isReparse = (resolved & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    const auto removeOnce = [&win32Path, isDirectory]() -> DWORD {
        if (isDirectory)
        {
            return RemoveDirectoryW(reinterpret_cast<LPCWSTR>(win32Path.utf16())) != 0 ? ERROR_SUCCESS
                                                                                       : GetLastError();
        }
        return DeleteFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16())) != 0 ? ERROR_SUCCESS : GetLastError();
    };

    DWORD error = removeOnce();
    // Reparse points are removed as links only and never go through an
    // attribute clear (it could hit the target instead).
    if (error == ERROR_ACCESS_DENIED && !isReparse)
    {
        DWORD clearAttributes = resolved;
        if (isDirectory && attributes.has_value())
        {
            // Only on this rare error path re-query the directory; for files
            // the listing attributes already carry the read-only bit.
            const DWORD freshAttributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(win32Path.utf16()));
            if (freshAttributes != INVALID_FILE_ATTRIBUTES)
            {
                clearAttributes = freshAttributes;
            }
        }
        if (clearReadOnlyAttribute(win32Path, clearAttributes) && removeOnce() == ERROR_SUCCESS)
        {
            error = ERROR_SUCCESS;
        }
    }
    if (error != ERROR_SUCCESS)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(error), path));
    }
    return {};
}

std::expected<bool, FileOpError> createDirectory(const QString& path)
{
    const QString win32Path = toWin32Path(path);
    if (CreateDirectoryW(reinterpret_cast<LPCWSTR>(win32Path.utf16()), nullptr) != 0)
    {
        return true;
    }
    const DWORD error = GetLastError();
    if (error == ERROR_ALREADY_EXISTS)
    {
        const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(win32Path.utf16()));
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        {
            return false;
        }
        return std::unexpected(makeFileOpError(static_cast<long>(ERROR_ALREADY_EXISTS), path));
    }
    return std::unexpected(makeFileOpError(static_cast<long>(error), path));
}

std::expected<void, FileOpError> copyFile(const QString& source, const QString& target, const ProgressFunction& progress)
{
    const QString sourcePath = toWin32Path(source);
    const QString targetPath = toWin32Path(target);
    // A new target is written directly by CopyFile2 (no temp file + rename
    // round trip). An existing target is copied to a unique sibling and
    // renamed on success so cancelling or failing never truncates/overwrites
    // it. The existence check is one GetFileAttributesW.
    const bool targetExists =
        GetFileAttributesW(reinterpret_cast<LPCWSTR>(targetPath.utf16())) != INVALID_FILE_ATTRIBUTES;
    const QString destinationPath =
        targetExists
            ? toWin32Path(targetPath + QStringLiteral(".fctmp-")
                          + QUuid::createUuid().toString(QUuid::WithoutBraces))
            : targetPath;

    BOOL cancel = FALSE;
    CopyContext context{&progress};
    COPYFILE2_EXTENDED_PARAMETERS parameters{};
    parameters.dwSize = sizeof(parameters);
    parameters.pfCancel = &cancel;
    parameters.pProgressRoutine = &copyProgressRoutine;
    parameters.pvCallbackContext = &context;

    const HRESULT result = CopyFile2(reinterpret_cast<LPCWSTR>(sourcePath.utf16()),
                                     reinterpret_cast<LPCWSTR>(destinationPath.utf16()),
                                     &parameters);
    if (FAILED(result))
    {
        // For the direct path this removes the partial new target (the
        // target did not exist before); for the temp path it removes the
        // sibling so the existing target stays untouched.
        DeleteFileW(reinterpret_cast<LPCWSTR>(destinationPath.utf16()));
        // CopyFile2 reports Win32 failures as HRESULT_FROM_WIN32 codes; unwrap
        // them so the caller's transient-error retry logic sees the real code.
        const long code = HRESULT_FACILITY(result) == FACILITY_WIN32 ? HRESULT_CODE(result) : result;
        return std::unexpected(makeFileOpError(code, source));
    }
    if (!targetExists)
    {
        return {};
    }
    // The publication is a rename, which is atomic without write-through:
    // the target is either the complete copy or the old content, never a
    // truncated file. Durability across a power loss is a separate property
    // and is not promised here (the resumable path keeps it for journaled
    // copies).
    if (MoveFileExW(reinterpret_cast<LPCWSTR>(destinationPath.utf16()),
                    reinterpret_cast<LPCWSTR>(targetPath.utf16()),
                    MOVEFILE_REPLACE_EXISTING) == 0)
    {
        const DWORD error = GetLastError();
        DeleteFileW(reinterpret_cast<LPCWSTR>(destinationPath.utf16()));
        return std::unexpected(makeFileOpError(static_cast<long>(error), target));
    }
    return {};
}

namespace {

struct FileHandleDeleter
{
    void operator()(HANDLE handle) const noexcept
    {
        if (handle != nullptr && handle != INVALID_HANDLE_VALUE)
        {
            CloseHandle(handle);
        }
    }
};
using FileHandle = std::unique_ptr<void, FileHandleDeleter>;

// Process-wide token bucket shared by all streamed copies, so the
// configured limit is a total throughput cap, not per-file.
bool acquireRateLimit(std::uint64_t bytes, std::uint64_t ratePerSecond, const ProgressFunction& progress,
                      std::uint64_t done, std::uint64_t total)
{
    if (ratePerSecond == 0)
    {
        return true;
    }
    static std::mutex mutex;
    static double tokens = 0.0;
    static auto lastRefill = std::chrono::steady_clock::now();
    static bool bucketInitialized = false;
    for (;;)
    {
        std::uint64_t waitMs = 1;
        {
            const std::lock_guard lock(mutex);
            const auto now = std::chrono::steady_clock::now();
            const double elapsed = std::chrono::duration<double>(now - lastRefill).count();
            lastRefill = now;
            const double cap = std::max<double>(static_cast<double>(ratePerSecond), static_cast<double>(bytes));
            if (!bucketInitialized)
            {
                // Start with one chunk available instead of delaying the
                // first write until a whole chunk has accumulated.
                bucketInitialized = true;
                tokens = cap;
            }
            tokens = std::min(tokens + elapsed * static_cast<double>(ratePerSecond), cap);
            if (tokens >= static_cast<double>(bytes))
            {
                tokens -= static_cast<double>(bytes);
                return true;
            }
            // Wait just long enough for the bucket to refill the deficit
            // instead of polling every few milliseconds.
            const double deficit = (static_cast<double>(bytes) - tokens) / static_cast<double>(ratePerSecond);
            waitMs = static_cast<std::uint64_t>(deficit * 1000.0) + 1;
        }
        // One bounded sleep: short enough that cancel/pause (delivered through
        // the progress callback) stay responsive, long enough to stop the
        // busy polling. Competing copies may take the refilled tokens first,
        // hence the loop.
        Sleep(static_cast<DWORD>(std::min<std::uint64_t>(std::max<std::uint64_t>(waitMs, 1), 100)));
        if (!progress(done, total))
        {
            return false;
        }
    }
}

// Bump when the journal layout or its validation changes: journals written
// by an older build are then treated as invalid and the copy restarts.
constexpr int copyJournalVersion = 2;

QString sampleHashOfFile(const QString& path, std::uint64_t maxBytes)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return {};
    }
    const QByteArray sample = file.read(static_cast<qsizetype>(std::min<std::uint64_t>(maxBytes, 256 * 1024)));
    return QString::fromLatin1(QCryptographicHash::hash(sample, QCryptographicHash::Sha256).toHex());
}

} // namespace

std::expected<void, FileOpError> copyFileStreamed(const QString& source, const QString& target,
                                                  const ProgressFunction& progress, const StreamedCopyOptions& options)
{
    const QString sourceWin = toWin32Path(source);
    const QString targetWin = toWin32Path(target);
    // An empty callback (callers that only commit a finished temp file, e.g.
    // a cross-volume Move commit) behaves like "never cancel".
    const ProgressFunction reportProgress =
        progress ? progress : ProgressFunction([](std::uint64_t, std::uint64_t) { return true; });
    const QString partialDisplay = target + QStringLiteral(".fcpartial");
    const QString journalDisplay = target + QStringLiteral(".fcjournal");
    // Suffixes are appended on the display path and the full result is run
    // through toWin32Path again so a long target still gets the extended
    // prefix after the suffix was added (no-op for short paths). Sidecar
    // deletion always goes through the Win32 paths: Qt's QFile::remove does
    // not use the \\?\ prefix, so it cannot delete sidecars beyond MAX_PATH.
    const QString partialWin = toWin32Path(partialDisplay);
    const QString journalWin = toWin32Path(journalDisplay);

    WIN32_FILE_ATTRIBUTE_DATA sourceData{};
    if (GetFileAttributesExW(reinterpret_cast<LPCWSTR>(sourceWin.utf16()), GetFileExInfoStandard, &sourceData) == 0)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), source));
    }
    const std::uint64_t sourceSize =
        (static_cast<std::uint64_t>(sourceData.nFileSizeHigh) << 32) | sourceData.nFileSizeLow;
    const std::uint64_t mtimeTicks =
        (static_cast<std::uint64_t>(sourceData.ftLastWriteTime.dwHighDateTime) << 32)
        | sourceData.ftLastWriteTime.dwLowDateTime;

    FileHandle sourceHandle(CreateFileW(reinterpret_cast<LPCWSTR>(sourceWin.utf16()), GENERIC_READ,
                                        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (sourceHandle.get() == nullptr || sourceHandle.get() == INVALID_HANDLE_VALUE)
    {
        sourceHandle.release();
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), source));
    }

    // Identity of the file the journal would belong to: a resume must never
    // continue a partial written for a different file (the path may have been
    // recycled). Journals without it are invalid and the copy starts over.
    // Only collected when journaling is enabled: the plain path has no journal.
    FILE_ID_INFO sourceFileId{};
    const bool haveSourceFileId =
        options.resume
        && GetFileInformationByHandleEx(sourceHandle.get(), FileIdInfo, &sourceFileId,
                                        static_cast<DWORD>(sizeof(sourceFileId))) != 0;
    QString sourceFileIdHex;
    QString sourceVolumeId;
    if (haveSourceFileId)
    {
        constexpr qsizetype fileIdSize = 16; // FILE_ID_128 is 16 raw bytes
        sourceFileIdHex = QString::fromLatin1(
            QByteArray(reinterpret_cast<const char*>(&sourceFileId.FileId), fileIdSize).toHex());
        sourceVolumeId = QString::number(sourceFileId.VolumeSerialNumber);
    }

    std::uint64_t done = 0;
    // Sample hash of the first 256 KiB, maintained while copying (only when
    // journaling) instead of re-opening the partial file on every journal
    // write. On resume the matching prefix is seeded from the source.
    constexpr std::uint64_t sampleBytes = 256 * 1024;
    QCryptographicHash sampleHasher(QCryptographicHash::Sha256);
    std::uint64_t sampleBytesHashed = 0;
    QString cachedSampleHex;
    bool sampleHexDirty = options.resume;
    const auto currentSampleHex = [&]() -> QString {
        if (sampleHexDirty)
        {
            cachedSampleHex = QString::fromLatin1(sampleHasher.result().toHex());
            sampleHexDirty = false;
        }
        return cachedSampleHex;
    };
    // Resume only from regular files: a pre-planted .fcpartial symlink or
    // junction would otherwise redirect the writes (and the truncation)
    // into an unrelated victim file.
    const auto isReparsePoint = [](const QString& path) {
        const QString win = toWin32Path(path);
        const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(win.utf16()));
        return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    };
    const bool resumeAllowed =
        options.resume && !isReparsePoint(partialDisplay) && !isReparsePoint(journalDisplay);
    if (resumeAllowed && QFileInfo::exists(partialDisplay) && QFileInfo::exists(journalDisplay))
    {
        QFile journalFile(journalDisplay);
        if (journalFile.open(QIODevice::ReadOnly))
        {
            const QJsonObject journal = QJsonDocument::fromJson(journalFile.readAll()).object();
            // Sizes and FILETIME ticks exceed the exact-integer range of a
            // JSON double, so the journal stores them as decimal strings.
            const auto journalUInt = [&journal](const char* key) -> std::uint64_t {
                const QJsonValue value = journal.value(QLatin1String(key));
                if (value.isString())
                {
                    bool ok = false;
                    const std::uint64_t parsed = value.toString().toULongLong(&ok);
                    return ok ? parsed : 0;
                }
                const double number = value.toDouble(-1);
                return number < 0 ? 0 : static_cast<std::uint64_t>(number);
            };
            const std::uint64_t journalDone = journalUInt("done");
            const bool journalMatches =
                haveSourceFileId
                && journal.value(QStringLiteral("version")).toInt(0) == copyJournalVersion
                && journal.value(QStringLiteral("volume")).toString() == sourceVolumeId
                && journal.value(QStringLiteral("fileId")).toString() == sourceFileIdHex
                && journal.value(QStringLiteral("source")).toString() == QDir::toNativeSeparators(source)
                && journalUInt("size") == sourceSize
                && journalUInt("mtime") == mtimeTicks
                && journalDone <= sourceSize
                && static_cast<std::uint64_t>(QFileInfo(partialDisplay).size()) == journalDone
                && sampleHashOfFile(partialDisplay, journalDone) == journal.value(QStringLiteral("sample")).toString();
            if (journalMatches && journalDone > 0)
            {
                done = journalDone;
            }
        }
    }

    const DWORD creation = done > 0 ? OPEN_EXISTING : CREATE_ALWAYS;
    // Open the link itself, never its target, and reject reparse points: the
    // name is predictable, so another process could have planted a symlink.
    FileHandle partialHandle(CreateFileW(reinterpret_cast<LPCWSTR>(partialWin.utf16()),
                                         GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, creation,
                                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (partialHandle.get() == nullptr || partialHandle.get() == INVALID_HANDLE_VALUE)
    {
        partialHandle.release();
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), target));
    }
    // A non-resumable streamed copy leaves nothing behind on cancel/failure:
    // close the partial handle (the file was opened without
    // FILE_SHARE_DELETE, so removal needs it closed first) and delete both
    // sidecars through their extended-length Win32 paths. Resumable copies
    // keep <.fcpartial, .fcjournal> for a later resume, as before.
    const auto discardPartial = [&]() {
        if (options.resume)
        {
            return;
        }
        partialHandle.reset();
        sourceHandle.reset();
        DeleteFileW(reinterpret_cast<LPCWSTR>(partialWin.utf16()));
        DeleteFileW(reinterpret_cast<LPCWSTR>(journalWin.utf16()));
    };
    {
        BY_HANDLE_FILE_INFORMATION handleInfo{};
        if (GetFileInformationByHandle(partialHandle.get(), &handleInfo) == 0
            || (handleInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        {
            // Do not leave the empty .fcpartial created by CREATE_ALWAYS for
            // a non-resumable copy (for a reparse point DeleteFileW removes
            // the link itself, never its target).
            discardPartial();
            return std::unexpected(makeFileOpError(static_cast<long>(ERROR_ACCESS_DENIED), target));
        }
    }
    if (options.resume && done > 0)
    {
        // Seed the running sample hash with the prefix already present in
        // the partial file (read from the source, which is still at offset 0;
        // the SetFilePointerEx below then seeks it to `done`).
        const DWORD prefixBytes = static_cast<DWORD>(std::min<std::uint64_t>(done, sampleBytes));
        if (prefixBytes > 0)
        {
            std::vector<char> prefix(prefixBytes);
            DWORD prefixRead = 0;
            while (prefixRead < prefixBytes)
            {
                DWORD got = 0;
                if (ReadFile(sourceHandle.get(), prefix.data() + prefixRead, prefixBytes - prefixRead, &got, nullptr)
                    == 0)
                {
                    return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), source));
                }
                if (got == 0)
                {
                    // The source shrank after the journal was written; the
                    // resume cannot be seeded from it.
                    return std::unexpected(makeFileOpError(static_cast<long>(ERROR_HANDLE_EOF), source));
                }
                prefixRead += got;
            }
            sampleHasher.addData(QByteArrayView(prefix.data(), static_cast<qsizetype>(prefixRead)));
            sampleBytesHashed = prefixRead;
            sampleHexDirty = true;
        }
    }
    if (done > 0)
    {
        LARGE_INTEGER offset{};
        offset.QuadPart = static_cast<LONGLONG>(done);
        if (SetFilePointerEx(partialHandle.get(), offset, nullptr, FILE_BEGIN) == 0)
        {
            return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), target));
        }
        offset.QuadPart = static_cast<LONGLONG>(done);
        if (SetFilePointerEx(sourceHandle.get(), offset, nullptr, FILE_BEGIN) == 0)
        {
            return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), source));
        }
    }

    const auto writeJournal = [&]() -> std::expected<void, FileOpError> {
        if (!options.resume)
        {
            return {};
        }
        // One flush per journal commit (previously the caller flushed and
        // this function flushed again). The partial data must be durable
        // before the journal advertises its length, so a failed flush is a
        // hard error: the caller aborts before the target is published.
        if (FlushFileBuffers(partialHandle.get()) == 0)
        {
            return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), target));
        }
        QJsonObject journal;
        journal.insert(QStringLiteral("version"), copyJournalVersion);
        journal.insert(QStringLiteral("volume"), sourceVolumeId);
        journal.insert(QStringLiteral("fileId"), sourceFileIdHex);
        journal.insert(QStringLiteral("source"), QDir::toNativeSeparators(source));
        journal.insert(QStringLiteral("size"), QString::number(sourceSize));
        journal.insert(QStringLiteral("mtime"), QString::number(mtimeTicks));
        journal.insert(QStringLiteral("done"), QString::number(done));
        journal.insert(QStringLiteral("sample"), currentSampleHex());
        QSaveFile journalFile(journalDisplay);
        const auto journalFailure = [&journalFile, &journalDisplay]() {
            return std::unexpected(FileOpError{static_cast<unsigned long>(ERROR_WRITE_FAULT),
                                               journalDisplay + QStringLiteral(": ") + journalFile.errorString()});
        };
        if (!journalFile.open(QIODevice::WriteOnly | QIODevice::Text))
        {
            return journalFailure();
        }
        const QByteArray payload = QJsonDocument(journal).toJson(QJsonDocument::Compact);
        if (journalFile.write(payload) != payload.size() || !journalFile.commit())
        {
            return journalFailure();
        }
        return {};
    };

    constexpr std::uint64_t chunkBytes = 1024 * 1024;
    constexpr std::uint64_t journalEveryBytes = 16 * 1024 * 1024;
    std::uint64_t nextJournalAt = journalEveryBytes;
    std::vector<char> buffer(static_cast<std::size_t>(chunkBytes));
    while (done < sourceSize)
    {
        const DWORD wanted = static_cast<DWORD>(std::min<std::uint64_t>(chunkBytes, sourceSize - done));
        DWORD readBytes = 0;
        if (ReadFile(sourceHandle.get(), buffer.data(), wanted, &readBytes, nullptr) == 0 || readBytes == 0)
        {
            const DWORD readError = GetLastError();
            (void)writeJournal(); // the original read error takes precedence
            discardPartial();
            return std::unexpected(makeFileOpError(static_cast<long>(readError), source));
        }
        if (!acquireRateLimit(readBytes, options.bytesPerSecond, reportProgress, done, sourceSize))
        {
            (void)writeJournal(); // the cancellation error takes precedence
            discardPartial();
            return std::unexpected(makeFileOpError(ERROR_REQUEST_ABORTED, source));
        }
        DWORD written = 0;
        if (WriteFile(partialHandle.get(), buffer.data(), readBytes, &written, nullptr) == 0 || written != readBytes)
        {
            const DWORD writeError = GetLastError();
            // Drop any partially written chunk so the journaled length and
            // the partial file length describe the same prefix on resume.
            LARGE_INTEGER truncateAt{};
            truncateAt.QuadPart = static_cast<LONGLONG>(done);
            if (SetFilePointerEx(partialHandle.get(), truncateAt, nullptr, FILE_BEGIN) != 0)
            {
                SetEndOfFile(partialHandle.get());
            }
            (void)writeJournal(); // the original write error takes precedence
            discardPartial();
            return std::unexpected(makeFileOpError(static_cast<long>(writeError), target));
        }
        if (options.resume && sampleBytesHashed < sampleBytes)
        {
            const std::uint64_t take = std::min<std::uint64_t>(readBytes, sampleBytes - sampleBytesHashed);
            sampleHasher.addData(QByteArrayView(buffer.data(), static_cast<qsizetype>(take)));
            sampleBytesHashed += take;
            sampleHexDirty = true;
        }
        done += readBytes;
        if (!reportProgress(done, sourceSize))
        {
            (void)writeJournal(); // the cancellation error takes precedence
            discardPartial();
            return std::unexpected(makeFileOpError(ERROR_REQUEST_ABORTED, source));
        }
        if (options.resume && done >= nextJournalAt)
        {
            if (auto journalResult = writeJournal(); !journalResult) // flushes once
            {
                discardPartial();
                return journalResult;
            }
            nextJournalAt = done + journalEveryBytes;
        }
    }

    if (options.resume)
    {
        // Only a journaled copy promises durability; the plain path publishes
        // atomically without forcing the data to disk (durability is a
        // separate property and would cost a flush per file). writeJournal()
        // flushes the partial handle, and a flush/journal failure must abort
        // before the target is published.
        if (auto journalResult = writeJournal(); !journalResult)
        {
            discardPartial(); // resume is on here, so the sidecars stay for a retry
            return journalResult;
        }
    }
    partialHandle.reset();
    sourceHandle.reset();

    if (MoveFileExW(reinterpret_cast<LPCWSTR>(partialWin.utf16()), reinterpret_cast<LPCWSTR>(targetWin.utf16()),
                    MOVEFILE_REPLACE_EXISTING | (options.resume ? MOVEFILE_WRITE_THROUGH : 0))
        == 0)
    {
        const DWORD moveError = GetLastError();
        if (!options.resume)
        {
            // No resume will consume the complete partial: do not leave a
            // stray .fcpartial next to the untouched target.
            DeleteFileW(reinterpret_cast<LPCWSTR>(partialWin.utf16()));
            DeleteFileW(reinterpret_cast<LPCWSTR>(journalWin.utf16()));
        }
        return std::unexpected(makeFileOpError(static_cast<long>(moveError), target));
    }
    DeleteFileW(reinterpret_cast<LPCWSTR>(journalWin.utf16()));

    const DWORD preserveMask = static_cast<DWORD>(~(FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT
                                                    | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_TEMPORARY));
    if (SetFileAttributesW(reinterpret_cast<LPCWSTR>(targetWin.utf16()), sourceData.dwFileAttributes & preserveMask)
        == 0)
    {
        const DWORD attributeError = GetLastError();
        qWarning() << "copyFileStreamed: SetFileAttributesW failed for" << target << "with Win32 error"
                   << static_cast<qulonglong>(attributeError);
    }
    {
        FileHandle targetHandle(CreateFileW(reinterpret_cast<LPCWSTR>(targetWin.utf16()), FILE_WRITE_ATTRIBUTES, 0,
                                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (targetHandle.get() != nullptr && targetHandle.get() != INVALID_HANDLE_VALUE)
        {
            if (SetFileTime(targetHandle.get(), &sourceData.ftCreationTime, &sourceData.ftLastAccessTime,
                            &sourceData.ftLastWriteTime)
                == 0)
            {
                const DWORD timeError = GetLastError();
                qWarning() << "copyFileStreamed: SetFileTime failed for" << target << "with Win32 error"
                           << static_cast<qulonglong>(timeError);
            }
        }
        else
        {
            const DWORD openError = GetLastError();
            qWarning() << "copyFileStreamed: cannot open target for timestamp update" << target
                       << "with Win32 error" << static_cast<qulonglong>(openError);
        }
    }

    if (options.copyAcl) {
        // Best effort: the copy itself already succeeded, so an ACL that
        // cannot be read/applied (foreign owner, missing privilege) must
        // not turn the whole operation into a failure. Failures are still
        // logged so an unexpectedly missing ACL is visible.
        PSECURITY_DESCRIPTOR sourceDescriptor = nullptr;
        const DWORD getResult = GetNamedSecurityInfoW(
            reinterpret_cast<LPCWSTR>(sourceWin.utf16()), SE_FILE_OBJECT,
            OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, nullptr, nullptr,
            nullptr, nullptr, &sourceDescriptor);
        if (getResult != ERROR_SUCCESS || sourceDescriptor == nullptr) {
            qWarning() << "copyFileStreamed: GetNamedSecurityInfoW failed for" << source
                       << "with Win32 error" << static_cast<qulonglong>(getResult);
        } else {
            const DWORD length = GetSecurityDescriptorLength(sourceDescriptor);
            const QByteArray descriptorBytes(reinterpret_cast<const char*>(sourceDescriptor),
                                             static_cast<qsizetype>(length));
            LocalFree(sourceDescriptor);
            if (SetFileSecurityW(reinterpret_cast<LPCWSTR>(targetWin.utf16()),
                                 OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                                 reinterpret_cast<PSECURITY_DESCRIPTOR>(
                                     const_cast<char*>(descriptorBytes.constData())))
                == 0)
            {
                const DWORD securityError = GetLastError();
                qWarning() << "copyFileStreamed: SetFileSecurityW failed for" << target << "with Win32 error"
                           << static_cast<qulonglong>(securityError);
            }
        }
    }
    return {};
}

std::expected<void, FileOpError> moveFileCrossVolume(const QString& source, const QString& target,
                                                     const ProgressFunction& progress)
{
    return moveFileCrossVolume(source, target, progress, StreamedCopyOptions{0, false, false});
}

std::expected<void, FileOpError> moveFileCrossVolume(const QString& source, const QString& target,
                                                     const ProgressFunction& progress,
                                                     const StreamedCopyOptions& options)
{
    const QString sourceWin = toWin32Path(source);
    const DWORD sourceAttributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(sourceWin.utf16()));
    if (sourceAttributes == INVALID_FILE_ATTRIBUTES)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), source));
    }
    if ((sourceAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
    {
        // Directories are copied tree-by-tree by the caller (Operation).
        return std::unexpected(makeFileOpError(ERROR_NOT_SAME_DEVICE, source));
    }

    // The copy pipelines write an existing target through a sibling temp file
    // + atomic rename and remove the temp on cancel/failure, so a cancelled or
    // failed move never touches an existing target and never loses the source.
    const bool useStreamed = options.resume || options.bytesPerSecond > 0 || options.copyAcl;
    std::expected<void, FileOpError> copied =
        useStreamed ? copyFileStreamed(source, target, progress, options) : copyFile(source, target, progress);
    if (!copied)
    {
        return copied; // source untouched; target (if any) unchanged
    }

    // The target is fully published: only now remove the source. On failure
    // the source stays and the complete target remains (no data is lost).
    const auto removeSource = [&sourceWin]() -> DWORD {
        return DeleteFileW(reinterpret_cast<LPCWSTR>(sourceWin.utf16())) != 0 ? ERROR_SUCCESS : GetLastError();
    };
    DWORD removeError = removeSource();
    if (removeError == ERROR_ACCESS_DENIED && clearReadOnlyAttribute(sourceWin, sourceAttributes)
        && removeSource() == ERROR_SUCCESS)
    {
        return {};
    }
    if (removeError != ERROR_SUCCESS)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(removeError), source));
    }
    return {};
}

std::expected<void, FileOpError> moveFile(const QString& source, const QString& target, const ProgressFunction& progress,
                                          const StreamedCopyOptions& options)
{
    const QString sourcePath = toWin32Path(source);
    const QString targetPath = toWin32Path(target);

    // The conflict policy has already picked this target: Overwrite must
    // actually replace an existing file (MoveFileEx fails otherwise), while
    // Skip/Newer/Older/AutoRename never pass an existing target here. Never
    // use MOVEFILE_COPY_ALLOWED: the Win32 copy+delete would lose the source
    // semantics (no cancellation, non-atomic target replace).
    if (MoveFileExW(reinterpret_cast<LPCWSTR>(sourcePath.utf16()),
                    reinterpret_cast<LPCWSTR>(targetPath.utf16()), MOVEFILE_REPLACE_EXISTING)
        != 0)
    {
        return {};
    }
    const DWORD error = GetLastError();
    if (error != ERROR_NOT_SAME_DEVICE)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(error), source));
    }

    const DWORD sourceAttributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(sourcePath.utf16()));
    if (sourceAttributes == INVALID_FILE_ATTRIBUTES)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), source));
    }
    if ((sourceAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
    {
        // Cross-volume directory moves are not handled here; the caller falls
        // back to copyTree + source delete (which keeps the source on error).
        return std::unexpected(makeFileOpError(ERROR_NOT_SAME_DEVICE, source));
    }
    return moveFileCrossVolume(source, target, progress, options);
}

std::expected<void, FileOpError> moveFile(const QString& source, const QString& target, const ProgressFunction& progress)
{
    // Ordinary moves do not journal and use the plain CopyFile2 pipeline for
    // the cross-volume fallback.
    return moveFile(source, target, progress, StreamedCopyOptions{0, false, false});
}

std::expected<void, FileOpError> deletePath(const QString& path, const ProgressFunction& progress)
{
    std::uint64_t deleted = 0;
    return deleteRecursive(path, progress, deleted);
}

std::expected<void, FileOpError> recyclePaths(const QStringList& paths)
{
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool comInitialized = SUCCEEDED(comResult);
    const auto uninitialize = [comInitialized] {
        if (comInitialized)
        {
            CoUninitialize();
        }
    };

    Microsoft::WRL::ComPtr<IFileOperation> operation;
    HRESULT result = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&operation));
    if (FAILED(result))
    {
        uninitialize();
        return std::unexpected(makeFileOpError(result, {}));
    }

    result = operation->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI);
    if (SUCCEEDED(result))
    {
        for (const QString& path : paths)
        {
            // Shell parsing names want native separators; our paths use '/'.
            // (No toWin32Path here: a \\?\ prefix is not a valid parsing name.)
            const QString nativePath = QDir::toNativeSeparators(path);
            Microsoft::WRL::ComPtr<IShellItem> item;
            result = SHCreateItemFromParsingName(
                reinterpret_cast<LPCWSTR>(nativePath.utf16()), nullptr, IID_PPV_ARGS(&item));
            if (FAILED(result))
            {
                break;
            }
            result = operation->DeleteItem(item.Get(), nullptr);
            if (FAILED(result))
            {
                break;
            }
        }
    }
    if (SUCCEEDED(result))
    {
        result = operation->PerformOperations();
    }

    BOOL aborted = FALSE;
    if (SUCCEEDED(result))
    {
        operation->GetAnyOperationsAborted(&aborted);
    }

    uninitialize();

    if (FAILED(result))
    {
        return std::unexpected(makeFileOpError(result, {}));
    }
    if (aborted != FALSE)
    {
        return std::unexpected(FileOpError{ERROR_REQUEST_ABORTED, QStringLiteral("Recycle was aborted")});
    }
    return {};
}

std::expected<std::vector<DataStream>, FileOpError> listAlternateStreams(const QString& path)
{
    const QString win32Path = toWin32Path(path);
    WIN32_FIND_STREAM_DATA data{};
    HANDLE handle = FindFirstStreamW(reinterpret_cast<LPCWSTR>(win32Path.utf16()), FindStreamInfoStandard, &data, 0);
    if (handle == INVALID_HANDLE_VALUE)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
    }

    std::vector<DataStream> streams;
    do
    {
        streams.push_back(DataStream{QString::fromWCharArray(data.cStreamName),
                                     static_cast<std::uint64_t>(data.StreamSize.QuadPart)});
    } while (FindNextStreamW(handle, &data) != FALSE);
    FindClose(handle);
    return streams;
}

std::expected<void, FileOpError> wipeFile(const QString& path, const ProgressFunction& progress)
{
    const QString win32Path = toWin32Path(path);

    struct HandleGuard
    {
        HANDLE handle = INVALID_HANDLE_VALUE;
        ~HandleGuard()
        {
            if (handle != INVALID_HANDLE_VALUE)
            {
                CloseHandle(handle);
            }
        }
    } guard{CreateFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16()),
                       GENERIC_WRITE | GENERIC_READ,
                       FILE_SHARE_READ,
                       nullptr,
                       OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL,
                       nullptr)};
    if (guard.handle == INVALID_HANDLE_VALUE)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
    }

    LARGE_INTEGER size{};
    if (GetFileSizeEx(guard.handle, &size) == 0)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
    }

    const std::vector<char> zeros(1024 * 1024, 0);
    std::uint64_t written = 0;
    const auto total = static_cast<std::uint64_t>(size.QuadPart);
    while (written < total)
    {
        const DWORD chunk = static_cast<DWORD>(std::min<std::uint64_t>(zeros.size(), total - written));
        DWORD writtenNow = 0;
        if (WriteFile(guard.handle, zeros.data(), chunk, &writtenNow, nullptr) == 0 || writtenNow == 0)
        {
            return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
        }
        written += writtenNow;
        if (progress && !progress(written, total))
        {
            return std::unexpected(FileOpError{ERROR_REQUEST_ABORTED, QStringLiteral("Wipe cancelled")});
        }
    }
    if (FlushFileBuffers(guard.handle) == 0)
    {
        // Without a successful flush the overwrite is not guaranteed to
        // reach the disk, so the file is left in place and the error is
        // reported instead of deleting it.
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
    }
    CloseHandle(guard.handle);
    guard.handle = INVALID_HANDLE_VALUE;

    if (SetFileAttributesW(reinterpret_cast<LPCWSTR>(win32Path.utf16()), FILE_ATTRIBUTE_NORMAL) == 0)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
    }
    if (DeleteFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16())) == 0)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
    }
    return {};
}

std::expected<PathAttributes, FileOpError> getPathAttributes(const QString& path)
{
    const QString win32Path = toWin32Path(path);
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (GetFileAttributesExW(reinterpret_cast<LPCWSTR>(win32Path.utf16()), GetFileExInfoStandard, &data) == 0)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
    }

    PathAttributes result;
    result.attributes = data.dwFileAttributes;
    // Fallback times from GetFileAttributesExW; CreateFileW+GetFileTime below
    // is authoritative when the handle can be opened.
    result.times.created = fileTimeToDateTime(fileTimeToTicks(data.ftCreationTime));
    result.times.modified = fileTimeToDateTime(fileTimeToTicks(data.ftLastWriteTime));
    result.times.accessed = fileTimeToDateTime(fileTimeToTicks(data.ftLastAccessTime));

    HandleGuard guard;
    guard.handle = CreateFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16()),
                               FILE_READ_ATTRIBUTES,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr,
                               OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS,
                               nullptr);
    if (guard.handle != INVALID_HANDLE_VALUE)
    {
        FILETIME created{};
        FILETIME accessed{};
        FILETIME modified{};
        if (GetFileTime(guard.handle, &created, &accessed, &modified) != 0)
        {
            result.times.created = fileTimeToDateTime(fileTimeToTicks(created));
            result.times.modified = fileTimeToDateTime(fileTimeToTicks(modified));
            result.times.accessed = fileTimeToDateTime(fileTimeToTicks(accessed));
        }
    }
    return result;
}

std::expected<void, FileOpError> setFileAttributes(const QString& path, std::uint32_t setMask, std::uint32_t clearMask)
{
    const auto current = getPathAttributes(path);
    if (!current)
    {
        return std::unexpected(current.error());
    }
    const std::uint32_t currentAttributes = current->attributes;
    std::uint32_t updated = (currentAttributes | setMask) & ~clearMask;
    // Directory / reparse-point bits describe the object itself; never let
    // the masks move them. FILE_ATTRIBUTE_NORMAL is only valid on its own.
    constexpr std::uint32_t preserved = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT;
    updated = (updated & ~preserved) | (currentAttributes & preserved);
    if (updated != FILE_ATTRIBUTE_NORMAL && (updated & ~static_cast<std::uint32_t>(FILE_ATTRIBUTE_NORMAL)) != 0)
    {
        updated &= ~static_cast<std::uint32_t>(FILE_ATTRIBUTE_NORMAL);
    }

    const QString win32Path = toWin32Path(path);
    if (SetFileAttributesW(reinterpret_cast<LPCWSTR>(win32Path.utf16()), updated) == 0)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
    }
    return {};
}

std::expected<void, FileOpError> setFileTimes(const QString& path, const FileTimesSpec& times)
{
    const QString win32Path = toWin32Path(path);
    HandleGuard guard;
    guard.handle = CreateFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16()),
                               FILE_WRITE_ATTRIBUTES,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr,
                               OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS,
                               nullptr);
    if (guard.handle == INVALID_HANDLE_VALUE)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
    }

    FILETIME created{};
    FILETIME accessed{};
    FILETIME modified{};
    if (GetFileTime(guard.handle, &created, &accessed, &modified) == 0)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
    }
    // Untouched fields keep their exact raw ticks read above.
    if (times.created.has_value())
    {
        created = ticksToFileTime(dateTimeToFileTime(*times.created));
    }
    if (times.modified.has_value())
    {
        modified = ticksToFileTime(dateTimeToFileTime(*times.modified));
    }
    if (times.accessed.has_value())
    {
        accessed = ticksToFileTime(dateTimeToFileTime(*times.accessed));
    }

    if (SetFileTime(guard.handle, &created, &accessed, &modified) == 0)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
    }
    return {};
}

bool isTransientError(unsigned long code)
{
    switch (code)
    {
    case ERROR_NOT_READY: // 21
    case ERROR_SHARING_VIOLATION: // 32
    case ERROR_LOCK_VIOLATION: // 33
    case ERROR_BAD_NETPATH: // 53
    case ERROR_NETWORK_BUSY: // 59
    case ERROR_NETNAME_DELETED: // 64
    case ERROR_NETWORK_ACCESS_DENIED: // 65
    case ERROR_BROKEN_PIPE: // 109
    case ERROR_DEVICE_NOT_CONNECTED: // 1167
        return true;
    default:
        // Deliberately not transient: ERROR_ACCESS_DENIED (5), ERROR_DISK_FULL
        // (112), ERROR_CANCELLED (1223) and every other code.
        return false;
    }
}

// Recycle Bin enumeration method: shell property store. Each item in the
// Recycle Bin shell folder is bound to an IShellItem/IShellItem2 (fallback:
// IPropertyStore, then IShellFolder2::GetDetailsEx) and the displaced
// property set (PSGUID_DISPLACED / PID_DISPLACED_FROM + PID_DISPLACED_DATE,
// see the key constants above) yields the original folder and deletion date;
// the original file name is the item's normal display name. This is the
// documented shell approach (Raymond Chen, "How can I get information
// about the items in the Recycle Bin?") and is verified by tst_fcwin on a
// real session. The $I* sidecar is only a fallback for the original path
// (and date) when the shell properties yield neither: it cannot produce
// parsing names without the shell (those still come from the shell item),
// is parsed strictly (see readRecycleBinInfoFile), and when it also fails
// the listing returns an explicit error instead of an item whose
// originalPath silently degrades to a bare leaf name or ".".
std::expected<QVector<RecycledItem>, FileOpError> listRecycleBinItems()
{
    ComApartment com;
    if (!com.usable())
    {
        return std::unexpected(makeFileOpError(com.result(), {}));
    }

    PIDLIST_ABSOLUTE folderPidl = nullptr;
    HRESULT result = SHGetKnownFolderIDList(FOLDERID_RecycleBinFolder, 0, nullptr, &folderPidl);
    if (FAILED(result) || folderPidl == nullptr)
    {
        return std::unexpected(makeFileOpError(result, {}));
    }
    Microsoft::WRL::ComPtr<IShellFolder> folder;
    result = SHBindToObject(nullptr, folderPidl, nullptr, IID_PPV_ARGS(&folder));
    CoTaskMemFree(folderPidl);
    if (FAILED(result) || folder == nullptr)
    {
        return std::unexpected(makeFileOpError(result, {}));
    }

    Microsoft::WRL::ComPtr<IEnumIDList> enumerator;
    result = folder->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &enumerator);
    if (FAILED(result) || enumerator == nullptr)
    {
        return std::unexpected(makeFileOpError(result, {}));
    }

    Microsoft::WRL::ComPtr<IShellFolder2> folder2;
    folder.As(&folder2);

    QVector<RecycledItem> items;
    PITEMID_CHILD child = nullptr;
    ULONG fetched = 0;
    while (enumerator->Next(1, &child, &fetched) == S_OK && fetched == 1 && child != nullptr)
    {
        RecycledItem item;
        item.parsingName = displayNameOf(folder.Get(), child, SHGDN_FORPARSING);

        Microsoft::WRL::ComPtr<IShellItem> shellItem;
        folder->BindToObject(child, nullptr, IID_PPV_ARGS(&shellItem));
        if (item.parsingName.isEmpty() && shellItem != nullptr)
        {
            item.parsingName = shellItemDisplayName(shellItem.Get(), SIGDN_DESKTOPABSOLUTEPARSING);
        }
        QString itemFilesystemPath;
        if (shellItem != nullptr)
        {
            itemFilesystemPath =
                QDir::fromNativeSeparators(shellItemDisplayName(shellItem.Get(), SIGDN_FILESYSPATH));
            if (!itemFilesystemPath.isEmpty())
            {
                const QFileInfo dataInfo(itemFilesystemPath);
                if (dataInfo.exists())
                {
                    item.isDirectory = dataInfo.isDir();
                    item.size = item.isDirectory
                                    ? 0
                                    : static_cast<std::uint64_t>(std::max<qint64>(0, dataInfo.size()));
                }
            }
        }

        Microsoft::WRL::ComPtr<IShellItem2> shellItem2;
        Microsoft::WRL::ComPtr<IPropertyStore> propertyStore;
        if (shellItem != nullptr)
        {
            shellItem.As(&shellItem2);
            // GetPropertyStore lives on IShellItem2 (not IShellItem).
            if (shellItem2 != nullptr &&
                FAILED(shellItem2->GetPropertyStore(GPS_DEFAULT, IID_PPV_ARGS(&propertyStore))))
            {
                propertyStore = nullptr;
            }
        }
        if (propertyStore == nullptr)
        {
            folder->BindToObject(child, nullptr, IID_PPV_ARGS(&propertyStore));
        }

        // Tries IShellItem2::GetProperty, then IPropertyStore::GetValue
        // (both PROPVARIANT), then IShellFolder2::GetDetailsEx (VARIANT).
        const auto readStringProperty = [&](const PROPERTYKEY& key, QString& out) -> bool {
            {
                PropVariantGuard value;
                if (shellItem2 != nullptr && SUCCEEDED(shellItem2->GetProperty(key, &value.value)) &&
                    value.value.vt != VT_EMPTY && propVariantToString(value.value, out))
                {
                    return true;
                }
            }
            {
                PropVariantGuard value;
                if (propertyStore != nullptr && SUCCEEDED(propertyStore->GetValue(key, &value.value)) &&
                    value.value.vt != VT_EMPTY && propVariantToString(value.value, out))
                {
                    return true;
                }
            }
            if (folder2 != nullptr)
            {
                VARIANT value;
                VariantInit(&value);
                const bool ok = SUCCEEDED(folder2->GetDetailsEx(child, &key, &value)) && value.vt != VT_EMPTY &&
                                comVariantToString(value, out);
                VariantClear(&value);
                return ok;
            }
            return false;
        };

        const auto readDateProperty = [&](const PROPERTYKEY& key, QDateTime& out) -> bool {
            {
                PropVariantGuard value;
                if (shellItem2 != nullptr && SUCCEEDED(shellItem2->GetProperty(key, &value.value)) &&
                    value.value.vt != VT_EMPTY && propVariantToDateTime(value.value, out))
                {
                    return true;
                }
            }
            {
                PropVariantGuard value;
                if (propertyStore != nullptr && SUCCEEDED(propertyStore->GetValue(key, &value.value)) &&
                    value.value.vt != VT_EMPTY && propVariantToDateTime(value.value, out))
                {
                    return true;
                }
            }
            if (folder2 != nullptr)
            {
                VARIANT value;
                VariantInit(&value);
                const bool ok = SUCCEEDED(folder2->GetDetailsEx(child, &key, &value)) && value.vt != VT_EMPTY &&
                                comVariantToDateTime(value, out);
                VariantClear(&value);
                return ok;
            }
            return false;
        };

        QString originalFolder;
        (void)readStringProperty(kOriginalLocationKey, originalFolder);
        if (originalFolder.isEmpty())
        {
            (void)readStringProperty(kOriginalLocationAltKey, originalFolder);
        }
        if (!readDateProperty(kDateDeletedKey, item.dateDeleted))
        {
            (void)readDateProperty(kDateDeletedAltKey, item.dateDeleted);
        }

        // SHGDN_INFOLDER is the leaf name; SHGDN_NORMAL for a Recycle Bin
        // item is (observed) the full original path, so it is only a fallback
        // and is handled as a complete path below.
        QString itemName = displayNameOf(folder.Get(), child, SHGDN_INFOLDER);
        if ((itemName.isEmpty() || itemName.contains(QStringLiteral("::"))) && shellItem != nullptr)
        {
            itemName = shellItemDisplayName(shellItem.Get(), SIGDN_NORMALDISPLAY);
        }
        if (itemName.isEmpty() || itemName.contains(QStringLiteral("::")))
        {
            itemName = displayNameOf(folder.Get(), child, SHGDN_NORMAL);
        }

        QString originalPath;
        const QString itemNameNative = QDir::fromNativeSeparators(itemName);
        const bool nameIsAbsolute = QFileInfo(itemNameNative).isAbsolute();
        if (nameIsAbsolute)
        {
            originalPath = itemNameNative;
        }
        else if (!originalFolder.isEmpty() && !itemName.isEmpty() && !originalFolder.endsWith(itemName))
        {
            const QChar last = originalFolder.back();
            originalPath = (last == u'\\' || last == u'/') ? originalFolder + itemName
                                                           : originalFolder + u'\\' + itemName;
        }
        else if (!originalFolder.isEmpty())
        {
            originalPath = originalFolder;
        }
        else
        {
            originalPath = itemName;
        }
        item.originalPath = QDir::cleanPath(QDir::fromNativeSeparators(originalPath));

        // Neither the displaced-from property nor an absolute display name
        // gave an original path: the value above is at best a bare leaf
        // name (QDir::cleanPath("") is "."). Try the item's $I* sidecar,
        // located next to the $R* data file behind SIGDN_FILESYSPATH;
        // if that also fails, report an explicit error rather than
        // inventing a path (restore would otherwise aim at a bogus place).
        bool resolvedByInfoFile = false;
        if (originalFolder.isEmpty() && !nameIsAbsolute && shellItem != nullptr)
        {
            const QString filesystemPath = itemFilesystemPath;
            const qsizetype slash = filesystemPath.lastIndexOf(u'/');
            const QString leaf = slash >= 0 ? filesystemPath.mid(slash + 1) : filesystemPath;
            const QString parentPath = slash >= 0 ? filesystemPath.left(slash) : QString{};
            if (slash > 0 && leaf.startsWith(QStringLiteral("$R"), Qt::CaseInsensitive)
                && parentPath.contains(QStringLiteral("$Recycle.Bin"), Qt::CaseInsensitive))
            {
                const QString infoPath = parentPath + u'/' + QStringLiteral("$I") + leaf.mid(2);
                QString infoOriginalPath;
                resolvedByInfoFile = readRecycleBinInfoFile(infoPath, infoOriginalPath, item.dateDeleted);
                if (resolvedByInfoFile)
                {
                    item.originalPath = infoOriginalPath;
                }
            }
        }
        if (originalFolder.isEmpty() && !nameIsAbsolute && !resolvedByInfoFile)
        {
            CoTaskMemFree(child);
            child = nullptr;
            return std::unexpected(FileOpError{
                ERROR_INVALID_DATA,
                (!item.parsingName.isEmpty() ? item.parsingName : itemName)
                    + QStringLiteral(": original path unavailable for recycle bin item")});
        }

        items.push_back(std::move(item));
        CoTaskMemFree(child);
        child = nullptr;
        fetched = 0;
    }
    return items;
}

std::expected<void, FileOpError> restoreRecycledItems(const QStringList& parsingNames)
{
    // Build parsingName -> originalPath from a fresh listing (plain structs,
    // so the COM apartment used by the listing can be torn down first).
    const auto listed = listRecycleBinItems();
    if (!listed)
    {
        return std::unexpected(listed.error());
    }
    std::vector<std::pair<QString, QString>> originalByParsing;
    originalByParsing.reserve(static_cast<std::size_t>(listed->size()));
    for (const RecycledItem& item : *listed)
    {
        originalByParsing.emplace_back(item.parsingName, item.originalPath);
    }

    ComApartment com;
    if (!com.usable())
    {
        return std::unexpected(makeFileOpError(com.result(), {}));
    }

    Microsoft::WRL::ComPtr<IFileOperation> operation;
    HRESULT result = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&operation));
    if (FAILED(result) || operation == nullptr)
    {
        return std::unexpected(makeFileOpError(result, {}));
    }
    // SILENT (contrary to the tentative "NO SILENT maybe" in the spec) keeps
    // the operation unattended: no progress dialog can strand a guiless or
    // background caller. Conflicts/confirmations are already suppressed.
    result = operation->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI);
    if (FAILED(result))
    {
        return std::unexpected(makeFileOpError(result, {}));
    }

    std::optional<FileOpError> firstError;
    bool anyQueued = false;
    const auto noteError = [&firstError](FileOpError error) {
        if (!firstError.has_value())
        {
            firstError = std::move(error);
        }
    };

    for (const QString& parsingName : parsingNames)
    {
        QString originalPath;
        for (const auto& entry : originalByParsing)
        {
            if (entry.first == parsingName)
            {
                originalPath = entry.second;
                break;
            }
        }
        if (originalPath.isEmpty())
        {
            noteError(FileOpError{ERROR_FILE_NOT_FOUND,
                                  parsingName + QStringLiteral(": recycle bin item not found")});
            continue;
        }
        const QString destination = parentDirectory(originalPath);
        if (destination.isEmpty())
        {
            noteError(FileOpError{ERROR_INVALID_PARAMETER,
                                  parsingName + QStringLiteral(": no original parent directory")});
            continue;
        }

        PIDLIST_ABSOLUTE sourcePidl = nullptr;
        result = SHParseDisplayName(reinterpret_cast<PCWSTR>(parsingName.utf16()), nullptr, &sourcePidl, 0, nullptr);
        if (FAILED(result) || sourcePidl == nullptr)
        {
            noteError(makeFileOpError(result, parsingName));
            continue;
        }
        Microsoft::WRL::ComPtr<IShellItem> sourceItem;
        result = SHCreateItemFromIDList(sourcePidl, IID_PPV_ARGS(&sourceItem));
        CoTaskMemFree(sourcePidl);
        if (FAILED(result) || sourceItem == nullptr)
        {
            noteError(makeFileOpError(result, parsingName));
            continue;
        }

        const QString destinationNative = QDir::toNativeSeparators(destination);
        Microsoft::WRL::ComPtr<IShellItem> destinationItem;
        result = SHCreateItemFromParsingName(reinterpret_cast<LPCWSTR>(destinationNative.utf16()),
                                             nullptr,
                                             IID_PPV_ARGS(&destinationItem));
        if (FAILED(result) || destinationItem == nullptr)
        {
            noteError(makeFileOpError(result, destination));
            continue;
        }

        result = operation->MoveItem(sourceItem.Get(), destinationItem.Get(), nullptr, nullptr);
        if (FAILED(result))
        {
            noteError(makeFileOpError(result, parsingName));
            continue;
        }
        anyQueued = true;
    }

    BOOL aborted = FALSE;
    if (anyQueued)
    {
        // Perform even if some items failed to queue: those already queued
        // must still be attempted (firstError is returned afterwards).
        result = operation->PerformOperations();
    }
    else
    {
        result = S_OK;
    }
    if (SUCCEEDED(result))
    {
        operation->GetAnyOperationsAborted(&aborted);
    }

    if (FAILED(result))
    {
        noteError(makeFileOpError(result, {}));
    }
    if (firstError.has_value())
    {
        return std::unexpected(*firstError);
    }
    if (aborted != FALSE)
    {
        return std::unexpected(FileOpError{ERROR_REQUEST_ABORTED, QStringLiteral("Restore was aborted")});
    }
    return {};
}

std::expected<void, FileOpError> emptyRecycleBin()
{
    const HRESULT result = SHEmptyRecycleBinW(nullptr, nullptr,
                                             SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
    if (FAILED(result))
    {
        return std::unexpected(makeFileOpError(result, {}));
    }
    return {};
}

} // namespace fc::win
