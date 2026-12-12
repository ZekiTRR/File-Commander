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
inline constexpr char navigationBookmarks[] = "navigation/bookmarks";
inline constexpr char navigationPinned[] = "navigation/pinned";
inline constexpr char navigationRecent[] = "navigation/recent";
inline constexpr char previewCommand[] = "preview/command";
} // namespace settingsKey

// Application settings in INI format.
//
// Portable mode is used automatically when a FileCommander.ini file exists next
// to the executable. Portable mode takes priority over configuration profiles
// and always uses the "Default" profile stored in that file next to the
// executable; profile.txt is ignored in portable mode.
//
// Configuration profiles (non-portable mode only): settings live in
// QStandardPaths::AppConfigLocation. The "Default" profile uses
// FileCommander.ini there (backward compatible with existing installations);
// any other profile uses FileCommander-<sanitized name>.ini. The active profile
// is bootstrapped from profile.txt in the same directory (first line = profile
// name; a missing or empty file selects "Default"). Switching profiles only
// writes profile.txt: the new profile's settings are loaded on the next
// application start, so FileCommander must be restarted to apply a change.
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

    // Name of the currently configured profile ("Default" when nothing else is
    // selected, and always "Default" in portable mode).
    [[nodiscard]] QString activeProfile() const;

    // "Default" plus every profile INI file found in AppConfigLocation.
    [[nodiscard]] QStringList availableProfiles() const;

    // Writes profile.txt. The change takes effect after an application
    // restart; settings already loaded in this session are not replaced.
    void setActiveProfile(const QString& name);

    // AppConfigLocation/profile.txt, the small bootstrap file that stores the
    // active profile name.
    [[nodiscard]] static QString profileBootstrapPath();

    // Directory holding mutable per-user data files (operation history and
    // queue snapshots): always the executable folder (portable layout).
    [[nodiscard]] static QString dataDirectory();

    // Profile names are used in file names. Letters, digits, spaces, '-' and
    // '_' are kept; every other character is replaced with '_'. An empty name
    // becomes "Default".
    [[nodiscard]] static QString sanitizeProfileName(const QString& name);

    // INI file for a profile: FileCommander.ini for "Default" and
    // FileCommander-<sanitized name>.ini otherwise, both in AppConfigLocation.
    // In portable mode the "Default" profile resolves to the
    // FileCommander.ini next to the executable.
    [[nodiscard]] static QString profileSettingsPath(const QString& name);

    // True when a FileCommander.ini exists next to the executable.
    [[nodiscard]] static bool isPortableMode();

signals:
    void changed(const QString& key);

private:
    Settings() = default;

    std::unique_ptr<QSettings> m_settings;
    QString m_activeProfile;
    // Guards m_settings/m_activeProfile: value() is called from worker
    // threads (e.g. RarBackend) while the GUI thread writes constantly.
    // Recursive because changed() slots may re-enter value()/setValue().
    mutable std::recursive_mutex m_mutex;
};

} // namespace fc
