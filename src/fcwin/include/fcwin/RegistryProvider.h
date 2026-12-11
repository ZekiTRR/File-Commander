#pragma once

#include "fcwin/VfsProvider.h"

#include <QByteArray>
#include <QString>

#include <cstdint>
#include <expected>
#include <memory>
#include <vector>

namespace fc::win {

// Read-only Windows Registry provider.
//
// `authority` looks like "registry://HKLM" (HKCU, HKCR, HKU and HKCC are
// accepted the same way, case-insensitively, as are the long
// HKEY_LOCAL_MACHINE-style names; a bare "HKLM" without the scheme works
// too). The provider is bound to that predefined hive root, and the
// provider-relative paths handed to the methods are subkey paths with '/'
// separators, e.g. "/SOFTWARE/Microsoft/Windows". "" and "/" address the
// hive root itself, listing its top-level keys and values.
//
// A subkey lists as a directory entry (size 0, FILE_ATTRIBUTE_DIRECTORY);
// a value lists as a regular file entry whose size is the raw data size
// of the value (modifiedTicks and attributes are 0), in registry
// enumeration order. The unnamed "(Default)" value is reported under the
// name "(default)" so that the panel's path joining keeps working;
// readFile maps "(default)" (in any letter case) back to the unnamed
// value. Note the inherent collision: a value genuinely named "(default)"
// is indistinguishable from the unnamed one and reads as the unnamed one.
//
// readFile treats the last path segment as the value name and the rest as
// its subkey, and converts the data to text for most types: REG_SZ and
// REG_EXPAND_SZ decode as UTF-16LE (terminated at the first NUL),
// REG_MULTI_SZ decodes as UTF-16LE with its entries joined by '\n',
// REG_DWORD/REG_QWORD render as decimal ASCII (no trailing newline), and
// REG_BINARY, REG_NONE and every other type return their raw bytes. When
// maxBytes is non-zero the converted result is truncated to that many
// bytes.
//
// The provider never writes: writeFile, makeDirectory, removePath and
// renamePath all fail with "registry provider is read-only". An authority
// whose hive is not recognised yields a provider whose read operations
// fail with "unknown hive"; other registry failures report
// "registry error <code>".
class RegistryProvider final : public VfsProvider
{
public:
    explicit RegistryProvider(const QString& authority);
    ~RegistryProvider() override = default;

    RegistryProvider(const RegistryProvider&) = delete;
    RegistryProvider& operator=(const RegistryProvider&) = delete;

    [[nodiscard]] std::expected<std::vector<VfsEntryInfo>, QString> listDirectory(const QString& path) override;
    [[nodiscard]] std::expected<QByteArray, QString> readFile(const QString& path,
                                                              std::uint64_t maxBytes = 0) override;
    [[nodiscard]] std::expected<void, QString> writeFile(const QString& path, const QByteArray& data) override;
    [[nodiscard]] std::expected<void, QString> makeDirectory(const QString& path) override;
    [[nodiscard]] std::expected<void, QString> removePath(const QString& path, bool recursive) override;
    [[nodiscard]] std::expected<void, QString> renamePath(const QString& from, const QString& to) override;

private:
    void* hiveRoot_ = nullptr; // Predefined HKEY (never closed), or nullptr when hiveValid_ is false.
    bool hiveValid_ = false;
};

// Creates a read-only registry provider bound to the hive named by
// `authority` (e.g. "registry://HKLM"). Never returns nullptr; an
// unrecognised hive produces a provider that reports "unknown hive" from
// its read operations.
[[nodiscard]] std::unique_ptr<VfsProvider> createRegistryProvider(const QString& authority);

} // namespace fc::win
