#pragma once

#include <QString>

#include <optional>

namespace fc::win {

// Owner of `path` as "DOMAIN\user", or just "user" when the domain is empty
// or equals the local computer name. std::nullopt on any failure.
[[nodiscard]] std::optional<QString> fileOwner(const QString& path);

struct FileVersionMetadata
{
    QString company;
    QString product;
    QString description;
    QString version;
    QString originalFilename;
};

// StringFileInfo fields of the file's version resource. std::nullopt when
// the file has no version resource (or it cannot be read).
[[nodiscard]] std::optional<FileVersionMetadata> fileVersion(const QString& path);

// Lowercase hexadecimal SHA-256 digest of the file contents (BCrypt,
// streamed). std::nullopt on any failure. Blocking: callers on the UI
// thread must run it on a worker pool.
[[nodiscard]] std::optional<QString> fileSha256(const QString& path);

} // namespace fc::win
