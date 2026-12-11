#include "fcwin/SignatureVerifier.h"

#include "fccore/PathUtils.h"

#include <QTimeZone>

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include <windows.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <softpub.h>

#pragma comment(lib, "wintrust.lib")
#pragma comment(lib, "crypt32.lib")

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

struct CertContextGuard
{
    PCCERT_CONTEXT context = nullptr;
    ~CertContextGuard()
    {
        if (context != nullptr)
        {
            CertFreeCertificateContext(context);
        }
    }
    CertContextGuard() = default;
    CertContextGuard(const CertContextGuard&) = delete;
    CertContextGuard& operator=(const CertContextGuard&) = delete;
};

QString formatHresult(HRESULT result)
{
    std::array<wchar_t, 512> buffer{};
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                        nullptr,
                                        static_cast<DWORD>(result),
                                        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                        buffer.data(),
                                        static_cast<DWORD>(buffer.size()),
                                        nullptr);
    if (length > 0)
    {
        return QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(length)).trimmed();
    }
    return QStringLiteral("error 0x%1").arg(static_cast<quint32>(result), 8, 16, QLatin1Char('0'));
}

bool readAtOffset(HANDLE handle, qint64 offset, void* destination, DWORD byteCount)
{
    LARGE_INTEGER position{};
    position.QuadPart = offset;
    if (SetFilePointerEx(handle, position, nullptr, FILE_BEGIN) == 0)
    {
        return false;
    }
    auto* const bytes = static_cast<BYTE*>(destination);
    DWORD remaining = byteCount;
    DWORD readTotal = 0;
    while (remaining > 0)
    {
        DWORD read = 0;
        if (ReadFile(handle, bytes + readTotal, remaining, &read, nullptr) == 0 || read == 0)
        {
            return false;
        }
        readTotal += read;
        remaining -= read;
    }
    return true;
}

QDateTime fileTimeToDateTime(const FILETIME& fileTime)
{
    ULARGE_INTEGER value{};
    value.LowPart = fileTime.dwLowDateTime;
    value.HighPart = fileTime.dwHighDateTime;
    // 100-ns intervals since 1601-01-01 UTC; the Unix epoch is
    // 11644473600000 ms after that date.
    constexpr quint64 epochOffsetMillis = 11644473600000ULL;
    constexpr quint64 epochOffset = epochOffsetMillis * 10000ULL;
    if (value.QuadPart < epochOffset)
    {
        return {};
    }
    const quint64 millisSince1601 = value.QuadPart / 10000ULL;
    const qint64 millisSinceEpoch = static_cast<qint64>(millisSince1601 - epochOffsetMillis);
    return QDateTime::fromMSecsSinceEpoch(millisSinceEpoch, QTimeZone::utc());
}

QString certNameToString(DWORD encodingType, const CERT_NAME_BLOB* name)
{
    if (name == nullptr || name->cbData == 0)
    {
        return {};
    }
    // CertNameToStrW takes a non-const blob pointer but does not modify it.
    CERT_NAME_BLOB* const mutableName = const_cast<CERT_NAME_BLOB*>(name);
    DWORD needed = CertNameToStrW(encodingType, mutableName, CERT_X500_NAME_STR, nullptr, 0);
    if (needed == 0)
    {
        return {};
    }
    std::vector<wchar_t> buffer(needed);
    const DWORD written = CertNameToStrW(encodingType, mutableName, CERT_X500_NAME_STR, buffer.data(), needed);
    if (written == 0)
    {
        return {};
    }
    return QString::fromWCharArray(buffer.data());
}

// PKCS#7 blob from the first WIN_CERTIFICATE in the PE security directory
// (whose VirtualAddress is a file offset), or an empty array when the file
// is not a signed PE.
QByteArray extractPkcs7Blob(const QString& win32Path)
{
    const HANDLE rawFile = CreateFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16()),
                                       GENERIC_READ,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       nullptr,
                                       OPEN_EXISTING,
                                       FILE_FLAG_SEQUENTIAL_SCAN,
                                       nullptr);
    if (rawFile == INVALID_HANDLE_VALUE)
    {
        return {};
    }
    const FileHandle file(rawFile);

    LARGE_INTEGER size{};
    if (GetFileSizeEx(file.get(), &size) == 0)
    {
        return {};
    }
    const qint64 fileSize = size.QuadPart;
    if (fileSize < static_cast<qint64>(sizeof(IMAGE_DOS_HEADER)))
    {
        return {};
    }

    IMAGE_DOS_HEADER dosHeader{};
    if (!readAtOffset(file.get(), 0, &dosHeader, static_cast<DWORD>(sizeof(dosHeader))))
    {
        return {};
    }
    if (dosHeader.e_magic != IMAGE_DOS_SIGNATURE)
    {
        return {};
    }

    const qint64 ntHeaderOffset = dosHeader.e_lfanew;
    if (ntHeaderOffset <= 0 ||
        ntHeaderOffset + static_cast<qint64>(sizeof(DWORD)) +
                static_cast<qint64>(sizeof(IMAGE_FILE_HEADER)) >
            fileSize)
    {
        return {};
    }
    DWORD signature = 0;
    if (!readAtOffset(file.get(), ntHeaderOffset, &signature, static_cast<DWORD>(sizeof(signature))) ||
        signature != IMAGE_NT_SIGNATURE)
    {
        return {};
    }

    const qint64 optionalHeaderOffset =
        ntHeaderOffset + static_cast<qint64>(sizeof(DWORD)) + static_cast<qint64>(sizeof(IMAGE_FILE_HEADER));
    IMAGE_FILE_HEADER fileHeader{};
    if (!readAtOffset(file.get(),
                      ntHeaderOffset + static_cast<qint64>(sizeof(DWORD)),
                      &fileHeader,
                      static_cast<DWORD>(sizeof(fileHeader))))
    {
        return {};
    }
    if (fileHeader.SizeOfOptionalHeader < sizeof(WORD))
    {
        return {};
    }
    WORD optionalMagic = 0;
    if (!readAtOffset(file.get(),
                      optionalHeaderOffset,
                      &optionalMagic,
                      static_cast<DWORD>(sizeof(optionalMagic))))
    {
        return {};
    }

    DWORD dataDirectoryOffset = 0;
    if (optionalMagic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
    {
        dataDirectoryOffset = 96;
    }
    else if (optionalMagic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
    {
        dataDirectoryOffset = 112;
    }
    else
    {
        return {};
    }

    constexpr DWORD securityDirectoryIndex = IMAGE_DIRECTORY_ENTRY_SECURITY;
    const qint64 securityEntryOffset = optionalHeaderOffset + static_cast<qint64>(dataDirectoryOffset) +
                                       static_cast<qint64>(securityDirectoryIndex * sizeof(IMAGE_DATA_DIRECTORY));
    if (securityEntryOffset + static_cast<qint64>(sizeof(IMAGE_DATA_DIRECTORY)) >
            optionalHeaderOffset + fileHeader.SizeOfOptionalHeader ||
        securityEntryOffset + static_cast<qint64>(sizeof(IMAGE_DATA_DIRECTORY)) > fileSize)
    {
        return {};
    }

    IMAGE_DATA_DIRECTORY securityDirectory{};
    if (!readAtOffset(file.get(),
                      securityEntryOffset,
                      &securityDirectory,
                      static_cast<DWORD>(sizeof(securityDirectory))))
    {
        return {};
    }
    if (securityDirectory.VirtualAddress == 0 || securityDirectory.Size < 8)
    {
        return {};
    }

    struct CertificateHeader
    {
        DWORD length;
        WORD revision;
        WORD certificateType;
    };
    static_assert(sizeof(CertificateHeader) == 8);

    const qint64 certificateOffset = securityDirectory.VirtualAddress;
    if (certificateOffset < 0 || certificateOffset + static_cast<qint64>(sizeof(CertificateHeader)) > fileSize)
    {
        return {};
    }
    CertificateHeader certificateHeader{};
    if (!readAtOffset(file.get(),
                      certificateOffset,
                      &certificateHeader,
                      static_cast<DWORD>(sizeof(certificateHeader))))
    {
        return {};
    }
    // WIN_CERT_REVISION_2_0 / WIN_CERT_TYPE_PKCS_SIGNED_DATA.
    if (certificateHeader.revision != 0x0200 || certificateHeader.certificateType != 2)
    {
        return {};
    }
    if (certificateHeader.length < sizeof(CertificateHeader) ||
        certificateHeader.length > securityDirectory.Size ||
        certificateOffset + certificateHeader.length > fileSize)
    {
        return {};
    }
    const DWORD certificateSize = certificateHeader.length - static_cast<DWORD>(sizeof(CertificateHeader));
    if (certificateSize == 0 || certificateSize > 16 * 1024 * 1024)
    {
        return {};
    }

    std::vector<BYTE> certificate(certificateSize);
    if (!readAtOffset(file.get(),
                      certificateOffset + static_cast<qint64>(sizeof(CertificateHeader)),
                      certificate.data(),
                      certificateSize))
    {
        return {};
    }
    return QByteArray(reinterpret_cast<const char*>(certificate.data()),
                      static_cast<qsizetype>(certificate.size()));
}

void fillSignerInfo(SignatureInfo& info, const QByteArray& blob)
{
    CRYPT_DATA_BLOB blobData{};
    blobData.cbData = static_cast<DWORD>(blob.size());
    blobData.pbData = const_cast<BYTE*>(reinterpret_cast<const BYTE*>(blob.constData()));

    PCCERT_CONTEXT certContext = nullptr;
    const BOOL ok = CryptQueryObject(CERT_QUERY_OBJECT_BLOB,
                                     &blobData,
                                     CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED,
                                     CERT_QUERY_FORMAT_FLAG_BINARY,
                                     0,
                                     nullptr,
                                     nullptr,
                                     nullptr,
                                     nullptr,
                                     nullptr,
                                     reinterpret_cast<const void**>(&certContext));
    if (ok == 0 || certContext == nullptr)
    {
        return;
    }
    CertContextGuard guard;
    guard.context = certContext;
    if (certContext == nullptr || certContext->pCertInfo == nullptr)
    {
        return;
    }

    const CERT_INFO* const certInfo = certContext->pCertInfo;
    info.signerSubject = certNameToString(certContext->dwCertEncodingType, &certInfo->Subject);
    info.signerIssuer = certNameToString(certContext->dwCertEncodingType, &certInfo->Issuer);
    info.notBefore = fileTimeToDateTime(certInfo->NotBefore);
    info.notAfter = fileTimeToDateTime(certInfo->NotAfter);

    DWORD thumbprintSize = 0;
    if (CertGetCertificateContextProperty(certContext, CERT_HASH_PROP_ID, nullptr, &thumbprintSize) != 0 &&
        thumbprintSize > 0)
    {
        std::vector<BYTE> thumbprint(thumbprintSize);
        DWORD written = thumbprintSize;
        if (CertGetCertificateContextProperty(certContext, CERT_HASH_PROP_ID, thumbprint.data(), &written) != 0 &&
            written > 0)
        {
            thumbprint.resize(written);
            info.thumbprintSha1 = QByteArray(reinterpret_cast<const char*>(thumbprint.data()),
                                             static_cast<qsizetype>(thumbprint.size()));
        }
    }
}

} // namespace

SignatureInfo verifyFileSignature(const QString& path)
{
    SignatureInfo info;
    if (path.isEmpty())
    {
        info.status = SignatureStatus::UnknownError;
        info.statusText = QStringLiteral("path is empty");
        info.hasSignature = false;
        return info;
    }

    const QString win32Path = toWin32Path(path);

    WINTRUST_FILE_INFO fileInfo{};
    fileInfo.cbStruct = static_cast<DWORD>(sizeof(fileInfo));
    fileInfo.pcwszFilePath = reinterpret_cast<LPCWSTR>(win32Path.utf16());
    fileInfo.hFile = nullptr;
    fileInfo.pgKnownSubject = nullptr;

    WINTRUST_DATA trustData{};
    trustData.cbStruct = static_cast<DWORD>(sizeof(trustData));
    trustData.dwUIChoice = WTD_UI_NONE;
    trustData.fdwRevocationChecks = WTD_REVOKE_NONE;
    trustData.dwUnionChoice = WTD_CHOICE_FILE;
    trustData.pFile = &fileInfo;
    trustData.dwStateAction = WTD_STATEACTION_VERIFY;

    // WINTRUST_ACTION_GENERIC_VERIFY_V2 expands to a GUID brace initializer,
    // so it must initialize a GUID variable rather than be address-taken.
    GUID genericVerifyAction = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const HRESULT result = WinVerifyTrust(nullptr, &genericVerifyAction, &trustData);

    if (trustData.hWVTStateData != nullptr)
    {
        trustData.dwStateAction = WTD_STATEACTION_CLOSE;
        static_cast<void>(WinVerifyTrust(nullptr, &genericVerifyAction, &trustData));
    }

    // Compared as DWORDs so the revoked code matches whether it arrives as
    // CRYPT_E_REVOKED (0x80092010) or CERT_E_REVOKED (0x800B010A).
    const DWORD code = static_cast<DWORD>(result);
    if (result == S_OK)
    {
        info.status = SignatureStatus::Valid;
        info.statusText = QStringLiteral("Signature is valid");
    }
    else if (code == static_cast<DWORD>(TRUST_E_NOSIGNATURE))
    {
        info.status = SignatureStatus::NoSignature;
        info.statusText = formatHresult(result);
    }
    else if (code == static_cast<DWORD>(TRUST_E_BAD_DIGEST))
    {
        info.status = SignatureStatus::InvalidSignature;
        info.statusText = formatHresult(result);
    }
    else if (code == static_cast<DWORD>(CERT_E_UNTRUSTEDROOT))
    {
        info.status = SignatureStatus::UntrustedRoot;
        info.statusText = formatHresult(result);
    }
    else if (code == static_cast<DWORD>(CERT_E_EXPIRED))
    {
        info.status = SignatureStatus::Expired;
        info.statusText = formatHresult(result);
    }
    else if (code == static_cast<DWORD>(CRYPT_E_REVOKED) || code == 0x800B010AUL)
    {
        info.status = SignatureStatus::Revoked;
        info.statusText = formatHresult(result);
    }
    else
    {
        info.status = SignatureStatus::UnknownError;
        info.statusText = formatHresult(result);
    }

    info.hasSignature = info.status != SignatureStatus::NoSignature;

    if (info.status != SignatureStatus::NoSignature)
    {
        const QByteArray blob = extractPkcs7Blob(win32Path);
        if (!blob.isEmpty())
        {
            fillSignerInfo(info, blob);
        }
    }

    return info;
}

} // namespace fc::win
