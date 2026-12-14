#include "fcui/TcColorScheme.h"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QMap>
#include <QRegularExpression>
#include <QSettings>
#include <QStringConverter>
#include <QTemporaryFile>
#include <QVariant>

#include <optional>

namespace fc {
namespace {

// TC writes colors as Windows COLORREF values: 0x00BBGGRR (low byte = red).
QString colorrefToHex(int colorref)
{
    const int value = colorref & 0x00FFFFFF;
    const int red = value & 0xFF;
    const int green = (value >> 8) & 0xFF;
    const int blue = (value >> 16) & 0xFF;
    return QColor(red, green, blue).name();
}

// TC uses -1 for "system default"; other negatives are Windows system colors.
std::optional<int> colorrefFromVariant(const QVariant& value)
{
    if (!value.isValid())
    {
        return std::nullopt;
    }
    bool ok = false;
    const int colorref = value.toString().trimmed().toInt(&ok);
    if (!ok || colorref < 0)
    {
        return std::nullopt;
    }
    return colorref;
}

QColor blend(const QColor& from, const QColor& to, qreal amount)
{
    const auto channel = [amount](int first, int second) { return qRound(first + (second - first) * amount); };
    return QColor(channel(from.red(), to.red()), channel(from.green(), to.green()), channel(from.blue(), to.blue()));
}

QColor contrastingColor(const QColor& background)
{
    return background.lightnessF() > 0.5 ? QColor(Qt::black) : QColor(Qt::white);
}

// A window color that separates the surrounding UI from the file list.
QColor surfaceColor(const QColor& base)
{
    return blend(base, contrastingColor(base), base.lightnessF() > 0.5 ? 0.04 : 0.12);
}

// Keeps an accent readable on the given background.
QColor readableAccent(const QColor& accent, const QColor& background)
{
    if (qAbs(accent.lightnessF() - background.lightnessF()) >= 0.25)
    {
        return accent;
    }
    return background.lightnessF() > 0.5 ? QColor(QStringLiteral("#1A5FB4")) : QColor(QStringLiteral("#5AA0FF"));
}

QString variantText(const QVariant& value)
{
    // QSettings turns INI values containing commas into string lists.
    if (value.typeId() == QMetaType::QStringList)
    {
        return value.toStringList().join(QLatin1Char(','));
    }
    return value.toString();
}

// QSettings' INI parser works on raw bytes, so UTF-16 (the encoding Total
// Commander uses for its schemes) must be re-encoded as UTF-8 first.
QString prepareIniFile(const QString& iniPath, QTemporaryFile& tempFile, QString* error)
{
    QFile file(iniPath);
    if (!file.open(QIODevice::ReadOnly))
    {
        if (error)
        {
            *error = QStringLiteral("Cannot read %1: %2").arg(iniPath, file.errorString());
        }
        return {};
    }
    const QByteArray raw = file.readAll();
    file.close();

    QString text;
    if (raw.startsWith("\xFF\xFE"))
    {
        QStringDecoder decoder(QStringConverter::Utf16LE);
        text = decoder.decode(raw.mid(2));
    }
    else if (raw.startsWith("\xFE\xFF"))
    {
        QStringDecoder decoder(QStringConverter::Utf16BE);
        text = decoder.decode(raw.mid(2));
    }
    else
    {
        text = QString::fromUtf8(raw);
    }
    if (text.startsWith(QChar(0xFEFF)))
    {
        text.remove(0, 1);
    }

    tempFile.setFileTemplate(QDir::tempPath() + QStringLiteral("/fc_tc_scheme_XXXXXX.ini"));
    if (!tempFile.open())
    {
        if (error)
        {
            *error = QStringLiteral("Cannot create a temporary file: %1").arg(tempFile.errorString());
        }
        return {};
    }
    tempFile.write(text.toUtf8());
    tempFile.close();
    return tempFile.fileName();
}

QString resourceDirectory()
{
    return QStringLiteral(":/tc_themes");
}

QStringList schemeResourceFiles()
{
    const QDir directory(resourceDirectory());
    return directory.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
}

QJsonObject loadSchemeResource(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return {};
    }
    return QJsonDocument::fromJson(file.readAll()).object();
}

QString schemeDisplayName(const QJsonObject& scheme, const QString& path)
{
    const QString name = scheme.value(QStringLiteral("name")).toString().trimmed();
    return name.isEmpty() ? QFileInfo(path).completeBaseName() : name;
}

} // namespace

QJsonObject TcColorScheme::fromTcSchemeFile(const QString& iniPath, QString* error)
{
    if (error)
    {
        error->clear();
    }

    QTemporaryFile tempFile;
    const QString settingsPath = prepareIniFile(iniPath, tempFile, error);
    if (settingsPath.isEmpty())
    {
        return {};
    }

    QSettings settings(settingsPath, QSettings::IniFormat);
    if (settings.status() != QSettings::NoError)
    {
        if (error)
        {
            *error = QStringLiteral("Cannot parse %1 as an INI file").arg(iniPath);
        }
        return {};
    }

    // [Colors] is the light scheme, [ColorsDark] the optional dark variant.
    // A key missing from [Colors] falls back to its [ColorsDark] value.
    const auto readColor = [&settings](const QString& name) {
        QVariant value = settings.value(QStringLiteral("Colors/") + name);
        if (!value.isValid())
        {
            value = settings.value(QStringLiteral("ColorsDark/") + name);
        }
        return colorrefFromVariant(value);
    };

    const QString name = settings.value(QStringLiteral("ColorTheme/Name")).toString().trimmed();

    const std::optional<int> backColor = readColor(QStringLiteral("BackColor"));
    const std::optional<int> foreColor = readColor(QStringLiteral("ForeColor"));
    const std::optional<int> markColor = readColor(QStringLiteral("MarkColor"));
    const std::optional<int> cursorColor = readColor(QStringLiteral("CursorColor"));
    const std::optional<int> cursorText = readColor(QStringLiteral("CursorText"));
    const std::optional<int> backColor2 = readColor(QStringLiteral("BackColor2"));
    const std::optional<int> treeLineColor = readColor(QStringLiteral("TreeLineColor"));

    const QColor base = backColor ? QColor(colorrefToHex(*backColor)) : QColor(Qt::white);
    const QColor text = foreColor ? QColor(colorrefToHex(*foreColor)) : contrastingColor(base);
    const QColor highlight = cursorColor ? QColor(colorrefToHex(*cursorColor)) : QColor(0, 120, 215);
    const QColor highlightedText = cursorText ? QColor(colorrefToHex(*cursorText)) : contrastingColor(highlight);
    const QColor alternateBase = backColor2 ? QColor(colorrefToHex(*backColor2)) : blend(base, text, 0.06);
    const QColor mark = markColor ? QColor(colorrefToHex(*markColor)) : QColor(0xE5, 0x39, 0x35);
    const QColor treeLine = treeLineColor ? QColor(colorrefToHex(*treeLineColor)) : blend(base, text, 0.35);

    const QColor window = surfaceColor(base);
    const QColor button = blend(window, text, 0.12);
    const QColor placeholder = blend(text, base, 0.45);
    const QColor disabledHighlight = blend(highlight, base, 0.55);

    QJsonObject palette{
        {QStringLiteral("window"), window.name()},
        {QStringLiteral("windowText"), text.name()},
        {QStringLiteral("base"), base.name()},
        {QStringLiteral("alternateBase"), alternateBase.name()},
        {QStringLiteral("text"), text.name()},
        {QStringLiteral("button"), button.name()},
        {QStringLiteral("buttonText"), text.name()},
        {QStringLiteral("brightText"), mark.name()},
        {QStringLiteral("highlight"), highlight.name()},
        {QStringLiteral("highlightedText"), highlightedText.name()},
        {QStringLiteral("tooltipBase"), base.name()},
        {QStringLiteral("tooltipText"), text.name()},
        {QStringLiteral("link"), readableAccent(highlight, base).name()},
        {QStringLiteral("placeholderText"), placeholder.name()},
        {QStringLiteral("disabledText"), placeholder.name()},
        {QStringLiteral("disabledWindowText"), blend(text, window, 0.45).name()},
        {QStringLiteral("disabledButtonText"), blend(text, button, 0.45).name()},
        {QStringLiteral("disabledHighlight"), disabledHighlight.name()},
        {QStringLiteral("disabledHighlightedText"), blend(highlightedText, disabledHighlight, 0.5).name()},
        {QStringLiteral("markColor"), mark.name()},
        {QStringLiteral("treeLineColor"), treeLine.name()},
    };
    if (!name.isEmpty())
    {
        palette.insert(QStringLiteral("name"), name);
    }

    // ColorFilterN=<mask(s)> and ColorFilterNColor=<COLORREF>.
    QMap<int, QString> filterKeys;
    static const QRegularExpression filterKeyPattern(QStringLiteral("^Colors/ColorFilter(\\d+)$"),
                                                     QRegularExpression::CaseInsensitiveOption);
    const QStringList allKeys = settings.allKeys();
    for (const QString& key : allKeys)
    {
        const QRegularExpressionMatch match = filterKeyPattern.match(key);
        if (match.hasMatch())
        {
            filterKeys.insert(match.captured(1).toInt(), key);
        }
    }

    QJsonArray colorFilters;
    QJsonArray fileColors;
    static const QRegularExpression maskSeparator(QStringLiteral("[\\s;,]+"));
    for (auto it = filterKeys.constBegin(); it != filterKeys.constEnd(); ++it)
    {
        const std::optional<int> filterColor =
            colorrefFromVariant(settings.value(it.value() + QStringLiteral("Color")));
        if (!filterColor)
        {
            continue;
        }
        const QString filterHex = colorrefToHex(*filterColor);
        const QString mask = variantText(settings.value(it.value()));
        colorFilters.append(QJsonObject{{QStringLiteral("mask"), mask}, {QStringLiteral("color"), filterHex}});

        // Total Commander separates masks with spaces or semicolons (and
        // QSettings may have split the value on commas). A value starting
        // with '>' references a saved search from [Searches], not a mask.
        const QStringList masks = mask.split(maskSeparator, Qt::SkipEmptyParts);
        if (!masks.isEmpty() && masks.constFirst().startsWith(u'>'))
        {
            continue;
        }
        for (const QString& singleMask : masks)
        {
            fileColors.append(
                QJsonObject{{QStringLiteral("pattern"), singleMask}, {QStringLiteral("color"), filterHex}});
        }
    }
    if (!colorFilters.isEmpty())
    {
        palette.insert(QStringLiteral("colorFilters"), colorFilters);
    }
    if (!fileColors.isEmpty())
    {
        palette.insert(QStringLiteral("fcFileColorsV1"), fileColors);
    }

    return palette;
}

QStringList TcColorScheme::builtinSchemeNames()
{
    QStringList names;
    const QDir directory(resourceDirectory());
    const QStringList files = schemeResourceFiles();
    for (const QString& file : files)
    {
        const QString path = directory.filePath(file);
        const QJsonObject scheme = loadSchemeResource(path);
        if (!scheme.isEmpty())
        {
            names.append(schemeDisplayName(scheme, path));
        }
    }
    return names;
}

QJsonObject TcColorScheme::builtinScheme(const QString& name)
{
    const QDir directory(resourceDirectory());
    const QStringList files = schemeResourceFiles();
    for (const QString& file : files)
    {
        const QString path = directory.filePath(file);
        const QJsonObject scheme = loadSchemeResource(path);
        if (scheme.isEmpty())
        {
            continue;
        }
        if (schemeDisplayName(scheme, path) == name || QFileInfo(path).completeBaseName() == name)
        {
            return scheme;
        }
    }
    return {};
}

} // namespace fc
