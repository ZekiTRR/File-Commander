#include "fcui/ThemeManager.h"

#include "fccore/Settings.h"

#include <QApplication>
#include <QFont>
#include <QGuiApplication>
#include <QPalette>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>

namespace fc {
namespace {

QString g_nativeStyle;
Theme g_currentTheme = Theme::System;
bool g_initialized = false;

QPalette darkPalette()
{
    QPalette palette;
    palette.setColor(QPalette::Window, QColor(53, 53, 53));
    palette.setColor(QPalette::WindowText, QColor(220, 220, 220));
    palette.setColor(QPalette::Base, QColor(35, 35, 35));
    palette.setColor(QPalette::AlternateBase, QColor(45, 45, 45));
    palette.setColor(QPalette::ToolTipBase, QColor(35, 35, 35));
    palette.setColor(QPalette::ToolTipText, QColor(220, 220, 220));
    palette.setColor(QPalette::Text, QColor(220, 220, 220));
    palette.setColor(QPalette::Button, QColor(53, 53, 53));
    palette.setColor(QPalette::ButtonText, QColor(220, 220, 220));
    palette.setColor(QPalette::BrightText, Qt::red);
    palette.setColor(QPalette::Link, QColor(90, 160, 255));
    palette.setColor(QPalette::Highlight, QColor(38, 79, 120));
    palette.setColor(QPalette::HighlightedText, Qt::white);
    palette.setColor(QPalette::PlaceholderText, QColor(150, 150, 150));
    palette.setColor(QPalette::Disabled, QPalette::Text, QColor(120, 120, 120));
    palette.setColor(QPalette::Disabled, QPalette::WindowText, QColor(120, 120, 120));
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(120, 120, 120));
    palette.setColor(QPalette::Disabled, QPalette::Highlight, QColor(70, 70, 70));
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, QColor(160, 160, 160));
    return palette;
}

bool isDark(Theme theme)
{
    if (theme == Theme::Dark)
    {
        return true;
    }
    if (theme == Theme::Light)
    {
        return false;
    }
    return QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark;
}

} // namespace

void ThemeManager::initialize()
{
    if (g_initialized)
    {
        return;
    }
    g_initialized = true;
    g_nativeStyle = QApplication::style()->objectName();

    // Follow the OS while the user keeps the System theme.
    QObject::connect(QGuiApplication::styleHints(),
                     &QStyleHints::colorSchemeChanged,
                     qApp,
                     [] { apply(g_currentTheme); });
}

void ThemeManager::apply(Theme theme)
{
    g_currentTheme = theme;
    if (isDark(theme))
    {
        if (QApplication::style()->objectName().compare(QStringLiteral("fusion"), Qt::CaseInsensitive) != 0)
        {
            QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
        }
        QApplication::setPalette(darkPalette());
    }
    else
    {
        if (!g_nativeStyle.isEmpty() && QApplication::style()->objectName() != g_nativeStyle)
        {
            QApplication::setStyle(QStyleFactory::create(g_nativeStyle));
        }
        QApplication::setPalette(QApplication::style()->standardPalette());
    }
}

void ThemeManager::applyFont(const QString& family, int pointSize)
{
    if (family.isEmpty() || pointSize <= 0)
    {
        return;
    }
    QApplication::setFont(QFont(family, pointSize));
}

void ThemeManager::applyFromSettings()
{
    const Settings& settings = Settings::instance();
    apply(fromString(settings.value(QLatin1String(settingsKey::appearanceTheme), QStringLiteral("system")).toString()));
    applyFont(settings.value(QLatin1String(settingsKey::appearanceFontFamily)).toString(),
              settings.value(QLatin1String(settingsKey::appearanceFontSize), 0).toInt());
}

Theme ThemeManager::fromString(const QString& text)
{
    if (text == QStringLiteral("light"))
    {
        return Theme::Light;
    }
    if (text == QStringLiteral("dark"))
    {
        return Theme::Dark;
    }
    return Theme::System;
}

QString ThemeManager::toString(Theme theme)
{
    switch (theme)
    {
    case Theme::Light:
        return QStringLiteral("light");
    case Theme::Dark:
        return QStringLiteral("dark");
    case Theme::System:
        break;
    }
    return QStringLiteral("system");
}

} // namespace fc
