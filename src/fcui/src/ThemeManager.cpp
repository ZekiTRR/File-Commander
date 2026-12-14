#include "fcui/ThemeManager.h"

#include "fccore/Settings.h"

#include <QApplication>
#include <QColor>
#include <QFont>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QPalette>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>

namespace fc {
namespace {

// Settings key holding the JSON palette used by Theme::Custom. Kept here
// because Settings.h only lists keys needed outside the UI layer.
constexpr char customPaletteKey[] = "appearance/customPaletteV1";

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
    return QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark;
}

void applyFusionStyle()
{
    if (QApplication::style()->objectName().compare(QStringLiteral("fusion"), Qt::CaseInsensitive) != 0)
    {
        QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    }
}

QColor paletteColor(const QJsonObject& palette, const char* key)
{
    return QColor(palette.value(QLatin1String(key)).toString());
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
    if (theme == Theme::Custom)
    {
        // The palette comes from applyCustom(); a bare theme switch keeps it.
        return;
    }
    if (isDark(theme))
    {
        applyFusionStyle();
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

void ThemeManager::applyCustom(const QJsonObject& palette)
{
    g_currentTheme = Theme::Custom;
    applyFusionStyle();

    // Start from the dark palette so missing keys stay readable.
    QPalette result = darkPalette();
    const auto setRole = [&palette, &result](QPalette::ColorRole role, const char* key) {
        const QColor color = paletteColor(palette, key);
        if (color.isValid())
        {
            result.setColor(role, color);
        }
    };
    const auto setDisabledRole = [&palette, &result](QPalette::ColorRole role, const char* key) {
        const QColor color = paletteColor(palette, key);
        if (color.isValid())
        {
            result.setColor(QPalette::Disabled, role, color);
        }
    };

    setRole(QPalette::Window, "window");
    setRole(QPalette::WindowText, "windowText");
    setRole(QPalette::Base, "base");
    setRole(QPalette::AlternateBase, "alternateBase");
    setRole(QPalette::Text, "text");
    setRole(QPalette::Button, "button");
    setRole(QPalette::ButtonText, "buttonText");
    setRole(QPalette::BrightText, "brightText");
    setRole(QPalette::Highlight, "highlight");
    setRole(QPalette::HighlightedText, "highlightedText");
    setRole(QPalette::ToolTipBase, "tooltipBase");
    setRole(QPalette::ToolTipText, "tooltipText");
    setRole(QPalette::Link, "link");
    setRole(QPalette::PlaceholderText, "placeholderText");

    setDisabledRole(QPalette::Text, "disabledText");
    setDisabledRole(QPalette::WindowText, "disabledWindowText");
    setDisabledRole(QPalette::ButtonText, "disabledButtonText");
    setDisabledRole(QPalette::Highlight, "disabledHighlight");
    setDisabledRole(QPalette::HighlightedText, "disabledHighlightedText");

    QApplication::setPalette(result);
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
    // The built-in gray (dark) theme is the default for a fresh profile.
    const Theme theme =
        fromString(settings.value(QLatin1String(settingsKey::appearanceTheme), QStringLiteral("dark")).toString());
    if (theme == Theme::Custom)
    {
        const QString stored = settings.value(QLatin1String(customPaletteKey)).toString();
        applyCustom(QJsonDocument::fromJson(stored.toUtf8()).object());
    }
    else
    {
        apply(theme);
    }
    applyFont(settings.value(QLatin1String(settingsKey::appearanceFontFamily)).toString(),
              settings.value(QLatin1String(settingsKey::appearanceFontSize), 0).toInt());
}

Theme ThemeManager::fromString(const QString& text)
{
    // "light" is no longer offered; old profiles fall back to the gray theme.
    if (text == QStringLiteral("light"))
    {
        return Theme::Dark;
    }
    if (text == QStringLiteral("dark"))
    {
        return Theme::Dark;
    }
    if (text == QStringLiteral("custom"))
    {
        return Theme::Custom;
    }
    return Theme::System;
}

QString ThemeManager::toString(Theme theme)
{
    switch (theme)
    {
    case Theme::Dark:
        return QStringLiteral("dark");
    case Theme::Custom:
        return QStringLiteral("custom");
    case Theme::System:
        break;
    }
    return QStringLiteral("system");
}

} // namespace fc
