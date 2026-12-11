#pragma once

#include "fcwin/FileOps.h"

#include <QString>

namespace fc::win {

struct ShortcutOptions
{
    QString workingDirectory;
    QString arguments;
    QString description;
    QString iconPath;
    int iconIndex = 0;
};

// Creates a .lnk at linkPath pointing at targetPath through IShellLinkW.
// The parent directory of linkPath must already exist.
std::expected<void, FileOpError> createShortcut(const QString& targetPath,
                                                const QString& linkPath,
                                                const ShortcutOptions& options = {});

// Loads a .lnk and returns its target path; a relative target is resolved
// against the link's own directory.
std::expected<QString, FileOpError> resolveShortcut(const QString& linkPath);

} // namespace fc::win
