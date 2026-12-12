#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <expected>

namespace fc::win {

struct AceInfo
{
    QString principal; // account name ("DOMAIN\user") or SID string fallback
    QString type;      // "Allow" / "Deny" / "Audit" / "Alarm"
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
    // Other hard-link names for the same file on the same volume (the queried
    // path itself is excluded); empty when the file has a single link or when
    // enumeration via `fsutil hardlink list` is unavailable/fails. Capped.
    QStringList hardLinkPaths;
    bool saclPresent = false;
    bool saclProtected = false; // SE_SACL_PROTECTED set on the descriptor
    QList<AceInfo> sacl;        // system audit/alarm ACEs; capped, best-effort (see below)
    QString fileIdHex; // FILE_ID_128 as 32 hex chars; empty when unavailable
    bool isReparsePoint = false;
    quint32 reparseTag = 0;
    QString linkTarget; // symlink/junction target when reparse point, else empty
    QString finalPath;  // GetFinalPathNameByHandleW volume path (verbatim); empty on failure
};

// Security descriptor (owner/group/DACL, plus best-effort SACL) and link
// metadata for `path`.
// std::unexpected with a diagnostic message when the security descriptor
// cannot be read; individual link fields stay empty/zero on their own
// failures. The SACL read is a separate best-effort call: without
// SeSecurityPrivilege it fails and `saclPresent`/`sacl` stay false/empty
// rather than failing the whole query. Hard-link paths are enumerated by
// running the read-only system tool `fsutil hardlink list` (regular files
// only); a missing/failing fsutil likewise just leaves `hardLinkPaths`
// empty. Blocking (including that subprocess); callers on the UI thread
// must run it on a worker pool.
[[nodiscard]] std::expected<FileSecurityInfo, QString> fileSecurityInfo(const QString& path);

} // namespace fc::win
