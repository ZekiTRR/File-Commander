#pragma once

#include <QString>

#include <string_view>

namespace fc {

// UTF-16 view over a QString as wchar_t, matching Win32 LPCWSTR expectations
// without any conversion. Valid only while `text` is alive.
[[nodiscard]] std::wstring_view wideView(const QString& text) noexcept;

// Returns a path for kernel32-style wide APIs: native separators, and the
// \\?\ (or \\?\UNC\) extended-length prefix when the path is long.
[[nodiscard]] QString toWin32Path(const QString& path);

// Joins a directory and a child name with a single separator.
[[nodiscard]] QString joinPath(const QString& directory, const QString& name);

// True for drive roots ("C:/", "C:"), "/" and UNC share roots ("//server/share").
[[nodiscard]] bool isRootPath(const QString& path);

// Volume/share root for a path: "C:/" for "C:/a/b", "//server/share" for UNC.
[[nodiscard]] QString rootPathOf(const QString& path);

// Parent directory using '/' separators; returns the path itself for roots,
// and an empty string when there is no parent.
[[nodiscard]] QString parentDirectory(const QString& path);

} // namespace fc
