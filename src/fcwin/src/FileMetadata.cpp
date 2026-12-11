#include "fcwin/FileMetadata.h"

#include "fccore/PathUtils.h"

#include <QByteArray>

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <winver.h>

namespace fc::win {
namespace {

// Frees the security descriptor returned by GetNamedSecurityInfoW.
struct SecurityDescriptorGuard
{
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    ~SecurityDescriptorGuard()
    {
        if (descriptor != nullptr)
        {
            LocalFree(descriptor);
        }
    }
    SecurityDescriptorGuard() = default;
    SecurityDescriptorGuard(const SecurityDescriptorGuard&) = delete;
    SecurityDescriptorGuard& operator=(const SecurityDescriptorGuard&) = delete;
};

std::optional<QString> computerName()
{
    std::array<wchar_t, 256> buffer{};
    DWORD size = static_cast<DWORD>(buffer.size());
    if (GetComputerNameW(buffer.data(), &size) == 0)
    {
        return std::nullopt;
    }
    return QString::fromWCharArray(buffer.data());
}

// --- BCrypt RAII (same pattern as Hash.cpp) ---

struct AlgorithmDeleter
{
    void operator()(void* handle) const noexcept
    {
        if (handle != nullptr)
        {
            BCryptCloseAlgorithmProvider(handle, 0);
        }
    }
};

using AlgorithmHandle = std::unique_ptr<void, AlgorithmDeleter>;

struct HashDeleter
{
    void operator()(void* handle) const noexcept
    {
        if (handle != nullptr)
        {
            BCryptDestroyHash(handle);
        }
    }
};

using HashHandle = std::unique_ptr<void, HashDeleter>;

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

} // namespace

std::optional<QString> fileOwner(const QString& path)
{
    if (path.isEmpty())
    {
        return std::nullopt;
    }
    const QString win32Path = toWin32Path(path);

    SecurityDescriptorGuard descriptor;
    PSID ownerSid = nullptr;
    const DWORD result = GetNamedSecurityInfoW(reinterpret_cast<LPCWSTR>(win32Path.utf16()),
                                               SE_FILE_OBJECT,
                                               OWNER_SECURITY_INFORMATION,
                                               &ownerSid,
                                               nullptr,
                                               nullptr,
                                               nullptr,
                                               &descriptor.descriptor);
    if (result != ERROR_SUCCESS || descriptor.descriptor == nullptr || ownerSid == nullptr)
    {
        return std::nullopt;
    }

    // ownerSid points into the security descriptor, so it stays valid until
    // the guard frees it at scope exit (after the LookupAccountSid calls).
    std::vector<wchar_t> name(256);
    std::vector<wchar_t> domain(256);
    DWORD nameLength = static_cast<DWORD>(name.size());
    DWORD domainLength = static_cast<DWORD>(domain.size());
    SID_NAME_USE use = SidTypeUnknown;
    BOOL ok = LookupAccountSidW(nullptr, ownerSid, name.data(), &nameLength, domain.data(), &domainLength, &use);
    if (ok == 0 && GetLastError() == ERROR_INSUFFICIENT_BUFFER)
    {
        // nameLength/domainLength now hold the required sizes (incl. NUL).
        name.assign(nameLength, L'\0');
        domain.assign(domainLength, L'\0');
        nameLength = static_cast<DWORD>(name.size());
        domainLength = static_cast<DWORD>(domain.size());
        ok = LookupAccountSidW(nullptr, ownerSid, name.data(), &nameLength, domain.data(), &domainLength, &use);
    }
    if (ok == 0)
    {
        return std::nullopt;
    }

    const QString user = QString::fromWCharArray(name.data());
    if (user.isEmpty())
    {
        return std::nullopt;
    }
    const QString domainName = QString::fromWCharArray(domain.data());
    if (domainName.isEmpty())
    {
        return user;
    }
    if (const std::optional<QString> computer = computerName();
        computer.has_value() && domainName.compare(*computer, Qt::CaseInsensitive) == 0)
    {
        return user;
    }
    return domainName + QLatin1Char('\\') + user;
}

std::optional<FileVersionMetadata> fileVersion(const QString& path)
{
    if (path.isEmpty())
    {
        return std::nullopt;
    }
    const QString win32Path = toWin32Path(path);
    const LPCWSTR widePath = reinterpret_cast<LPCWSTR>(win32Path.utf16());

    // Note: the size is the return value; the second parameter is a
    // reserved handle out-parameter (pass nullptr), not a size out-param.
    const DWORD versionSize = GetFileVersionInfoSizeW(widePath, nullptr);
    if (versionSize == 0)
    {
        return std::nullopt;
    }
    std::vector<BYTE> block(versionSize);
    if (GetFileVersionInfoW(widePath, 0, versionSize, block.data()) == 0)
    {
        return std::nullopt;
    }

    // First translation from \VarFileInfo\Translation picks the
    // language/codepage; fall back to en-US/Unicode if it is unavailable.
    WORD language = 0x0409;
    WORD codePage = 0x04B0;
    struct Translation
    {
        WORD language;
        WORD codePage;
    };
    LPVOID translation = nullptr;
    UINT translationLength = 0;
    if (VerQueryValueW(block.data(),
                       L"\\VarFileInfo\\Translation",
                       &translation,
                       &translationLength) != 0 &&
        translation != nullptr && translationLength >= sizeof(Translation))
    {
        const auto* const first = static_cast<const Translation*>(translation);
        if (first->language != 0 && first->codePage != 0)
        {
            language = first->language;
            codePage = first->codePage;
        }
    }

    const auto queryString = [&block, language, codePage](const wchar_t* keyName) -> QString {
        const QString subBlock =
            QStringLiteral("\\StringFileInfo\\%1%2\\")
                .arg(language, 4, 16, QLatin1Char('0'))
                .arg(codePage, 4, 16, QLatin1Char('0')) +
            QString::fromWCharArray(keyName);
        LPVOID valuePtr = nullptr;
        UINT valueLength = 0;
        if (VerQueryValueW(block.data(),
                           reinterpret_cast<LPCWSTR>(subBlock.utf16()),
                           &valuePtr,
                           &valueLength) == 0 ||
            valuePtr == nullptr || valueLength == 0)
        {
            return {};
        }
        const wchar_t* const text = static_cast<const wchar_t*>(valuePtr);
        // Value length is in characters and may include the terminating NUL.
        qsizetype count = static_cast<qsizetype>(valueLength);
        while (count > 0 && text[count - 1] == L'\0')
        {
            --count;
        }
        return QString::fromWCharArray(text, count);
    };

    FileVersionMetadata metadata;
    metadata.company = queryString(L"CompanyName");
    metadata.product = queryString(L"ProductName");
    metadata.description = queryString(L"FileDescription");
    metadata.version = queryString(L"FileVersion");
    metadata.originalFilename = queryString(L"OriginalFilename");
    return metadata;
}

std::optional<QString> fileSha256(const QString& path)
{
    if (path.isEmpty())
    {
        return std::nullopt;
    }
    const QString win32Path = toWin32Path(path);
    const HANDLE rawFile = CreateFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16()),
                                       GENERIC_READ,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       nullptr,
                                       OPEN_EXISTING,
                                       FILE_FLAG_SEQUENTIAL_SCAN,
                                       nullptr);
    if (rawFile == INVALID_HANDLE_VALUE)
    {
        return std::nullopt;
    }
    const FileHandle file(rawFile);

    BCRYPT_ALG_HANDLE rawAlgorithm = nullptr;
    NTSTATUS status = BCryptOpenAlgorithmProvider(&rawAlgorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (status < 0 || rawAlgorithm == nullptr)
    {
        return std::nullopt;
    }
    const AlgorithmHandle algorithm(rawAlgorithm);

    DWORD objectLength = 0;
    DWORD propertyLength = 0;
    status = BCryptGetProperty(algorithm.get(),
                               BCRYPT_OBJECT_LENGTH,
                               reinterpret_cast<PUCHAR>(&objectLength),
                               sizeof(objectLength),
                               &propertyLength,
                               0);
    if (status < 0)
    {
        return std::nullopt;
    }
    DWORD hashLength = 0;
    status = BCryptGetProperty(algorithm.get(),
                               BCRYPT_HASH_LENGTH,
                               reinterpret_cast<PUCHAR>(&hashLength),
                               sizeof(hashLength),
                               &propertyLength,
                               0);
    if (status < 0 || hashLength == 0)
    {
        return std::nullopt;
    }

    std::vector<unsigned char> hashObject(objectLength);
    BCRYPT_HASH_HANDLE rawHash = nullptr;
    status = BCryptCreateHash(algorithm.get(), &rawHash, hashObject.data(), objectLength, nullptr, 0, 0);
    if (status < 0 || rawHash == nullptr)
    {
        return std::nullopt;
    }
    const HashHandle hash(rawHash);

    std::vector<unsigned char> buffer(64 * 1024);
    for (;;)
    {
        DWORD read = 0;
        if (ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) == 0)
        {
            return std::nullopt;
        }
        if (read == 0)
        {
            break;
        }
        status = BCryptHashData(hash.get(), buffer.data(), read, 0);
        if (status < 0)
        {
            return std::nullopt;
        }
    }

    std::vector<unsigned char> digest(hashLength);
    status = BCryptFinishHash(hash.get(), digest.data(), hashLength, 0);
    if (status < 0)
    {
        return std::nullopt;
    }

    const QByteArray bytes(reinterpret_cast<const char*>(digest.data()), static_cast<qsizetype>(digest.size()));
    return QString::fromLatin1(bytes.toHex());
}

} // namespace fc::win
