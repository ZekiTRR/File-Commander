#include "fcwin/ShellShortcut.h"

#include "fccore/PathUtils.h"

#include <QDir>
#include <QFileInfo>

#include <array>
#include <vector>

#include <wrl/client.h>

#include <windows.h>
#include <objbase.h>
#include <shobjidl.h>

namespace fc::win {
namespace {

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

    [[nodiscard]] bool usable() const noexcept
    {
        return SUCCEEDED(m_result) || m_result == RPC_E_CHANGED_MODE;
    }

    [[nodiscard]] HRESULT result() const noexcept
    {
        return m_result;
    }

private:
    HRESULT m_result;
};

FileOpError makeShortcutError(HRESULT code, const QString& path)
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

} // namespace

std::expected<void, FileOpError> createShortcut(const QString& targetPath,
                                                const QString& linkPath,
                                                const ShortcutOptions& options)
{
    const QFileInfo linkInfo(linkPath);
    if (!QDir(linkInfo.absolutePath()).exists())
    {
        return std::unexpected(FileOpError{ERROR_PATH_NOT_FOUND,
                                           linkPath + QStringLiteral(": parent directory does not exist")});
    }

    ComApartment com;
    if (!com.usable())
    {
        return std::unexpected(makeShortcutError(com.result(), {}));
    }

    Microsoft::WRL::ComPtr<IShellLinkW> link;
    HRESULT result = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
    if (FAILED(result) || link == nullptr)
    {
        return std::unexpected(makeShortcutError(result, {}));
    }

    const QString targetWin32 = toWin32Path(targetPath);
    result = link->SetPath(reinterpret_cast<LPCWSTR>(targetWin32.utf16()));
    if (FAILED(result))
    {
        return std::unexpected(makeShortcutError(result, targetPath));
    }

    const QString workingDirectory = !options.workingDirectory.isEmpty()
                                         ? options.workingDirectory
                                         : QFileInfo(targetPath).absolutePath();
    const QString workingWin32 = toWin32Path(workingDirectory);
    result = link->SetWorkingDirectory(reinterpret_cast<LPCWSTR>(workingWin32.utf16()));
    if (FAILED(result))
    {
        return std::unexpected(makeShortcutError(result, workingDirectory));
    }

    if (!options.arguments.isEmpty())
    {
        result = link->SetArguments(reinterpret_cast<LPCWSTR>(options.arguments.utf16()));
        if (FAILED(result))
        {
            return std::unexpected(makeShortcutError(result, targetPath));
        }
    }
    if (!options.description.isEmpty())
    {
        result = link->SetDescription(reinterpret_cast<LPCWSTR>(options.description.utf16()));
        if (FAILED(result))
        {
            return std::unexpected(makeShortcutError(result, targetPath));
        }
    }
    if (!options.iconPath.isEmpty())
    {
        const QString iconWin32 = toWin32Path(options.iconPath);
        result = link->SetIconLocation(reinterpret_cast<LPCWSTR>(iconWin32.utf16()), options.iconIndex);
        if (FAILED(result))
        {
            return std::unexpected(makeShortcutError(result, options.iconPath));
        }
    }

    Microsoft::WRL::ComPtr<IPersistFile> persistFile;
    result = link.As(&persistFile);
    if (FAILED(result) || persistFile == nullptr)
    {
        return std::unexpected(makeShortcutError(result, {}));
    }

    const QString linkWin32 = toWin32Path(linkPath);
    result = persistFile->Save(reinterpret_cast<LPCWSTR>(linkWin32.utf16()), TRUE);
    if (FAILED(result))
    {
        return std::unexpected(makeShortcutError(result, linkPath));
    }
    return {};
}

std::expected<QString, FileOpError> resolveShortcut(const QString& linkPath)
{
    ComApartment com;
    if (!com.usable())
    {
        return std::unexpected(makeShortcutError(com.result(), {}));
    }

    Microsoft::WRL::ComPtr<IShellLinkW> link;
    HRESULT result = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
    if (FAILED(result) || link == nullptr)
    {
        return std::unexpected(makeShortcutError(result, {}));
    }

    Microsoft::WRL::ComPtr<IPersistFile> persistFile;
    result = link.As(&persistFile);
    if (FAILED(result) || persistFile == nullptr)
    {
        return std::unexpected(makeShortcutError(result, {}));
    }

    const QString linkWin32 = toWin32Path(linkPath);
    result = persistFile->Load(reinterpret_cast<LPCWSTR>(linkWin32.utf16()), STGM_READ);
    if (FAILED(result))
    {
        return std::unexpected(makeShortcutError(result, linkPath));
    }

    // Long target paths: a fixed MAX_PATH buffer would silently truncate.
    std::vector<wchar_t> buffer(32767, L'\0');
    result = link->GetPath(buffer.data(), static_cast<int>(buffer.size()), nullptr, 0);
    if (FAILED(result))
    {
        return std::unexpected(makeShortcutError(result, linkPath));
    }

    const qsizetype length = static_cast<qsizetype>(wcslen(buffer.data()));
    QString target = QString::fromWCharArray(buffer.data(), length);
    if (target.isEmpty())
    {
        return std::unexpected(FileOpError{ERROR_INVALID_DATA, linkPath + QStringLiteral(": empty target path")});
    }

    target = QDir::fromNativeSeparators(target);
    if (!QFileInfo(target).isAbsolute())
    {
        const QString linkDirectory = QFileInfo(linkPath).absolutePath();
        target = QDir::cleanPath(joinPath(linkDirectory, target));
        return QDir::fromNativeSeparators(target);
    }
    return QDir::cleanPath(target);
}

} // namespace fc::win
