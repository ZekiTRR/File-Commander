#pragma once

#include <QJsonObject>
#include <QString>

namespace fc {

enum class Theme
{
    System, // follow the Windows color scheme
    Dark,   // built-in gray theme (the default)
    Custom, // palette imported from a Total Commander color scheme
};

// Applies the light/dark/custom palette and the application font from settings.
// Dark mode and custom palettes use the Fusion style with a custom palette,
// because the native Windows style does not honor palette changes for all
// controls.
//
// A custom palette is a JSON object whose values are "#RRGGBB" strings.
// Supported keys (a missing or invalid key falls back to the dark palette):
//   window, windowText, base, alternateBase, text, button, buttonText,
//   brightText, highlight, highlightedText, tooltipBase, tooltipText, link,
//   placeholderText, disabledText, disabledWindowText, disabledButtonText,
//   disabledHighlight, disabledHighlightedText
// Extra keys produced by Total Commander scheme conversions ("name",
// "markColor", "treeLineColor", "colorFilters", "fcFileColorsV1") are ignored
// here.
class ThemeManager final
{
public:
    static void initialize();
    // Applies a named theme. Theme::Custom has no palette of its own:
    // apply() leaves the current palette alone, use applyCustom() instead.
    static void apply(Theme theme);
    static void applyCustom(const QJsonObject& palette);
    static void applyFromSettings();
    static void applyFont(const QString& family, int pointSize);

    [[nodiscard]] static Theme fromString(const QString& text);
    [[nodiscard]] static QString toString(Theme theme);
};

} // namespace fc
