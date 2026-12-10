#include "fcwin/FileOps.h"

#include "fccore/PathUtils.h"

#include <array>
#include <memory>
#include <vector>

#include <wrl/client.h>

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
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
    if (copyContext == nullptr || copyContext->progress == nullptr)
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

struct MoveContext
{
    const ProgressFunction* progress = nullptr;
};

DWORD CALLBACK moveProgressRoutine(LARGE_INTEGER totalFileSize,
                                   LARGE_INTEGER totalBytesTransferred,
                                   LARGE_INTEGER /*streamSize*/,
                                   LARGE_INTEGER /*streamBytesTransferred*/,
                                   DWORD /*streamNumber*/,
                                   DWORD /*callbackReason*/,
                                   HANDLE /*sourceFile*/,
                                   HANDLE /*destinationFile*/,
                                   LPVOID data)
{
    const auto* moveContext = static_cast<const MoveContext*>(data);
    if (moveContext == nullptr || moveContext->progress == nullptr)
    {
        return PROGRESS_CONTINUE;
    }
    const auto total = static_cast<std::uint64_t>(totalFileSize.QuadPart);
    const auto transferred = static_cast<std::uint64_t>(totalBytesTransferred.QuadPart);
    return (*moveContext->progress)(transferred, total) ? PROGRESS_CONTINUE : PROGRESS_CANCEL;
}

std::expected<void, FileOpError> deleteRecursive(const QString& path, const ProgressFunction& progress, std::uint64_t& deleted)
{
    const QString win32Path = toWin32Path(path);
    const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(win32Path.utf16()));
    if (attributes == INVALID_FILE_ATTRIBUTES)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
    }

    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
    {
        const auto size = [&path]() -> std::uint64_t {
            WIN32_FILE_ATTRIBUTE_DATA data{};
            return GetFileAttributesExW(reinterpret_cast<LPCWSTR>(toWin32Path(path).utf16()),
                                        GetFileExInfoStandard,
                                        &data) != 0
                       ? (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow
                       : 0;
        }();

        if (DeleteFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16())) == 0)
        {
            const DWORD error = GetLastError();
            if (error == ERROR_ACCESS_DENIED)
            {
                SetFileAttributesW(reinterpret_cast<LPCWSTR>(win32Path.utf16()), FILE_ATTRIBUTE_NORMAL);
                if (DeleteFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16())) != 0)
                {
                    deleted += size;
                    (void)progress(deleted, 0);
                    return {};
                }
            }
            return std::unexpected(makeFileOpError(static_cast<long>(error), path));
        }
        deleted += size;
        (void)progress(deleted, 0);
        return {};
    }

    {
        const QString pattern = win32Path + QStringLiteral("\\*");
        WIN32_FIND_DATAW data{};
        HANDLE handle = FindFirstFileW(reinterpret_cast<LPCWSTR>(pattern.utf16()), &data);
        if (handle != INVALID_HANDLE_VALUE)
        {
            do
            {
                if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0)
                {
                    continue;
                }
                const QString child = path + u'\\' + QString::fromWCharArray(data.cFileName);
                if (auto result = deleteRecursive(child, progress, deleted); !result)
                {
                    FindClose(handle);
                    return result;
                }
            } while (FindNextFileW(handle, &data) != 0);
            FindClose(handle);
        }
    }

    if (RemoveDirectoryW(reinterpret_cast<LPCWSTR>(win32Path.utf16())) == 0)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
    }
    return {};
}

} // namespace

std::expected<void, FileOpError> copyFile(const QString& source, const QString& target, const ProgressFunction& progress)
{
    const QString sourcePath = toWin32Path(source);
    const QString targetPath = toWin32Path(target);

    BOOL cancel = FALSE;
    CopyContext context{&progress};
    COPYFILE2_EXTENDED_PARAMETERS parameters{};
    parameters.dwSize = sizeof(parameters);
    parameters.pfCancel = &cancel;
    parameters.pProgressRoutine = &copyProgressRoutine;
    parameters.pvCallbackContext = &context;

    const HRESULT result = CopyFile2(reinterpret_cast<LPCWSTR>(sourcePath.utf16()),
                                     reinterpret_cast<LPCWSTR>(targetPath.utf16()),
                                     &parameters);
    if (SUCCEEDED(result))
    {
        return {};
    }
    return std::unexpected(makeFileOpError(result, source));
}

std::expected<void, FileOpError> moveFile(const QString& source, const QString& target, const ProgressFunction& progress)
{
    const QString sourcePath = toWin32Path(source);
    const QString targetPath = toWin32Path(target);

    MoveContext context{&progress};
    if (MoveFileWithProgressW(reinterpret_cast<LPCWSTR>(sourcePath.utf16()),
                              reinterpret_cast<LPCWSTR>(targetPath.utf16()),
                              &moveProgressRoutine,
                              &context,
                              MOVEFILE_COPY_ALLOWED) == 0)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), source));
    }
    return {};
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
            Microsoft::WRL::ComPtr<IShellItem> item;
            result = SHCreateItemFromParsingName(
                reinterpret_cast<LPCWSTR>(path.utf16()), nullptr, IID_PPV_ARGS(&item));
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
    FlushFileBuffers(guard.handle);
    CloseHandle(guard.handle);
    guard.handle = INVALID_HANDLE_VALUE;

    SetFileAttributesW(reinterpret_cast<LPCWSTR>(win32Path.utf16()), FILE_ATTRIBUTE_NORMAL);
    if (DeleteFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16())) == 0)
    {
        return std::unexpected(makeFileOpError(static_cast<long>(GetLastError()), path));
    }
    return {};
}

} // namespace fc::win
