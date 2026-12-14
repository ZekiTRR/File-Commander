#include "fcwin/FileSecurityInfo.h"

#include "fccore/PathUtils.h"

#include <QByteArray>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QStringList>

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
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

// Decodes an ACL into AceInfo entries (shared by the DACL and SACL paths).
// Unknown ACE types are skipped. At most `cap` entries are appended.
void appendAces(PACL acl, QList<AceInfo>& out, qsizetype cap)
{
    if (acl == nullptr || cap <= 0)
    {
        return;
    }
    ACL_SIZE_INFORMATION sizeInfo{};
    if (GetAclInformation(acl,
                          &sizeInfo,
                          static_cast<DWORD>(sizeof(sizeInfo)),
                          AclSizeInformation) == 0)
    {
        return;
    }
    for (DWORD index = 0; index < sizeInfo.AceCount && out.size() < cap; ++index)
    {
        LPVOID acePtr = nullptr;
        if (GetAce(acl, index, &acePtr) == 0 || acePtr == nullptr)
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
        case SYSTEM_ALARM_ACE_TYPE: {
            const auto* const ace =
                reinterpret_cast<const SYSTEM_ALARM_ACE*>(acePtr);
            type = QStringLiteral("Alarm");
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
        case SYSTEM_ALARM_OBJECT_ACE_TYPE: {
            const auto* const ace =
                reinterpret_cast<const SYSTEM_ALARM_OBJECT_ACE*>(acePtr);
            type = QStringLiteral("Alarm");
            mask = ace->Mask;
            sid = reinterpret_cast<PSID>(
                const_cast<BYTE*>(aceBytes + sizeof(SYSTEM_ALARM_OBJECT_ACE) - sizeof(DWORD)));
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
        out.append(std::move(ace));
    }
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

// Strips a \\?\ or \\?\UNC\ extended-length prefix (fsutil/Win32 paths we
// hand it must not carry one).
QString stripExtendedLengthPrefix(QString path)
{
    if (path.startsWith(QStringLiteral("\\\\?\\UNC\\"), Qt::CaseInsensitive))
    {
        return QStringLiteral("\\\\") + path.mid(8);
    }
    if (path.startsWith(QStringLiteral("\\\\?\\"), Qt::CaseInsensitive))
    {
        return path.mid(4);
    }
    return path;
}

// Cleaned forward-slash form used only for case-insensitive comparison.
QString cleanedForCompare(const QString& path)
{
    const QString native =
        stripExtendedLengthPrefix(QDir::toNativeSeparators(path.trimmed()));
    return QDir::cleanPath(QDir::fromNativeSeparators(native));
}

// Other hard-link names for `path` (regular files only), via the read-only
// system tool `fsutil hardlink list`. fsutil prints volume-relative paths
// (a single leading '\', no drive letter), so the queried path's drive /
// UNC root is re-attached. The queried path itself is excluded. Capped at
// 64 entries. Any failure (fsutil missing, non-zero exit, timeout) yields
// an empty list. Blocking: spawns and waits for the subprocess.
QStringList enumerateHardLinkPaths(const QString& path)
{
    const QFileInfo fileInfo(path);
    if (!fileInfo.isFile() || fileInfo.isDir())
    {
        return {};
    }

    const QString queryArg =
        stripExtendedLengthPrefix(QDir::toNativeSeparators(path.trimmed()));
    const QString queryClean = cleanedForCompare(path);

    // Volume root of the queried path, for re-attaching to fsutil's
    // volume-relative output: "C:" for drive paths, "//server/share" for UNC.
    const bool queryIsUnc = queryArg.startsWith(QStringLiteral("\\\\"));
    QString drivePrefix;
    QString uncServer;
    QString uncShare;
    if (queryIsUnc)
    {
        const QStringList parts =
            cleanedForCompare(path).split(u'/', Qt::SkipEmptyParts);
        uncServer = parts.value(0);
        uncShare = parts.value(1);
    }
    else if (queryClean.size() >= 2 && queryClean[1] == u':')
    {
        drivePrefix = queryClean.left(2);
    }

    QProcess process;
    // Resolve through %SystemRoot% instead of the current directory / PATH:
    // an unqualified name can load an attacker's fsutil.exe.
    process.setProgram(QDir::toNativeSeparators(
        qEnvironmentVariable("SystemRoot", QStringLiteral("C:/Windows")) + QStringLiteral("/System32/fsutil.exe")));
    process.setArguments({QStringLiteral("hardlink"), QStringLiteral("list"), queryArg});
    process.start();
    if (!process.waitForStarted(5000))
    {
        return {};
    }
    if (!process.waitForFinished(10000))
    {
        process.kill();
        (void)process.waitForFinished(1000);
        return {};
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
    {
        return {};
    }

    const QString output = QString::fromLocal8Bit(process.readAllStandardOutput());
    QStringList result;
    QStringList seen;
    const auto lines = output.split(u'\n');
    for (const QString& rawLine : lines)
    {
        if (result.size() >= 64)
        {
            break;
        }
        QString line = rawLine.trimmed();
        if (line.isEmpty())
        {
            continue;
        }
        if (line.size() >= 2 && line.front() == u'"' && line.back() == u'"')
        {
            line = line.mid(1, line.size() - 2).trimmed();
            if (line.isEmpty())
            {
                continue;
            }
        }

        const QString lineNative =
            stripExtendedLengthPrefix(QDir::toNativeSeparators(line));
        QString candidate = QDir::cleanPath(QDir::fromNativeSeparators(lineNative));
        const bool hasDrive = candidate.size() >= 2 && candidate[1] == u':';
        const bool isUnc = lineNative.startsWith(QStringLiteral("\\\\"))
            || candidate.startsWith(QStringLiteral("//"));
        bool candidateIsUnc = isUnc;
        if (!hasDrive && !isUnc)
        {
            if (candidate.startsWith(u'/'))
            {
                // Volume-relative output such as "\Users\me\file.txt".
                if (queryIsUnc && !uncServer.isEmpty())
                {
                    candidateIsUnc = true;
                    const QString first =
                        candidate.split(u'/', Qt::SkipEmptyParts).value(0);
                    if (!uncShare.isEmpty()
                        && first.compare(uncShare, Qt::CaseInsensitive) == 0)
                    {
                        candidate = QStringLiteral("//") + uncServer + candidate;
                    }
                    else if (!uncShare.isEmpty())
                    {
                        candidate = QStringLiteral("//") + uncServer + u'/' + uncShare
                            + candidate;
                    }
                    else
                    {
                        candidate = QStringLiteral("//") + uncServer + candidate;
                    }
                }
                else if (!drivePrefix.isEmpty())
                {
                    candidate = drivePrefix + candidate;
                }
            }
            else
            {
                // Bare relative name: resolve against the queried file's dir.
                const qsizetype slash = queryClean.lastIndexOf(u'/');
                if (slash >= 0)
                {
                    candidate = QDir::cleanPath(queryClean.left(slash) + u'/' + candidate);
                }
            }
        }

        const QString compareForm = QDir::cleanPath(candidate);
        if (compareForm.compare(queryClean, Qt::CaseInsensitive) == 0)
        {
            continue;
        }
        bool duplicate = false;
        for (const QString& existing : std::as_const(seen))
        {
            if (existing.compare(compareForm, Qt::CaseInsensitive) == 0)
            {
                duplicate = true;
                break;
            }
        }
        if (duplicate)
        {
            continue;
        }
        seen.append(compareForm);

        QString stored = QDir::toNativeSeparators(candidate);
        if (candidateIsUnc && stored.startsWith(QLatin1Char('\\'))
            && !stored.startsWith(QStringLiteral("\\\\")))
        {
            stored.prepend(QLatin1Char('\\'));
        }
        result.append(stored);
    }
    return result;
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
            appendAces(descriptorDacl, info.dacl, std::numeric_limits<qsizetype>::max());
        }
    }

    // SACL: separate best-effort read so a denial here (reading a SACL
    // requires SeSecurityPrivilege, which this process may not hold) cannot
    // fail the owner/group/DACL read above. On success, presence/protection
    // come from the descriptor control via GetSecurityDescriptorSacl.
    {
        SecurityDescriptorGuard saclDescriptor;
        PACL saclAcl = nullptr;
        const DWORD saclResult = GetNamedSecurityInfoW(widePath,
                                                       SE_FILE_OBJECT,
                                                       SACL_SECURITY_INFORMATION,
                                                       nullptr,
                                                       nullptr,
                                                       nullptr,
                                                       &saclAcl,
                                                       &saclDescriptor.descriptor);
        if (saclResult == ERROR_SUCCESS && saclDescriptor.descriptor != nullptr)
        {
            WORD saclControl = 0;
            DWORD saclRevision = 0;
            if (GetSecurityDescriptorControl(saclDescriptor.descriptor, &saclControl, &saclRevision) != 0)
            {
                info.saclProtected = (saclControl & SE_SACL_PROTECTED) != 0;
            }

            BOOL saclPresent = FALSE;
            BOOL saclDefaulted = FALSE;
            PACL descriptorSacl = nullptr;
            if (GetSecurityDescriptorSacl(saclDescriptor.descriptor,
                                          &saclPresent,
                                          &descriptorSacl,
                                          &saclDefaulted) != 0)
            {
                info.saclPresent = saclPresent != FALSE;
                if (info.saclPresent)
                {
                    appendAces(descriptorSacl != nullptr ? descriptorSacl : saclAcl,
                               info.sacl,
                               256);
                }
            }
            else if (saclAcl != nullptr)
            {
                info.saclPresent = true;
                appendAces(saclAcl, info.sacl, 256);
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

    // Other hard-link names (regular files only; enumerateHardLinkPaths
    // enforces that). Skipped when the handle positively reported a single
    // link, since enumeration could only return the queried path itself.
    if (!(handle != nullptr && info.hardLinkCount == 1))
    {
        info.hardLinkPaths = enumerateHardLinkPaths(path);
    }

    return info;
}

} // namespace fc::win
