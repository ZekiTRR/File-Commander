#pragma once

#include <QList>
#include <QString>

#include <cstdint>
#include <expected>

namespace fc::win {

struct AceInfo
{
    QString principal; // account name ("DOMAIN\user") or SID string fallback
    QString type;      // "Allow" / "Deny" / "Audit"
    QString rights;    // human-readable decoded rights, joined with ", "
    bool inherited = false;
};

struct FileSecurityInfo
{
    QString owner;
    QString group;
    QList<AceInfo> dacl;
    bool daclPresent = false;
    bool daclProtected = false; // SE_DACL_PROTECTED set on the descriptor
    quint64 hardLinkCount = 0;
    QString fileIdHex; // FILE_ID_128 as 32 hex chars; empty when unavailable
    bool isReparsePoint = false;
    quint32 reparseTag = 0;
    QString linkTarget; // symlink/junction target when reparse point, else empty
    QString finalPath;  // GetFinalPathNameByHandleW volume path (verbatim); empty on failure
};

// Security descriptor (owner/group/DACL) plus link metadata for `path`.
// std::unexpected with a diagnostic message when the security descriptor
// cannot be read; individual link fields stay empty/zero on their own
// failures. Blocking; callers on the UI thread must run it on a worker pool.
[[nodiscard]] std::expected<FileSecurityInfo, QString> fileSecurityInfo(const QString& path);

} // namespace fc::win
