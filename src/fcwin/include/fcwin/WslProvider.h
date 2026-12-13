#pragma once

#include "fcwin/VfsProvider.h"

#include <QByteArray>
#include <QString>

#include <cstdint>
#include <expected>
#include <memory>
#include <vector>

namespace fc::win {

// Windows Subsystem for Linux provider: a thin delegation to the local
// filesystem by UNC path, with no WSL-specific protocol code of its own.
//
// `authority` is the distribution name ("wsl://Ubuntu"). The
// provider-relative paths handed to the methods are paths inside that
// distribution's root filesystem: "/home/user/file". "" and "/" address
// the distribution root. With no distribution in the authority
// ("wsl://" / "wsl:///Ubuntu/..."), "" and "/" list the installed
// distributions under \\wsl.localhost and the first path segment names
// the distribution instead.
//
//   wsl://<distro>/<path>  ->  \\wsl.localhost\<distro>\<path>
//
// (The legacy \\wsl$\ alias is deliberately not used; \\wsl.localhost is
// the supported spelling.) All operations delegate synchronously to
// WinAPI/QFile on that UNC path, so the distribution must be installed;
// the UNC access itself starts it on demand, exactly like Explorer.
//
// readFile follows the unified VfsProvider contract with a documented
// 512 MiB safety cap when maxBytes == 0 (use readRange() for larger files,
// which is overridden here with a native seek). A positive maxBytes is a
// hard cap: exceeding it is an error, never a truncation.
//
// Limitations:
//   * The UNC root and distribution roots themselves cannot be removed or
//     renamed, and the UNC root cannot be created.
//   * Timeout: like the SMB provider, there is no application-level
//     cancellable timeout for local UNC I/O in fcwin and none is faked;
//     operations are synchronous WinAPI/QFile calls bounded only by the
//     OS redirector, run on worker threads by callers.
//   * ".." segments are rejected; a distribution name containing a path
//     separator cannot be addressed (WSL distribution names with spaces
//     work, as the authority is taken verbatim up to the first '/').
//   * Linux permissions, symlinks and ownership surface through the UNC
//     share as Windows presents them; no translation is attempted.
class WslProvider final : public VfsProvider
{
public:
    explicit WslProvider(const QString& authority);
    ~WslProvider() override = default;

    WslProvider(const WslProvider&) = delete;
    WslProvider& operator=(const WslProvider&) = delete;

    [[nodiscard]] std::expected<std::vector<VfsEntryInfo>, QString> listDirectory(const QString& path) override;
    [[nodiscard]] std::expected<QByteArray, QString> readFile(const QString& path,
                                                              std::uint64_t maxBytes = 0) override;
    // Native ranged read: seeks in the local UNC file, so arbitrarily large
    // files stream without hitting readFile's whole-file cap.
    [[nodiscard]] std::expected<QByteArray, QString> readRange(const QString& path, std::uint64_t offset,
                                                               std::uint64_t length) override;
    [[nodiscard]] std::expected<void, QString> writeFile(const QString& path, const QByteArray& data) override;
    [[nodiscard]] std::expected<void, QString> makeDirectory(const QString& path) override;
    [[nodiscard]] std::expected<void, QString> removePath(const QString& path, bool recursive) override;
    [[nodiscard]] std::expected<void, QString> renamePath(const QString& from, const QString& to) override;

    // Distribution bound at construction ("" when the authority named none;
    // then the first path segment of each operation names the distribution,
    // and "" / "/" list \\wsl.localhost).
    [[nodiscard]] const QString& distro() const noexcept { return m_distro; }

private:
    QString m_distro;
};

// Creates a WSL provider bound to `authority` ("wsl://Ubuntu", or "wsl://"
// for the distribution-listing form). Never returns nullptr.
[[nodiscard]] std::unique_ptr<VfsProvider> createWslProvider(const QString& authority);

} // namespace fc::win
