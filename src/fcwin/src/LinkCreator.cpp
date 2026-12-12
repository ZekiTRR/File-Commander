#include "fcwin/LinkCreator.h"

#include "fccore/PathUtils.h"

#include <QDir>
#include <QFileInfo>

#include <array>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include <windows.h>
#include <winioctl.h>

namespace fc::win {
namespace {

struct HandleDeleter
{
    void operator()(void* handle) const noexcept
    {
        if (handle != INVALID_HANDLE_VALUE && handle != nullptr)
        {
            CloseHandle(handle);
        }
    }
};

using FileHandle = std::unique_ptr<void, HandleDeleter>;

// Same FormatMessage pattern as FileSecurityInfo.cpp.
QString formatWin32Error(DWORD code)
{
    std::array<wchar_t, 512> buffer{};
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                        nullptr,
                                        code,
                                        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                        buffer.data(),
                                        static_cast<DWORD>(buffer.size()),
                                        nullptr);
    if (length > 0)
    {
        return QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(length)).trimmed();
    }
    return QStringLiteral("error 0x%1").arg(code, 8, 16, QLatin1Char('0'));
}

std::expected<void, QString> win32Failure(const QString& path, DWORD code)
{
    return std::unexpected(path + QStringLiteral(": ") + formatWin32Error(code));
}

struct JunctionNames
{
    QString substitute; // "\??\C:\dir" or "\??\UNC\server\share\dir"
    QString print;      // plain target ("C:\dir" / "\\server\share\dir")
};

// Normalizes a junction target to an absolute native-separator path and
// derives the NT substitute/print names. An existing "\\?\" / "\??\"
// prefix (including the UNC forms) is stripped first.
JunctionNames junctionNamesFor(const QString& targetDirectory)
{
    QString native = QDir::toNativeSeparators(targetDirectory.trimmed());
    if (native.startsWith(QStringLiteral("\\\\?\\UNC\\"), Qt::CaseInsensitive))
    {
        native = QStringLiteral("\\\\") + native.mid(8);
    }
    else if (native.startsWith(QStringLiteral("\\\\?\\"), Qt::CaseInsensitive))
    {
        native = native.mid(4);
    }
    else if (native.startsWith(QStringLiteral("\\??\\UNC\\"), Qt::CaseInsensitive))
    {
        native = QStringLiteral("\\\\") + native.mid(8);
    }
    else if (native.startsWith(QStringLiteral("\\??\\"), Qt::CaseInsensitive))
    {
        native = native.mid(4);
    }

    native = QDir::toNativeSeparators(QDir::cleanPath(native));
    if (!QFileInfo(native).isAbsolute())
    {
        native = QDir::toNativeSeparators(QFileInfo(native).absoluteFilePath());
    }
    native = QDir::toNativeSeparators(QDir::cleanPath(native));

    JunctionNames names;
    names.print = native;
    if (native.startsWith(QStringLiteral("\\\\")))
    {
        names.substitute = QStringLiteral("\\??\\UNC\\") + native.mid(2);
    }
    else
    {
        names.substitute = QStringLiteral("\\??\\") + native;
    }
    return names;
}

} // namespace

std::expected<void, QString> createSymlink(const QString& linkPath, const QString& targetPath, bool directory)
{
    if (linkPath.isEmpty())
    {
        return std::unexpected(QStringLiteral("link path is empty"));
    }
    if (targetPath.isEmpty())
    {
        return std::unexpected(QStringLiteral("target path is empty"));
    }

    const QString linkWin32 = toWin32Path(linkPath);
    // Stored target: separators only, no "\\?\" prefix (that would corrupt
    // relative targets) and no absolutizing.
    const QString targetWin32 = QDir::toNativeSeparators(targetPath);

    DWORD flags = directory ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0;
#ifdef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
    flags |= SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
#endif
    if (CreateSymbolicLinkW(reinterpret_cast<LPCWSTR>(linkWin32.utf16()),
                            reinterpret_cast<LPCWSTR>(targetWin32.utf16()),
                            flags) == 0)
    {
        return win32Failure(linkPath, GetLastError());
    }
    return {};
}

std::expected<void, QString> createJunction(const QString& linkPath, const QString& targetDirectory)
{
    if (linkPath.isEmpty())
    {
        return std::unexpected(QStringLiteral("link path is empty"));
    }
    if (targetDirectory.isEmpty())
    {
        return std::unexpected(QStringLiteral("target path is empty"));
    }

    const QString linkWin32 = toWin32Path(linkPath);
    const LPCWSTR wideLink = reinterpret_cast<LPCWSTR>(linkWin32.utf16());

    bool createdDirectory = false;
    if (CreateDirectoryW(wideLink, nullptr) == 0)
    {
        const DWORD code = GetLastError();
        if (code != ERROR_ALREADY_EXISTS)
        {
            return win32Failure(linkPath, code);
        }
        // Pre-existing (empty) directory: FSCTL_SET_REPARSE_POINT below
        // fails cleanly if it is not usable as a junction point.
    }
    else
    {
        createdDirectory = true;
    }

    QString error;
    {
        const HANDLE rawHandle = CreateFileW(wideLink,
                                             GENERIC_WRITE,
                                             0,
                                             nullptr,
                                             OPEN_EXISTING,
                                             FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                                             nullptr);
        FileHandle handle;
        DWORD openError = ERROR_SUCCESS;
        if (rawHandle != INVALID_HANDLE_VALUE)
        {
            handle.reset(rawHandle);
        }
        else
        {
            openError = GetLastError();
        }

        if (handle == nullptr)
        {
            error = linkPath + QStringLiteral(": ") + formatWin32Error(openError);
        }
        else
        {
            const JunctionNames names = junctionNamesFor(targetDirectory);
            const std::size_t substituteBytes =
                static_cast<std::size_t>(names.substitute.size()) * sizeof(wchar_t);
            const std::size_t printBytes = static_cast<std::size_t>(names.print.size()) * sizeof(wchar_t);
            constexpr std::size_t pathBufferOffset = 16; // REPARSE_DATA_BUFFER header (see below)
            const std::size_t printOffset = pathBufferOffset + substituteBytes + sizeof(wchar_t);
            const std::size_t totalSize = printOffset + printBytes + sizeof(wchar_t);

            if (substituteBytes > 0xFFFF || printBytes > 0xFFFF || printOffset > 0xFFFF)
            {
                error = targetDirectory + QStringLiteral(": target path is too long for a junction");
            }
            else
            {
                // REPARSE_DATA_BUFFER for a mount point, built by offset
                // (the struct is not declared by the user-mode headers;
                // same layout FileSecurityInfo.cpp parses on read):
                // ReparseTag(4) + ReparseDataLength(2) + Reserved(2), then
                // SubstituteNameOffset/Length(2+2) + PrintNameOffset/
                // Length(2+2); PathBuffer (NUL-separated wide strings)
                // starts at byte 16.
                std::vector<BYTE> buffer(totalSize, 0);
                const auto putBytes = [&buffer](const auto& value, std::size_t offset) {
                    std::memcpy(buffer.data() + offset, &value, sizeof(value));
                };
                const DWORD tag = static_cast<DWORD>(IO_REPARSE_TAG_MOUNT_POINT);
                putBytes(tag, 0);
                putBytes(static_cast<WORD>(totalSize - 8), 4); // from SubstituteNameOffset to the end
                putBytes(static_cast<WORD>(0), 6);             // Reserved
                putBytes(static_cast<WORD>(0), 8);             // SubstituteNameOffset
                putBytes(static_cast<WORD>(substituteBytes), 10);
                putBytes(static_cast<WORD>(substituteBytes + sizeof(wchar_t)), 12); // PrintNameOffset
                putBytes(static_cast<WORD>(printBytes), 14);
                std::memcpy(buffer.data() + pathBufferOffset, names.substitute.utf16(), substituteBytes);
                std::memcpy(buffer.data() + printOffset, names.print.utf16(), printBytes);
                // Trailing NULs after both names come from the zero-filled buffer.

                DWORD bytesReturned = 0;
                if (DeviceIoControl(handle.get(),
                                    FSCTL_SET_REPARSE_POINT,
                                    buffer.data(),
                                    static_cast<DWORD>(buffer.size()),
                                    nullptr,
                                    0,
                                    &bytesReturned,
                                    nullptr) == 0)
                {
                    const DWORD code = GetLastError();
                    error = linkPath + QStringLiteral(": ") + formatWin32Error(code);
                }
            }
        }
    } // handle closed here, before any cleanup removal below

    if (!error.isEmpty())
    {
        if (createdDirectory)
        {
            RemoveDirectoryW(wideLink);
        }
        return std::unexpected(std::move(error));
    }
    return {};
}

std::expected<void, QString> createHardLink(const QString& linkPath, const QString& targetPath)
{
    if (linkPath.isEmpty())
    {
        return std::unexpected(QStringLiteral("link path is empty"));
    }
    if (targetPath.isEmpty())
    {
        return std::unexpected(QStringLiteral("target path is empty"));
    }

    const QString linkWin32 = toWin32Path(linkPath);
    const QString targetWin32 = toWin32Path(targetPath);
    // CreateHardLinkW(lpFileName, lpExistingFileName): the new link name
    // comes first, the existing file second (matching this API's order).
    if (CreateHardLinkW(reinterpret_cast<LPCWSTR>(linkWin32.utf16()),
                        reinterpret_cast<LPCWSTR>(targetWin32.utf16()),
                        nullptr) == 0)
    {
        return win32Failure(linkPath, GetLastError());
    }
    return {};
}

} // namespace fc::win
