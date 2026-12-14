#pragma once

#include <QString>

#include <string_view>

namespace fc {

// UTF-16 view over a QString as wchar_t, matching Win32 LPCWSTR expectations
// without any conversion. Valid only while `text` is alive.
[[nodiscard]] std::wstring_view wideView(const QString& text) noexcept;

// Returns a path for kernel32-style wide APIs: native separators, and the
// \\?\ (or \\?\UNC\) extended-length prefix when the path is long.
// Only absolute paths (drive "C:\..." or UNC "\\server\share\...") are
// prefixed: the prefix is meaningless for relative, drive-relative
// ("C:file") and root-relative ("\file") paths, which are returned with
// native separators only, as are device paths ("\\.\...") and NT object
// paths ("\??\..."). An existing \\?\ prefix is kept as-is. Idempotent.
[[nodiscard]] QString toWin32Path(const QString& path);

// Forces the \\?\ form regardless of length, using the same rules as
// toWin32Path() for paths that cannot carry the prefix (relative,
// drive-relative, root-relative, device and NT paths are returned with
// native separators only). UNC paths become "\\?\UNC\server\share\...".
// Idempotent; an existing \\?\ prefix is kept as-is.
[[nodiscard]] QString toExtendedWin32Path(const QString& path);

// True when toWin32Path() would add the \\?\ prefix: an absolute drive or
// UNC path, not already prefixed/device/NT, longer than the MAX_PATH-safe
// threshold. Separators may be '/' or '\'.
[[nodiscard]] bool needsWin32ExtendedPrefix(const QString& path);

// True for "\\?\" / "\\?\UNC\" paths (either separator style, any case in
// the prefix). Device ("\\.\...") and NT ("\??\...") paths are different
// namespaces and return false.
[[nodiscard]] bool hasWin32ExtendedPrefix(const QString& path);

// Removes a \\?\ prefix, returning native separators:
// "\\?\C:\dir" -> "C:\dir", "\\?\UNC\server\share" -> "\\server\share".
// Paths without the prefix are returned with native separators unchanged.
[[nodiscard]] QString stripWin32ExtendedPrefix(const QString& path);

// Joins a directory and a child name with a single separator.
[[nodiscard]] QString joinPath(const QString& directory, const QString& name);

// True for drive roots ("C:/", "C:"), "/" and UNC share roots ("//server/share").
// A leading \\?\ (or \\?\UNC\) prefix is ignored, so extended forms of the
// same roots are recognised too.
[[nodiscard]] bool isRootPath(const QString& path);

// Volume/share root for a path: "C:/" for "C:/a/b", "//server/share" for UNC.
// A leading \\?\ (or \\?\UNC\) prefix is ignored.
[[nodiscard]] QString rootPathOf(const QString& path);

// Parent directory using '/' separators; returns the path itself for roots,
// and an empty string when there is no parent. A leading \\?\ (or
// \\?\UNC\) prefix is ignored; the result never carries it.
[[nodiscard]] QString parentDirectory(const QString& path);

// True when `path` is `directory` itself or lies underneath it. Comparison
// is case-insensitive and accepts either separator (Windows semantics).
// Scheme URLs ("archive://", "ftp://", ...) are compared textually so their
// "//" survives; local paths are cleaned first ("a/../b" is resolved).
[[nodiscard]] bool isPathInsideOrEqual(const QString& path, const QString& directory);

// Like isPathInsideOrEqual(), but excludes the equal case: true only for a
// proper descendant. This is the check that prevents copying or moving a
// directory into itself.
[[nodiscard]] bool isPathInside(const QString& path, const QString& directory);

// Drops the password from URL-style userinfo while keeping the rest intact:
// "ftp://user:secret@host/dir" -> "ftp://user@host/dir". Used before a path
// is displayed or persisted; plain local paths are returned unchanged.
[[nodiscard]] QString redactUrlPassword(const QString& path);

} // namespace fc
