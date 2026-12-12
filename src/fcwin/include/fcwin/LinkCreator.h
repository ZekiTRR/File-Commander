#pragma once

#include <QString>

#include <expected>

namespace fc::win {

// Creates a symbolic link at `linkPath` pointing at `targetPath`
// (CreateSymbolicLinkW; `directory` selects SYMBOLIC_LINK_FLAG_DIRECTORY).
// The parent directory of `linkPath` must already exist and `linkPath`
// itself must not exist. `targetPath` is stored verbatim apart from
// separator conversion, so a relative target stays relative.
[[nodiscard]] std::expected<void, QString> createSymlink(const QString& linkPath,
                                                       const QString& targetPath,
                                                       bool directory);

// Creates a junction at `linkPath` pointing at `targetDirectory`
// (FSCTL_SET_REPARSE_POINT with IO_REPARSE_TAG_MOUNT_POINT and substitute
// name "\??\<targetDirectory>"). The parent directory of `linkPath` must
// already exist; an existing empty directory at `linkPath` is reused,
// otherwise it is created here (and removed again if creation fails).
// A relative `targetDirectory` is resolved against the current directory.
[[nodiscard]] std::expected<void, QString> createJunction(const QString& linkPath,
                                                          const QString& targetDirectory);

// Creates a hard link at `linkPath` to the existing file `targetPath`
// (CreateHardLinkW). Both paths must be on the same volume.
[[nodiscard]] std::expected<void, QString> createHardLink(const QString& linkPath,
                                                          const QString& targetPath);

} // namespace fc::win
