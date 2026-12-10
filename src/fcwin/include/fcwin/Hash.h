#pragma once

#include <QString>

#include <expected>

namespace fc::win {

struct HashError
{
    unsigned long code = 0;
    QString message;
};

// Computes the lowercase hexadecimal digest of one file with Windows CNG
// (BCrypt). `algorithm` is "MD5", "SHA1", "SHA256" or "SHA512" (case-insensitive).
// Blocking; callers on the UI thread must run it on a worker pool.
[[nodiscard]] std::expected<QString, HashError> hashFile(const QString& path, const QString& algorithm);

} // namespace fc::win
