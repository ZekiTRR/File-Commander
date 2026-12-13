#pragma once

#include "fcwin/VfsProvider.h"

#include <QByteArray>
#include <QString>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <vector>

namespace fc::win {

// Predefined hive a RegistryProvider is bound to. Part of the provider's
// write-protection decision (see below).
enum class RegistryHiveKind
{
    Unknown,
    LocalMachine, // HKLM
    CurrentUser,  // HKCU
    ClassesRoot,  // HKCR
    Users,        // HKU
    CurrentConfig // HKCC
};

// Windows Registry provider.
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
// name "(default)" so that the panel's path joining keeps working; the
// value-name mapping "(default)" (any letter case) -> unnamed applies to
// readFile/writeFile/removePath/renamePath alike. Note the inherent
// collision: a value genuinely named "(default)" is indistinguishable
// from the unnamed one, and a path naming both a value and a subkey of
// the same leaf is reported as ambiguous by the mutating operations.
//
// readFile treats the last path segment as the value name and the rest as
// its subkey, and converts the data to text for most types: REG_SZ and
// REG_EXPAND_SZ decode as UTF-16LE (terminated at the first NUL),
// REG_MULTI_SZ decodes as UTF-16LE with its entries joined by '\n',
// REG_DWORD/REG_QWORD render as decimal ASCII (no trailing newline), and
// REG_BINARY, REG_NONE and every other type return their raw bytes.
// Per the unified VfsProvider contract, a positive maxBytes is a hard
// cap: a converted result larger than maxBytes is an error, not a
// truncation.
//
// Writes (writeFile/makeDirectory/removePath/renamePath) are guarded by
// hive: HKCU is writable; HKU is writable only inside the current user's
// own SID branch; HKLM, HKCR and HKCC writes fail with an explicit
// "registry write refused" error, so this provider can never modify
// system hives even when elevated. OS ACLs still apply on top of this.
//   * writeFile(path, data): the parent subkey must already exist. An
//     existing value keeps its type and `data` is encoded back
//     (UTF-16LE+NUL for REG_SZ/REG_EXPAND_SZ, '\n'-split for
//     REG_MULTI_SZ, decimal parse for REG_DWORD/REG_QWORD/
//     REG_DWORD_BIG_ENDIAN, raw bytes otherwise); an unparsable numeric
//     payload is an error and nothing is written. A new value is created
//     as REG_BINARY with the raw bytes.
//   * makeDirectory(path): RegCreateKeyEx semantics - intermediate keys
//     are created and an already-existing key is success.
//   * removePath(path, recursive): deletes a value, or a subkey. Without
//     `recursive` a subkey holding subkeys is refused; with it the whole
//     subtree (values included) is deleted. The hive root is refused.
//   * renamePath(from, to): values are copied raw (type and bytes) and
//     the source deleted; subkeys are copied as a subtree (values raw)
//     and the source tree deleted only after a complete copy, with the
//     destination cleaned up on copy failure. Moving a key into its own
//     subtree and overwriting an existing destination are refused;
//     renaming a path onto itself is a no-op. REG_LINK values refuse to
//     be copied. Other registry failures report "registry error <code>".
// An authority whose hive is not recognised yields a provider whose
// operations fail with "unknown hive".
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

    [[nodiscard]] RegistryHiveKind hiveKind() const noexcept { return hiveKind_; }

private:
    // Explicit refusal text when a write to `segments` (full provider path
    // of the target) is not permitted for this hive; nullopt = allowed.
    [[nodiscard]] std::optional<QString> writeRefusalFor(const QStringList& segments) const;

    void* hiveRoot_ = nullptr; // Predefined HKEY (never closed), or nullptr when hiveValid_ is false.
    bool hiveValid_ = false;
    RegistryHiveKind hiveKind_ = RegistryHiveKind::Unknown;
};

// Creates a registry provider bound to the hive named by `authority`
// (e.g. "registry://HKLM"). Never returns nullptr; an unrecognised hive
// produces a provider that reports "unknown hive" from its operations.
[[nodiscard]] std::unique_ptr<VfsProvider> createRegistryProvider(const QString& authority);

} // namespace fc::win
