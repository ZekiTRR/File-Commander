#include "fcwin/FileSecurityInfo.h"

#include "fccore/PathUtils.h"

#include <QByteArray>
#include <QDir>
#include <QFileInfo>
#include <QStringList>

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <winioctl.h>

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

QString sidToString(PSID sid)
{
    if (sid == nullptr)
    {
        return {};
    }
    LPWSTR sidString = nullptr;
    if (ConvertSidToStringSidW(sid, &sidString) == 0 || sidString == nullptr)
    {
        return {};
    }
    const QString result = QString::fromWCharArray(sidString);
    LocalFree(sidString);
    return result;
}

// "DOMAIN\user" (user only when the domain is empty or the local computer),
// following fileOwner() in FileMetadata.cpp; SID string fallback when the
// account cannot be looked up.
QString accountNameForSid(PSID sid)
{
    if (sid == nullptr)
    {
        return {};
    }

    std::vector<wchar_t> name(256);
    std::vector<wchar_t> domain(256);
    DWORD nameLength = static_cast<DWORD>(name.size());
    DWORD domainLength = static_cast<DWORD>(domain.size());
    SID_NAME_USE use = SidTypeUnknown;
    BOOL ok = LookupAccountSidW(nullptr, sid, name.data(), &nameLength, domain.data(), &domainLength, &use);
    if (ok == 0 && GetLastError() == ERROR_INSUFFICIENT_BUFFER)
    {
        // nameLength/domainLength now hold the required sizes (incl. NUL).
        name.assign(nameLength, L'\0');
        domain.assign(domainLength, L'\0');
        nameLength = static_cast<DWORD>(name.size());
        domainLength = static_cast<DWORD>(domain.size());
        ok = LookupAccountSidW(nullptr, sid, name.data(), &nameLength, domain.data(), &domainLength, &use);
    }
    if (ok != 0)
    {
        const QString user = QString::fromWCharArray(name.data());
        if (!user.isEmpty())
        {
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
    }
    return sidToString(sid);
}

QString decodeRights(ACCESS_MASK mask)
{
    struct NamedBit
    {
        ACCESS_MASK bit;
        const char* name;
    };
    constexpr NamedBit namedBits[] = {
        {GENERIC_READ, "GenericRead"},
        {GENERIC_WRITE, "GenericWrite"},
        {GENERIC_EXECUTE, "GenericExecute"},
        {GENERIC_ALL, "GenericAll"},
        {FILE_READ_DATA, "ReadData"},
        {FILE_WRITE_DATA, "WriteData"},
        {FILE_APPEND_DATA, "AppendData"},
        {FILE_READ_EA, "ReadExtendedAttributes"},
        {FILE_WRITE_EA, "WriteExtendedAttributes"},
        {FILE_EXECUTE, "Execute"},
        {FILE_DELETE_CHILD, "DeleteChild"},
        {FILE_READ_ATTRIBUTES, "ReadAttributes"},
        {FILE_WRITE_ATTRIBUTES, "WriteAttributes"},
        {DELETE, "Delete"},
        {READ_CONTROL, "ReadControl"},
        {WRITE_DAC, "WriteDac"},
        {WRITE_OWNER, "WriteOwner"},
        {SYNCHRONIZE, "Synchronize"},
        {ACCESS_SYSTEM_SECURITY, "AccessSystemSecurity"},
        {MAXIMUM_ALLOWED, "MaximumAllowed"},
    };

    ACCESS_MASK knownMask = 0;
    QStringList names;
    for (const NamedBit& entry : namedBits)
    {
        knownMask |= entry.bit;
        if ((mask & entry.bit) != 0)
        {
            names.append(QString::fromLatin1(entry.name));
        }
    }
    const ACCESS_MASK unknownMask = mask & static_cast<ACCESS_MASK>(~knownMask);
    if (unknownMask != 0)
    {
        names.append(QStringLiteral("0x%1").arg(unknownMask, 8, 16, QLatin1Char('0')));
    }
    return names.join(QStringLiteral(", "));
}

QString stripReparsePrefix(QString target)
{
    if (target.startsWith(QStringLiteral("\\??\\")))
    {
        target = target.mid(4);
    }
    return target;
}

QString reparseLinkTarget(HANDLE handle)
{
    std::vector<BYTE> buffer(64 * 1024);
    DWORD bytesReturned = 0;
    if (DeviceIoControl(handle,
                        FSCTL_GET_REPARSE_POINT,
                        nullptr,
                        0,
                        buffer.data(),
                        static_cast<DWORD>(buffer.size()),
                        &bytesReturned,
                        nullptr) == 0)
    {
        return {};
    }
    // REPARSE_DATA_BUFFER is only declared by the kernel headers, so the
    // returned bytes are parsed by offset: ReparseTag(4) +
    // ReparseDataLength(2) + Reserved(2), then SubstituteNameOffset(2) at
    // byte 8 and SubstituteNameLength(2) at byte 10. PathBuffer starts after
    // PrintNameOffset/Length(2+2) for a mount point (byte 16), plus the
    // symlink-only Flags DWORD (4) for a symbolic link (byte 20).
    constexpr DWORD nameFieldsEnd = 12; // through SubstituteNameLength
    if (bytesReturned < nameFieldsEnd)
    {
        return {};
    }
    DWORD reparseTag = 0;
    WORD substituteOffset = 0;
    WORD substituteLength = 0;
    std::memcpy(&reparseTag, buffer.data(), sizeof(reparseTag));
    std::memcpy(&substituteOffset, buffer.data() + 8, sizeof(substituteOffset));
    std::memcpy(&substituteLength, buffer.data() + 10, sizeof(substituteLength));

    std::size_t pathBufferOffset = 0;
    if (reparseTag == static_cast<DWORD>(IO_REPARSE_TAG_SYMLINK))
    {
        pathBufferOffset = 20;
    }
    else if (reparseTag == static_cast<DWORD>(IO_REPARSE_TAG_MOUNT_POINT))
    {
        pathBufferOffset = 16;
    }
    else
    {
        return {};
    }
    if (bytesReturned < pathBufferOffset)
    {
        return {};
    }

    const std::size_t substituteByteOffset = pathBufferOffset + substituteOffset;
    if (substituteByteOffset + substituteLength > bytesReturned ||
        substituteByteOffset + substituteLength > buffer.size())
    {
        return {};
    }

    const wchar_t* const substituteName =
        reinterpret_cast<const wchar_t*>(buffer.data() + substituteByteOffset);
    qsizetype count = static_cast<qsizetype>(substituteLength / sizeof(wchar_t));
    while (count > 0 && substituteName[count - 1] == L'\0')
    {
        --count;
    }
    QString target = stripReparsePrefix(QString::fromWCharArray(substituteName, count));
    return QDir::toNativeSeparators(target);
}

} // namespace

std::expected<FileSecurityInfo, QString> fileSecurityInfo(const QString& path)
{
    if (path.isEmpty())
    {
        return std::unexpected(QStringLiteral("path is empty"));
    }
    const QString win32Path = toWin32Path(path);
    const LPCWSTR widePath = reinterpret_cast<LPCWSTR>(win32Path.utf16());

    SecurityDescriptorGuard descriptor;
    PSID ownerSid = nullptr;
    PSID groupSid = nullptr;
    PACL dacl = nullptr;
    const DWORD result = GetNamedSecurityInfoW(widePath,
                                               SE_FILE_OBJECT,
                                               OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION |
                                                   DACL_SECURITY_INFORMATION,
                                               &ownerSid,
                                               &groupSid,
                                               &dacl,
                                               nullptr,
                                               &descriptor.descriptor);
    if (result != ERROR_SUCCESS || descriptor.descriptor == nullptr)
    {
        return std::unexpected(path + QStringLiteral(": ") + formatWin32Error(result));
    }
    // ownerSid/groupSid/dacl point into the security descriptor, so they stay
    // valid until the guard frees it at scope exit.

    FileSecurityInfo info;
    info.owner = accountNameForSid(ownerSid);
    info.group = accountNameForSid(groupSid);

    WORD control = 0;
    DWORD revision = 0;
    if (GetSecurityDescriptorControl(descriptor.descriptor, &control, &revision) != 0)
    {
        info.daclProtected = (control & SE_DACL_PROTECTED) != 0;
    }

    BOOL daclPresent = FALSE;
    BOOL daclDefaulted = FALSE;
    PACL descriptorDacl = nullptr;
    if (GetSecurityDescriptorDacl(descriptor.descriptor, &daclPresent, &descriptorDacl, &daclDefaulted) != 0)
    {
        info.daclPresent = daclPresent != FALSE;
        if (info.daclPresent && descriptorDacl != nullptr)
        {
            ACL_SIZE_INFORMATION sizeInfo{};
            if (GetAclInformation(descriptorDacl,
                                  &sizeInfo,
                                  static_cast<DWORD>(sizeof(sizeInfo)),
                                  AclSizeInformation) != 0)
            {
                for (DWORD index = 0; index < sizeInfo.AceCount; ++index)
                {
                    LPVOID acePtr = nullptr;
                    if (GetAce(descriptorDacl, index, &acePtr) == 0 || acePtr == nullptr)
                    {
                        continue;
                    }
                    const auto* const header = static_cast<const ACE_HEADER*>(acePtr);
                    const auto* const aceBytes = reinterpret_cast<const BYTE*>(acePtr);

                    QString type;
                    ACCESS_MASK mask = 0;
                    PSID sid = nullptr;
                    bool include = true;
                    switch (header->AceType)
                    {
                    case ACCESS_ALLOWED_ACE_TYPE: {
                        const auto* const ace =
                            reinterpret_cast<const ACCESS_ALLOWED_ACE*>(acePtr);
                        type = QStringLiteral("Allow");
                        mask = ace->Mask;
                        // SidStart follows Header + Mask.
                        sid = reinterpret_cast<PSID>(const_cast<BYTE*>(aceBytes + sizeof(ACE_HEADER) +
                                                                        sizeof(ACCESS_MASK)));
                        break;
                    }
                    case ACCESS_DENIED_ACE_TYPE: {
                        const auto* const ace =
                            reinterpret_cast<const ACCESS_DENIED_ACE*>(acePtr);
                        type = QStringLiteral("Deny");
                        mask = ace->Mask;
                        sid = reinterpret_cast<PSID>(const_cast<BYTE*>(aceBytes + sizeof(ACE_HEADER) +
                                                                        sizeof(ACCESS_MASK)));
                        break;
                    }
                    case SYSTEM_AUDIT_ACE_TYPE: {
                        const auto* const ace =
                            reinterpret_cast<const SYSTEM_AUDIT_ACE*>(acePtr);
                        type = QStringLiteral("Audit");
                        mask = ace->Mask;
                        sid = reinterpret_cast<PSID>(const_cast<BYTE*>(aceBytes + sizeof(ACE_HEADER) +
                                                                        sizeof(ACCESS_MASK)));
                        break;
                    }
                    case ACCESS_ALLOWED_OBJECT_ACE_TYPE: {
                        const auto* const ace =
                            reinterpret_cast<const ACCESS_ALLOWED_OBJECT_ACE*>(acePtr);
                        type = QStringLiteral("Allow");
                        mask = ace->Mask;
                        // SidStart is the trailing DWORD of the fixed part.
                        sid = reinterpret_cast<PSID>(
                            const_cast<BYTE*>(aceBytes + sizeof(ACCESS_ALLOWED_OBJECT_ACE) - sizeof(DWORD)));
                        break;
                    }
                    case ACCESS_DENIED_OBJECT_ACE_TYPE: {
                        const auto* const ace =
                            reinterpret_cast<const ACCESS_DENIED_OBJECT_ACE*>(acePtr);
                        type = QStringLiteral("Deny");
                        mask = ace->Mask;
                        sid = reinterpret_cast<PSID>(
                            const_cast<BYTE*>(aceBytes + sizeof(ACCESS_DENIED_OBJECT_ACE) - sizeof(DWORD)));
                        break;
                    }
                    case SYSTEM_AUDIT_OBJECT_ACE_TYPE: {
                        const auto* const ace =
                            reinterpret_cast<const SYSTEM_AUDIT_OBJECT_ACE*>(acePtr);
                        type = QStringLiteral("Audit");
                        mask = ace->Mask;
                        sid = reinterpret_cast<PSID>(
                            const_cast<BYTE*>(aceBytes + sizeof(SYSTEM_AUDIT_OBJECT_ACE) - sizeof(DWORD)));
                        break;
                    }
                    default:
                        include = false;
                        break;
                    }
                    if (!include)
                    {
                        continue;
                    }

                    AceInfo ace;
                    ace.principal = accountNameForSid(sid);
                    ace.type = type;
                    ace.rights = decodeRights(mask);
                    ace.inherited = (header->AceFlags & INHERITED_ACE) != 0;
                    info.dacl.append(std::move(ace));
                }
            }
        }
    }

    const HANDLE rawHandle = CreateFileW(widePath,
                                         0,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                         nullptr,
                                         OPEN_EXISTING,
                                         FILE_FLAG_BACKUP_SEMANTICS,
                                         nullptr);
    FileHandle handle;
    if (rawHandle != INVALID_HANDLE_VALUE)
    {
        handle.reset(rawHandle);
    }

    if (handle != nullptr)
    {
        BY_HANDLE_FILE_INFORMATION byHandle{};
        if (GetFileInformationByHandle(handle.get(), &byHandle) != 0)
        {
            info.hardLinkCount = byHandle.nNumberOfLinks;
        }

        FILE_ID_INFO fileId{};
        if (GetFileInformationByHandleEx(handle.get(), FileIdInfo, &fileId, static_cast<DWORD>(sizeof(fileId))) != 0)
        {
            // FILE_ID_128 is 16 raw bytes; accessed via its address so the
            // exact union member name does not matter.
            constexpr qsizetype fileIdSize = 16;
            const QByteArray bytes(reinterpret_cast<const char*>(&fileId.FileId), fileIdSize);
            info.fileIdHex = QString::fromLatin1(bytes.toHex());
        }

        DWORD bufferSize = GetFinalPathNameByHandleW(handle.get(),
                                                     nullptr,
                                                     0,
                                                     VOLUME_NAME_DOS);
        for (int attempt = 0; attempt < 2 && bufferSize > 0 && info.finalPath.isEmpty(); ++attempt)
        {
            std::vector<wchar_t> buffer(bufferSize);
            const DWORD written = GetFinalPathNameByHandleW(handle.get(),
                                                            buffer.data(),
                                                            bufferSize,
                                                            VOLUME_NAME_DOS);
            if (written == 0)
            {
                break;
            }
            if (written < bufferSize)
            {
                // Kept verbatim (including any "\\?\" prefix).
                info.finalPath = QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(written));
                break;
            }
            bufferSize = written + 1;
        }
    }

    // The reparse tag and target must be read from a handle opened on the
    // reparse point itself: the handle above follows symlinks/junctions, so
    // it reports the target's tag (0) rather than the link's.
    FileHandle reparseHandle;
    const HANDLE rawReparseHandle = CreateFileW(widePath,
                                                0,
                                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                                nullptr,
                                                OPEN_EXISTING,
                                                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                                                nullptr);
    if (rawReparseHandle != INVALID_HANDLE_VALUE)
    {
        reparseHandle.reset(rawReparseHandle);
    }

    const HANDLE tagHandle = reparseHandle != nullptr ? reparseHandle.get()
                               : handle != nullptr     ? handle.get()
                                                       : nullptr;
    if (tagHandle != nullptr)
    {
        FILE_ATTRIBUTE_TAG_INFO tagInfo{};
        if (GetFileInformationByHandleEx(tagHandle,
                                         FileAttributeTagInfo,
                                         &tagInfo,
                                         static_cast<DWORD>(sizeof(tagInfo))) != 0)
        {
            info.reparseTag = tagInfo.ReparseTag;
            info.isReparsePoint = tagInfo.ReparseTag != 0;
        }
    }

    if (info.isReparsePoint &&
        (info.reparseTag == static_cast<quint32>(IO_REPARSE_TAG_SYMLINK) ||
         info.reparseTag == static_cast<quint32>(IO_REPARSE_TAG_MOUNT_POINT)))
    {
        QString target;
        if (reparseHandle != nullptr)
        {
            target = reparseLinkTarget(reparseHandle.get());
        }
        if (target.isEmpty() && handle != nullptr)
        {
            target = reparseLinkTarget(handle.get());
        }
        if (target.isEmpty() && info.reparseTag == static_cast<quint32>(IO_REPARSE_TAG_SYMLINK))
        {
            const QString fallback = QFileInfo(path).symLinkTarget();
            if (!fallback.isEmpty())
            {
                target = QDir::toNativeSeparators(fallback);
            }
        }
        info.linkTarget = target;
    }

    return info;
}

} // namespace fc::win
