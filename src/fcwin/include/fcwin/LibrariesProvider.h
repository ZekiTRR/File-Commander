#pragma once

#include "fcwin/VfsProvider.h"

#include <QByteArray>
#include <QString>

#include <cstdint>
#include <expected>
#include <memory>
#include <vector>

namespace fc::win {

// Windows Libraries provider (read-only), backed by IShellLibrary.
//
// `authority` is the library name ("libraries://Documents"). The
// provider-relative paths handed to the methods are paths inside that
// library: "/sub/file". "" and "/" address the library root. With no
// library in the authority ("libraries://" / "libraries:///Documents/..."),
// "" and "/" list the libraries themselves and the first path segment
// names the library instead. A library is addressed by its display name
// or, equivalently, by the base name of its .library-ms file (for the
// built-in libraries those coincide: Documents, Music, Pictures, Videos).
//
// A library's content is the union of its folders (IShellLibrary
// GetFolders, filesystem folders only): listing merges every folder
// location, subdirectories present in several locations merge into one
// entry (and merge again at deeper levels), and for a file present in
// several locations the first library folder wins. Reading resolves the
// same way, so copying a file or folder out of a library through
// list/read works exactly like copying from any other provider.
//
// Limitations:
//   * Read-only by design: writeFile/makeDirectory/removePath/renamePath
//     always fail with an explicit read-only error. Nothing in a library
//     (or in the library definition) is ever modified through this
//     provider; use the library's real folders for writes.
//   * Only filesystem folders of a library surface; virtual/storage items
//     (search connectors, media devices) are skipped, as are library
//     folders that GetDisplayName(SIGDN_FILESYSPATH) cannot resolve.
//     The default save folder is a write concept and is ignored.
//   * Library definitions are the *.library-ms files of the user's
//     Libraries known folder, loaded through IShellLibrary on a STA COM
//     thread; a library that fails to load is skipped in the root listing
//     and reports "library not found" when addressed directly.
//   * ".." segments are rejected; paths never escape the addressed
//     library (the bound library, or the one named by the first segment
//     in the authority-less form).
class LibrariesProvider final : public VfsProvider
{
public:
    explicit LibrariesProvider(const QString& authority);
    ~LibrariesProvider() override = default;

    LibrariesProvider(const LibrariesProvider&) = delete;
    LibrariesProvider& operator=(const LibrariesProvider&) = delete;

    [[nodiscard]] std::expected<std::vector<VfsEntryInfo>, QString> listDirectory(const QString& path) override;
    [[nodiscard]] std::expected<QByteArray, QString> readFile(const QString& path,
                                                              std::uint64_t maxBytes = 0) override;
    // Native ranged read against the first library folder holding the file.
    [[nodiscard]] std::expected<QByteArray, QString> readRange(const QString& path, std::uint64_t offset,
                                                               std::uint64_t length) override;
    [[nodiscard]] std::expected<void, QString> writeFile(const QString& path, const QByteArray& data) override;
    [[nodiscard]] std::expected<void, QString> makeDirectory(const QString& path) override;
    [[nodiscard]] std::expected<void, QString> removePath(const QString& path, bool recursive) override;
    [[nodiscard]] std::expected<void, QString> renamePath(const QString& from, const QString& to) override;

    // Library bound at construction ("" when the authority named none;
    // then "" / "/" list the libraries and each operation's first path
    // segment names the library).
    [[nodiscard]] const QString& libraryName() const noexcept { return m_libraryName; }

private:
    QString m_libraryName;
};

// Creates a Libraries provider bound to `authority`
// ("libraries://Documents", or "libraries://" for the listing form).
// Never returns nullptr.
[[nodiscard]] std::unique_ptr<VfsProvider> createLibrariesProvider(const QString& authority);

} // namespace fc::win
