#pragma once

#include <QString>

namespace fc::win {

// Per-user (HKCU) Windows Explorer integration: adds the FileCommander verb
// for directories and folders and redirects the Explorer "open new window"
// shell command through FileCommander. All changes are backed up before the
// first modification so that apply(false) can restore the original state.
class ExplorerIntegration final {
public:
    // enabled=true: installs the integration. enabled=false: rolls it back and
    // restores the original values. Idempotent. error can be nullptr.
    static bool apply(bool enabled, const QString& executablePath, QString* error = nullptr);
    static bool isInstalled();
    static QString verbName(); // "FileCommander"
    static bool isShellNamespacePath(const QString& path);
    static bool openInSystemExplorer(const QString& path);
};

} // namespace fc::win
