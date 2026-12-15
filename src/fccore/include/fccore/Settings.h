#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <mutex>

#include <memory>

class QSettings;

namespace fc {

// Well-known settings keys.
namespace settingsKey {
inline constexpr char appearanceTheme[] = "appearance/theme";
inline constexpr char appearanceFontFamily[] = "appearance/fontFamily";
inline constexpr char appearanceFontSize[] = "appearance/fontSize";
inline constexpr char behaviorShowHidden[] = "behavior/showHidden";
inline constexpr char behaviorConfirmPermanentDelete[] = "behavior/confirmPermanentDelete";
inline constexpr char behaviorIndexFiles[] = "behavior/indexFiles";
inline constexpr char behaviorCountFolderSizes[] = "behavior/countFolderSizes";
inline constexpr char behaviorExactFileSizes[] = "behavior/exactFileSizes";
inline constexpr char behaviorShowNavButtons[] = "behavior/showNavButtons";
inline constexpr char behaviorShowRefreshButton[] = "behavior/showRefreshButton";
inline constexpr char behaviorShowTreeButton[] = "behavior/showTreeButton";
inline constexpr char navigationBookmarks[] = "navigation/bookmarks";
inline constexpr char navigationPinned[] = "navigation/pinned";
inline constexpr char navigationRecent[] = "navigation/recent";
inline constexpr char previewCommand[] = "preview/command";
inline constexpr char editorCommand[] = "editor/command";
inline constexpr char explorerIntegration[] = "integration/explorerIntegration";
inline constexpr char dialogTabBar[] = "integration/dialogTabBar";
inline constexpr char explorerOpenMode[] = "integration/explorerOpenMode";
} // namespace settingsKey

// Application settings in INI format.
//
// File Commander is fully portable: ALL of its data -- settings, profiles
// and mutable data files -- lives in the executable directory (or
// subdirectories of it). Nothing is ever read from or written to
// %APPDATA%/%LOCALAPPDATA% (no per-user standard config/data locations),
// and there is no migration from any historical AppData-based layout:
// the exe-local layout starts from a clean slate.
//
// Profiles are INI files next to the executable: FileCommander.ini for the
// "Default" profile and FileCommander-<sanitized name>.ini for any other.
// The active profile is bootstrapped from profile.txt in the same directory
// (first line = profile name; a missing or empty file selects "Default").
// Switching profiles only writes profile.txt: the new profile's settings
// are loaded on the next application start, so FileCommander must be
// restarted to apply a change.
class Settings final : public QObject
{
    Q_OBJECT

public:
    static Settings& instance();

    ~Settings() override;

    void initialize();
    [[nodiscard]] QVariant value(const QString& key, const QVariant& defaultValue = {}) const;
    void setValue(const QString& key, const QVariant& value);
    void remove(const QString& key);
    [[nodiscard]] QStringList keys(const QString& group) const;
    void sync();

    // Name of the currently configured profile ("Default" when profile.txt
    // next to the executable is missing or empty).
    [[nodiscard]] QString activeProfile() const;

    // "Default" plus every FileCommander*.ini profile file found next to
    // the executable.
    [[nodiscard]] QStringList availableProfiles() const;

    // Writes profile.txt. The change takes effect after an application
    // restart; settings already loaded in this session are not replaced.
    void setActiveProfile(const QString& name);

    // <exe dir>/profile.txt, the small bootstrap file that stores the
    // active profile name.
    [[nodiscard]] static QString profileBootstrapPath();

    // Directory holding mutable per-user data files (operation history and
    // queue snapshots): always the executable folder (portable layout).
    [[nodiscard]] static QString dataDirectory();

    // Profile names are used in file names. Letters, digits, spaces, '-' and
    // '_' are kept; every other character is replaced with '_'. An empty name
    // becomes "Default".
    [[nodiscard]] static QString sanitizeProfileName(const QString& name);

    // INI file for a profile, always next to the executable:
    // FileCommander.ini for "Default" and FileCommander-<sanitized name>.ini
    // otherwise.
    [[nodiscard]] static QString profileSettingsPath(const QString& name);

    // Always true. File Commander is fully portable by contract (everything
    // lives in the executable directory), so this legacy predicate no longer
    // detects anything. It is retained for existing callers only; do not use
    // it to gate profile selection.
    [[nodiscard]] static bool isPortableMode();

signals:
    void changed(const QString& key);

private:
    Settings() = default;

    std::unique_ptr<QSettings> m_settings;
    QString m_activeProfile;
    // Guards m_settings/m_activeProfile: value() is called from worker
    // threads (e.g. RarBackend) while the GUI thread writes constantly, and
    // QSettings itself must not be touched concurrently. The mutex is
    // recursive, and changed() is emitted after unlocking (see setValue()),
    // so slots may safely re-enter value()/setValue().
    mutable std::recursive_mutex m_mutex;
};

} // namespace fc
