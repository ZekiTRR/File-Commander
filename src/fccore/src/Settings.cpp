#include "fccore/Settings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>

namespace fc {
namespace {

std::unique_ptr<QSettings> createSettings()
{
    const QString portableFile =
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("FileCommander.ini"));
    QString path = portableFile;
    if (!QFileInfo::exists(portableFile))
    {
        const QString directory = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
        QDir().mkpath(directory);
        path = QDir(directory).filePath(QStringLiteral("FileCommander.ini"));
    }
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
    if (!m_settings)
    {
        m_settings = createSettings();
    }
}

QVariant Settings::value(const QString& key, const QVariant& defaultValue) const
{
    return m_settings != nullptr ? m_settings->value(key, defaultValue) : defaultValue;
}

void Settings::setValue(const QString& key, const QVariant& value)
{
    if (m_settings == nullptr)
    {
        return;
    }
    m_settings->setValue(key, value);
    emit changed(key);
}

QStringList Settings::keys(const QString& group) const
{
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
    if (m_settings != nullptr)
    {
        m_settings->sync();
    }
}

} // namespace fc
