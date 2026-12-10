#include "fcwin/Hash.h"

#include "fccore/PathUtils.h"

#include <QByteArray>

#include <array>
#include <memory>
#include <utility>
#include <vector>

#include <windows.h>
#include <bcrypt.h>

#pragma comment(lib, "bcrypt.lib")

namespace fc::win {
namespace {

constexpr DWORD chunkSize = 1024 * 1024;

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

HashError makeHashError(unsigned long code, const QString& path)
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
                          : QStringLiteral("error 0x%1").arg(code, 8, 16, QLatin1Char('0'));
    if (!path.isEmpty())
    {
        message = path + QStringLiteral(": ") + message;
    }
    return HashError{code, std::move(message)};
}

const wchar_t* algorithmId(const QString& algorithm) noexcept
{
    if (algorithm.compare(QStringLiteral("MD5"), Qt::CaseInsensitive) == 0)
    {
        return BCRYPT_MD5_ALGORITHM;
    }
    if (algorithm.compare(QStringLiteral("SHA1"), Qt::CaseInsensitive) == 0)
    {
        return BCRYPT_SHA1_ALGORITHM;
    }
    if (algorithm.compare(QStringLiteral("SHA256"), Qt::CaseInsensitive) == 0)
    {
        return BCRYPT_SHA256_ALGORITHM;
    }
    if (algorithm.compare(QStringLiteral("SHA512"), Qt::CaseInsensitive) == 0)
    {
        return BCRYPT_SHA512_ALGORITHM;
    }
    return nullptr;
}

} // namespace

std::expected<QString, HashError> hashFile(const QString& path, const QString& algorithm)
{
    const wchar_t* const algorithmName = algorithmId(algorithm);
    if (algorithmName == nullptr)
    {
        return std::unexpected(
            HashError{0, QStringLiteral("Unsupported hash algorithm: %1").arg(algorithm)});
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
        return std::unexpected(makeHashError(GetLastError(), path));
    }
    const FileHandle file(rawFile);

    BCRYPT_ALG_HANDLE rawAlgorithm = nullptr;
    NTSTATUS status = BCryptOpenAlgorithmProvider(&rawAlgorithm, algorithmName, nullptr, 0);
    if (status < 0)
    {
        return std::unexpected(makeHashError(static_cast<unsigned long>(status), path));
    }
    const AlgorithmHandle algorithmHandle(rawAlgorithm);

    DWORD objectLength = 0;
    DWORD propertyLength = 0;
    status = BCryptGetProperty(algorithmHandle.get(),
                               BCRYPT_OBJECT_LENGTH,
                               reinterpret_cast<PUCHAR>(&objectLength),
                               sizeof(objectLength),
                               &propertyLength,
                               0);
    if (status < 0)
    {
        return std::unexpected(makeHashError(static_cast<unsigned long>(status), path));
    }

    DWORD hashLength = 0;
    status = BCryptGetProperty(algorithmHandle.get(),
                               BCRYPT_HASH_LENGTH,
                               reinterpret_cast<PUCHAR>(&hashLength),
                               sizeof(hashLength),
                               &propertyLength,
                               0);
    if (status < 0)
    {
        return std::unexpected(makeHashError(static_cast<unsigned long>(status), path));
    }

    std::vector<unsigned char> hashObject(objectLength);
    BCRYPT_HASH_HANDLE rawHash = nullptr;
    status = BCryptCreateHash(algorithmHandle.get(), &rawHash, hashObject.data(), objectLength, nullptr, 0, 0);
    if (status < 0)
    {
        return std::unexpected(makeHashError(static_cast<unsigned long>(status), path));
    }
    const HashHandle hashHandle(rawHash);

    std::vector<unsigned char> buffer(chunkSize);
    for (;;)
    {

        DWORD read = 0;
        if (ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) == 0)
        {
            return std::unexpected(makeHashError(GetLastError(), path));
        }
        if (read == 0)
        {
            break;
        }
        status = BCryptHashData(hashHandle.get(), buffer.data(), read, 0);
        if (status < 0)
        {
            return std::unexpected(makeHashError(static_cast<unsigned long>(status), path));
        }
    }

    std::vector<unsigned char> digest(hashLength);
    status = BCryptFinishHash(hashHandle.get(), digest.data(), hashLength, 0);
    if (status < 0)
    {
        return std::unexpected(makeHashError(static_cast<unsigned long>(status), path));
    }

    const QByteArray bytes(reinterpret_cast<const char*>(digest.data()), static_cast<qsizetype>(digest.size()));
    return QString::fromLatin1(bytes.toHex());
}

} // namespace fc::win
