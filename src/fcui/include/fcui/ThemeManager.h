#pragma once

#include <QString>

namespace fc {

enum class Theme
{
    System,
    Light,
    Dark,
};

// Applies the light/dark palette and the application font from settings.
// Dark mode uses the Fusion style with a custom palette, because the native
// Windows style does not honor palette changes for all controls.
class ThemeManager final
{
public:
    static void initialize();
    static void apply(Theme theme);
    static void applyFromSettings();
    static void applyFont(const QString& family, int pointSize);

    [[nodiscard]] static Theme fromString(const QString& text);
    [[nodiscard]] static QString toString(Theme theme);
};

} // namespace fc
