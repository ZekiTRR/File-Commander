#pragma once

#include <QObject>
#include <QString>
#include <QVariant>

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
inline constexpr char navigationBookmarks[] = "navigation/bookmarks";
inline constexpr char navigationRecent[] = "navigation/recent";
inline constexpr char previewCommand[] = "preview/command";
} // namespace settingsKey

// Application settings in INI format. Portable mode is used automatically
// when a FileCommander.ini file exists next to the executable.
class Settings final : public QObject
{
    Q_OBJECT

public:
    static Settings& instance();

    ~Settings() override;

    void initialize();
    [[nodiscard]] QVariant value(const QString& key, const QVariant& defaultValue = {}) const;
    void setValue(const QString& key, const QVariant& value);
    [[nodiscard]] QStringList keys(const QString& group) const;
    void sync();

signals:
    void changed(const QString& key);

private:
    Settings() = default;

    std::unique_ptr<QSettings> m_settings;
};

} // namespace fc
