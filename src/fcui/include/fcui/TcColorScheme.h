#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace fc {

// Converts Total Commander color scheme INI files into File Commander palette
// JSON objects (the schema documented in ThemeManager.h).
//
// Besides the palette keys, the returned object may contain:
//   "name"            display name of the TC scheme
//   "markColor"       TC marked-file color
//   "treeLineColor"   TC tree line color
//   "colorFilters"    array of {"mask": QString, "color": "#RRGGBB"}
//   "fcFileColorsV1"  the color filters in the view/fileColorsV1 schema,
//                     an array of {"pattern": QString, "color": "#RRGGBB"}
//
// TC colors are Windows COLORREF values (0x00BBGGRR) and are converted to RGB.
// A value of -1 means "use the system default" and is replaced with a color
// derived from the rest of the scheme.
//
// The built-in schemes are JSON files under the ":/tc_themes" resource prefix.
// builtinSchemeNames() returns their display names (the TC "Name" value);
// builtinScheme() also accepts the resource base name (e.g. "01_PowerUser").
class TcColorScheme final
{
public:
    static QJsonObject fromTcSchemeFile(const QString& iniPath, QString* error = nullptr);
    static QStringList builtinSchemeNames();
    static QJsonObject builtinScheme(const QString& name);
};

} // namespace fc
