#include "fcui/ThemeManager.h"

#include "AppearanceRuntime.h"
#include "fccore/Settings.h"
#include "fcui/ActionIcons.h"
#include "fcui/IconService.h"

#include <QApplication>
#include <QColor>
#include <QFont>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QPalette>
#include <QPixmapCache>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>

#include <cmath>

namespace fc {
namespace {

// Settings key holding the JSON palette used by Theme::Custom. Kept here
// because Settings.h only lists keys needed outside the UI layer.
constexpr char customPaletteKey[] = "appearance/customPaletteV1";

// Explicit bound for QPixmapCache (rendered file-type icons). Qt's default is
// platform-dependent; pin it to 16 MiB instead of relying on it.
constexpr int pixmapCacheLimitKiB = 16 * 1024;

void invalidateIconCaches()
{
    QPixmapCache::setCacheLimit(pixmapCacheLimitKiB);
    QPixmapCache::clear();
    // Drawn action glyphs bake the palette into their pixmaps and the shell
    // icon service caches pixmaps per DPR, so both follow a theme change.
    actionIcons::invalidateActionIconCaches();
    IconService::clearAll();
}

QString g_nativeStyle;
QFont g_nativeFont;
bool g_initialized = false;

QPalette darkPalette()
{
    // A default-constructed QPalette inherits the previous application overrides.
    QPalette palette = QApplication::style()->standardPalette();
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

double relativeLuminance(const QColor& color)
{
    const auto linear = [](double channel) {
        return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) + 0.0722 * linear(color.blueF());
}

QColor contrastingText(double luminance)
{
    const double blackContrast = (luminance + 0.05) / 0.05;
    const double whiteContrast = 1.05 / (luminance + 0.05);
    return blackContrast >= whiteContrast ? Qt::black : Qt::white;
}

void applyPalette(QPalette palette)
{
    QColor accent(Settings::instance().value(QStringLiteral("appearance/accentColor")).toString());
    if (accent.isValid())
    {
        accent.setAlpha(255);
        const double accentLuminance = relativeLuminance(accent);
        palette.setColor(QPalette::Highlight, accent);
        palette.setColor(QPalette::Accent, accent);
        palette.setColor(QPalette::HighlightedText, contrastingText(accentLuminance));
        for (const auto group : {QPalette::Active, QPalette::Inactive, QPalette::Disabled})
        {
            const double base = relativeLuminance(palette.color(group, QPalette::Base));
            const double contrast = (qMax(base, accentLuminance) + 0.05) / (qMin(base, accentLuminance) + 0.05);
            palette.setColor(group, QPalette::Link, contrast >= 4.5 ? accent : contrastingText(base));
        }
    }
    QApplication::setPalette(palette);
    invalidateIconCaches();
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
    QPixmapCache::setCacheLimit(pixmapCacheLimitKiB);
    g_nativeStyle = QApplication::style()->objectName();
    g_nativeFont = QApplication::font();

    // Qt updates its platform palette after emitting colorSchemeChanged.
    QObject::connect(QGuiApplication::styleHints(),
                     &QStyleHints::colorSchemeChanged,
                     qApp,
                     &ThemeManager::applyFromSettings,
                     Qt::QueuedConnection);
}

void ThemeManager::apply(Theme theme)
{
    if (theme == Theme::Custom)
    {
        // The palette comes from applyCustom(); a bare theme switch keeps it.
        return;
    }
    if (isDark(theme))
    {
        applyFusionStyle();
        applyPalette(darkPalette());
    }
    else
    {
        if (!g_nativeStyle.isEmpty() && QApplication::style()->objectName() != g_nativeStyle)
        {
            QApplication::setStyle(QStyleFactory::create(g_nativeStyle));
        }
        applyPalette(QApplication::style()->standardPalette());
    }
}

void ThemeManager::applyCustom(const QJsonObject& palette)
{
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

    applyPalette(result);
}

void ThemeManager::applyFont(const QString& family, int pointSize)
{
    initialize();
    QFont font = g_nativeFont;
    if (!family.isEmpty())
    {
        font.setFamily(family);
    }
    if (pointSize > 0)
    {
        font.setPointSize(pointSize);
    }
    QApplication::setFont(font);
}

void ThemeManager::applyFromSettings()
{
    initialize();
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
    fcappearance::applyOverrides();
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
