#include "fccore/Settings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>

#include <algorithm>
#include <memory>

namespace fc {
namespace {

constexpr char defaultProfileName[] = "Default";
constexpr char profileFilePrefix[] = "FileCommander-";
constexpr char settingsFileBaseName[] = "FileCommander";
constexpr char settingsFileName[] = "FileCommander.ini";
constexpr char profileBootstrapFileName[] = "profile.txt";

QString configDirectory()
{
    // Portable layout: profiles and bootstrap live next to the executable.
    return QCoreApplication::applicationDirPath();
}

// Reads the first line of profile.txt. Missing or empty bootstrap files select
// the "Default" profile.
QString readBootstrapProfile()
{
    QFile file(Settings::profileBootstrapPath());
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
    {
        return QString::fromLatin1(defaultProfileName);
    }
    QString name = QString::fromUtf8(file.readLine()).trimmed();
    if (name.startsWith(QChar(0xFEFF)))
    {
        // Strip a UTF-8 byte order mark written by external editors.
        name.remove(0, 1);
    }
    return name.isEmpty() ? QString::fromLatin1(defaultProfileName) : Settings::sanitizeProfileName(name);
}

QString resolvedActiveProfile()
{
    // The application is always exe-local (see isPortableMode()); that no
    // longer forces the "Default" profile. profile.txt next to the
    // executable selects the active profile, missing/empty means "Default".
    return readBootstrapProfile();
}

std::unique_ptr<QSettings> createSettings(const QString& profile)
{
    const QString path = Settings::profileSettingsPath(profile);
    QDir().mkpath(QFileInfo(path).absolutePath());
    return std::make_unique<QSettings>(path, QSettings::IniFormat);
}

} // namespace

Settings& Settings::instance()
{
    static Settings settings;
    return settings;
}

Settings::~Settings() = default;

void Settings::initialize()
{
    const std::lock_guard lock(m_mutex);
    if (m_settings != nullptr)
    {
        return;
    }
    m_activeProfile = resolvedActiveProfile();
    m_settings = createSettings(m_activeProfile);
}

QVariant Settings::value(const QString& key, const QVariant& defaultValue) const
{
    const std::lock_guard lock(m_mutex);
    return m_settings != nullptr ? m_settings->value(key, defaultValue) : defaultValue;
}

void Settings::setValue(const QString& key, const QVariant& value)
{
    {
        const std::lock_guard lock(m_mutex);
        if (m_settings == nullptr)
        {
            return;
        }
        m_settings->setValue(key, value);
    }
    // Emit after unlocking: slots may re-enter value()/setValue().
    emit changed(key);
}

void Settings::remove(const QString& key)
{
    {
        const std::lock_guard lock(m_mutex);
        if (m_settings == nullptr)
        {
            return;
        }
        m_settings->remove(key);
    }
    emit changed(key);
}

QStringList Settings::keys(const QString& group) const
{
    const std::lock_guard lock(m_mutex);
    if (m_settings == nullptr)
    {
        return {};
    }
    m_settings->beginGroup(group);
    const QStringList result = m_settings->childKeys();
    m_settings->endGroup();
    return result;
}

void Settings::sync()
{
    const std::lock_guard lock(m_mutex);
    if (m_settings != nullptr)
    {
        m_settings->sync();
    }
}

QString Settings::activeProfile() const
{
    const std::lock_guard lock(m_mutex);
    return m_activeProfile.isEmpty() ? resolvedActiveProfile() : m_activeProfile;
}

QStringList Settings::availableProfiles() const
{
    // Stateless apart from the filesystem scan, but locked like every other
    // instance entry point so the threading contract stays uniform.
    const std::lock_guard lock(m_mutex);
    QStringList profiles{QString::fromLatin1(defaultProfileName)};
    const QDir directory(configDirectory());
    const QStringList files =
        directory.entryList(QStringList{QStringLiteral("FileCommander*.ini")}, QDir::Files, QDir::Name);
    for (const QString& file : files)
    {
        const QString baseName = QFileInfo(file).completeBaseName();
        if (baseName.compare(QLatin1String(settingsFileBaseName), Qt::CaseInsensitive) == 0)
        {
            // FileCommander.ini is the "Default" profile.
            continue;
        }
        QString name = baseName;
        if (baseName.startsWith(QLatin1String(profileFilePrefix), Qt::CaseInsensitive))
        {
            name = baseName.mid(QLatin1String(profileFilePrefix).size());
        }
        if (name.isEmpty() || profiles.contains(name, Qt::CaseInsensitive))
        {
            continue;
        }
        profiles.append(name);
    }

    if (profiles.size() > 1)
    {
        const QString first = profiles.first();
        QStringList rest = profiles.mid(1);
        std::sort(rest.begin(), rest.end(), [](const QString& left, const QString& right) {
            return left.compare(right, Qt::CaseInsensitive) < 0;
        });
        profiles = QStringList{first} + rest;
    }
    return profiles;
}

void Settings::setActiveProfile(const QString& name)
{
    const std::lock_guard lock(m_mutex);
    const QString profile = sanitizeProfileName(name);
    const QString path = profileBootstrapPath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
    {
        return;
    }
    file.write(profile.toUtf8() + '\n');

    // Remember the configured name so the UI can show it as active; the
    // settings themselves are reloaded after the next restart.
    m_activeProfile = profile;
}

QString Settings::profileBootstrapPath()
{
    return QDir(configDirectory()).filePath(QLatin1String(profileBootstrapFileName));
}

QString Settings::sanitizeProfileName(const QString& name)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
    {
        return QString::fromLatin1(defaultProfileName);
    }
    QString result = trimmed;
    for (qsizetype index = 0; index < result.size(); ++index)
    {
        const QChar character = result.at(index);
        if (!character.isLetterOrNumber() && character != u' ' && character != u'-'
            && character != u'_')
        {
            result[index] = u'_';
        }
    }
    return result;
}

QString Settings::profileSettingsPath(const QString& name)
{
    // Always exe-local: FileCommander.ini for "Default" and
    // FileCommander-<sanitized name>.ini otherwise, both next to the
    // executable. Nothing is read from or written to %APPDATA% etc.
    const QString profile = sanitizeProfileName(name);
    if (profile.compare(QLatin1String(defaultProfileName), Qt::CaseInsensitive) == 0)
    {
        return QDir(configDirectory()).filePath(QLatin1String(settingsFileName));
    }
    return QDir(configDirectory())
        .filePath(QLatin1String(profileFilePrefix) + profile + QStringLiteral(".ini"));
}

bool Settings::isPortableMode()
{
    // File Commander is fully portable by contract: all of its data lives
    // in the executable directory. This legacy predicate therefore always
    // returns true and no longer detects anything (previously it reported
    // whether FileCommander.ini existed next to the executable). Callers
    // must not use it to gate profile selection any more; it is retained
    // only so existing call sites keep compiling.
    return true;
}

QString Settings::dataDirectory()
{
    // All mutable data lives next to the executable (portable app).
    return configDirectory();
}

} // namespace fc
