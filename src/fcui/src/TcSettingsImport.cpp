#include "fcui/TcSettingsImport.h"

#include "fccore/Settings.h"
#include "fcui/TcColorScheme.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QVector>

#include <initializer_list>
#include <optional>
#include <utility>

namespace fc {
namespace {

// ---------------------------------------------------------------------------
// Minimal INI reader for Wincmd.ini.
//
// TC stores Wincmd.ini as UTF-16 (with BOM) when it contains non-ASCII text,
// or as ANSI/UTF-8 otherwise. The same decoding strategy as the toolbar
// importer is used: BOM-driven UTF-16, then UTF-8 with a local 8-bit
// fallback. Section and key spelling is preserved because it is echoed in
// TcSettingChange::tcSource and in the unmapped list.
// ---------------------------------------------------------------------------

QString decodeIniText(const QByteArray& bytes)
{
    const auto byteAt = [&bytes](qsizetype index) -> unsigned char {
        return static_cast<unsigned char>(bytes.at(index));
    };
    const bool utf16Le = bytes.size() >= 2 && byteAt(0) == 0xFF && byteAt(1) == 0xFE;
    const bool utf16Be = bytes.size() >= 2 && byteAt(0) == 0xFE && byteAt(1) == 0xFF;
    if (utf16Le || utf16Be) {
        QVector<char16_t> units;
        units.reserve((bytes.size() - 2) / 2);
        for (qsizetype i = 2; i + 1 < bytes.size(); i += 2) {
            const auto unit = utf16Le ? static_cast<char16_t>(byteAt(i) | (byteAt(i + 1) << 8))
                                      : static_cast<char16_t>((byteAt(i) << 8) | byteAt(i + 1));
            units.append(unit);
        }
        return QString::fromUtf16(units.constData(), units.size());
    }

    QString text = QString::fromUtf8(bytes);
    if (text.contains(QChar(0xFFFD))) {
        text = QString::fromLocal8Bit(bytes);
    }
    if (text.startsWith(QChar(0xFEFF))) {
        text.remove(0, 1);
    }
    return text;
}

struct TcIniEntry
{
    QString section;
    QString key;
    QString value;
};

std::optional<QVector<TcIniEntry>> parseTcIni(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    const QString text = decodeIniText(file.readAll());

    QVector<TcIniEntry> entries;
    QString section;
    const QStringList lines = text.split(QChar(u'\n'));
    for (const QString& rawLine : lines) {
        QString line = rawLine.trimmed();
        while (!line.isEmpty() && line.at(0) == QChar(0xFEFF)) {
            line.remove(0, 1);
        }
        if (line.isEmpty() || line.at(0) == QChar(u';') || line.at(0) == QChar(u'#')) {
            continue;
        }
        if (line.at(0) == QChar(u'[')) {
            const qsizetype close = line.indexOf(QChar(u']'));
            if (close > 0) {
                section = line.mid(1, close - 1).trimmed();
                continue;
            }
        }
        const qsizetype equals = line.indexOf(QChar(u'='));
        if (equals < 1) {
            continue;
        }
        entries.append(TcIniEntry{section, line.left(equals).trimmed(), line.mid(equals + 1).trimmed()});
    }
    return entries;
}

// ---------------------------------------------------------------------------
// Value conversion
// ---------------------------------------------------------------------------

struct ConversionResult
{
    bool ok = false;
    QVariant value;
    QString note;
    QString warning;
};

using TcValueConverter = ConversionResult (*)(const QString& rawValue, const QString& iniDirectory);

ConversionResult success(QVariant value, QString note)
{
    ConversionResult result;
    result.ok = true;
    result.value = std::move(value);
    result.note = std::move(note);
    return result;
}

ConversionResult failure(QString warning)
{
    ConversionResult result;
    result.warning = std::move(warning);
    return result;
}

std::optional<int> parseInteger(const QString& text)
{
    bool ok = false;
    const int value = text.trimmed().toInt(&ok);
    if (!ok) {
        return std::nullopt;
    }
    return value;
}

// TC flags are numeric and often mean "0 = off, 1/2/3 = on variants".
// Any non-zero value enables the FileCommander boolean.
ConversionResult convertFlag(const QString& rawValue, const QString&)
{
    const std::optional<int> flag = parseInteger(rawValue);
    if (!flag.has_value()) {
        return failure(QStringLiteral("Unsupported numeric flag '%1'.").arg(rawValue));
    }
    const bool enabled = *flag != 0;
    return success(
        QVariant(enabled),
        QStringLiteral("TC flag %1 -> %2").arg(*flag).arg(enabled ? QStringLiteral("true") : QStringLiteral("false")));
}

// TC DarkMode: 0 = light, 1 = dark, 2 = follow Windows. FC stores the theme
// as "dark"/"system"/"custom"; the light theme was removed, so TC's light
// mode maps to the gray theme.
ConversionResult convertTheme(const QString& rawValue, const QString&)
{
    const std::optional<int> mode = parseInteger(rawValue);
    if (!mode.has_value()) {
        return failure(QStringLiteral("Unsupported DarkMode value '%1'.").arg(rawValue));
    }
    QString theme;
    switch (*mode) {
    case 0: // no light theme any more: the gray one is the closest
    case 1:
        theme = QStringLiteral("dark");
        break;
    case 2:
        theme = QStringLiteral("system");
        break;
    default:
        return failure(QStringLiteral("Unsupported DarkMode value '%1'.").arg(rawValue));
    }
    return success(QVariant(theme), QStringLiteral("TC DarkMode %1 -> appearance/theme '%2'").arg(*mode).arg(theme));
}

// TC PanelsVertical=1 means "panels stacked one above another". FC stores a
// Qt::Orientation: Horizontal = side by side, Vertical = stacked.
ConversionResult convertPanelOrientation(const QString& rawValue, const QString&)
{
    const std::optional<int> vertical = parseInteger(rawValue);
    if (!vertical.has_value() || (*vertical != 0 && *vertical != 1)) {
        return failure(QStringLiteral("Unsupported PanelsVertical value '%1'.").arg(rawValue));
    }
    const Qt::Orientation orientation = *vertical == 1 ? Qt::Vertical : Qt::Horizontal;
    return success(QVariant(static_cast<int>(orientation)),
                   QStringLiteral("TC PanelsVertical %1 -> Qt::%2")
                       .arg(*vertical)
                       .arg(orientation == Qt::Vertical ? QStringLiteral("Vertical (stacked)")
                                                        : QStringLiteral("Horizontal (side by side)")));
}

// TC DriveBar1/DriveBar2 are independent toggles for the two panels; FC has
// one drive bar with an "off"/"top" placement.
ConversionResult convertDriveBar(const QString& rawValue, const QString&)
{
    const std::optional<int> shown = parseInteger(rawValue);
    if (!shown.has_value() || (*shown != 0 && *shown != 1)) {
        return failure(QStringLiteral("Unsupported DriveBar value '%1'.").arg(rawValue));
    }
    const QString placement = *shown == 1 ? QStringLiteral("top") : QStringLiteral("off");
    return success(QVariant(placement),
                   QStringLiteral("TC DriveBar1 %1 -> toolbars/driveBar '%2'").arg(*shown).arg(placement));
}

ConversionResult convertFontFamily(const QString& rawValue, const QString&)
{
    QString family = rawValue.trimmed();
    if (family.size() >= 2 && family.startsWith(QChar(u'"')) && family.endsWith(QChar(u'"'))) {
        family = family.mid(1, family.size() - 2).trimmed();
    }
    if (family.isEmpty()) {
        return failure(QStringLiteral("Empty font family."));
    }
    return success(QVariant(family), QStringLiteral("TC font family '%1' copied.").arg(family));
}

ConversionResult convertFontSize(const QString& rawValue, const QString&)
{
    const std::optional<int> size = parseInteger(rawValue);
    if (!size.has_value() || *size <= 0) {
        return failure(QStringLiteral("Unsupported font size '%1'.").arg(rawValue));
    }
    // FC's font size spin box is limited to 6..24 pt.
    const int clamped = qBound(6, *size, 24);
    QString note = QStringLiteral("TC font size %1 pt").arg(*size);
    if (clamped != *size) {
        note += QStringLiteral(" clamped to FC's 6..24 pt range (%1 pt)").arg(clamped);
    } else {
        note += QStringLiteral(" copied.");
    }
    return success(QVariant(clamped), note);
}

// TC OverwriteFiles=1 asks before overwriting; 0 overwrites silently.
// FC's conflict policy has the same "ask"/"overwrite" choices.
ConversionResult convertOverwritePolicy(const QString& rawValue, const QString&)
{
    const std::optional<int> mode = parseInteger(rawValue);
    if (!mode.has_value() || (*mode != 0 && *mode != 1)) {
        return failure(QStringLiteral("Unsupported OverwriteFiles value '%1'.").arg(rawValue));
    }
    const QString policy = *mode == 1 ? QStringLiteral("ask") : QStringLiteral("overwrite");
    return success(
        QVariant(policy),
        QStringLiteral("TC OverwriteFiles %1 -> operations/defaultConflictPolicy '%2'").arg(*mode).arg(policy));
}

// TC HistoryLen: number of entries kept in the folder history. FC's history
// spin box accepts 5..500 (PanelWidget clamps the same range at use time).
ConversionResult convertHistoryLen(const QString& rawValue, const QString&)
{
    const std::optional<int> length = parseInteger(rawValue);
    if (!length.has_value() || *length <= 0) {
        return failure(QStringLiteral("Unsupported HistoryLen value '%1'.").arg(rawValue));
    }
    const int clamped = qBound(5, *length, 500);
    QString note = QStringLiteral("TC HistoryLen %1").arg(*length);
    note += clamped != *length ? QStringLiteral(" clamped to FC's 5..500 range (%1)").arg(clamped)
                               : QStringLiteral(" copied.");
    return success(QVariant(clamped), note);
}

// Command paths are only imported when they point outside the TC
// installation. %COMMANDER_PATH% and friends are TC placeholders that would
// resolve to TC's own tools (editor, lister, icon library), which must never
// end up as an FC command.
ConversionResult convertCommandPath(const QString& rawValue, const QString& iniDirectory)
{
    QString value = rawValue.trimmed();
    if (value.size() >= 2 && value.startsWith(QChar(u'"')) && value.endsWith(QChar(u'"'))) {
        value = value.mid(1, value.size() - 2).trimmed();
    }
    if (value.isEmpty()) {
        return failure(QStringLiteral("Empty command path."));
    }

    const QString lower = value.toLower();
    static const QStringList kTcPlaceholders{QStringLiteral("%commander_path%"), QStringLiteral("%commander_exe%"),
                                             QStringLiteral("%commander_ini%"), QStringLiteral("%commander_drive%")};
    for (const QString& placeholder : kTcPlaceholders) {
        if (lower.contains(placeholder)) {
            return failure(
                QStringLiteral("Skipped path '%1': it points into the Total Commander installation.").arg(value));
        }
    }

    if (!value.contains(QChar(u'%'))) {
        const QString normalized = QDir::fromNativeSeparators(value);
        const QString candidate =
            QDir::cleanPath(QDir::isAbsolutePath(normalized) ? normalized : QDir(iniDirectory).filePath(normalized));
        const QString installDir = QDir::cleanPath(QDir::fromNativeSeparators(iniDirectory));
        const QString installPrefix = installDir.endsWith(QChar(u'/')) ? installDir : installDir + QChar(u'/');
        if (candidate.compare(installDir, Qt::CaseInsensitive) == 0 ||
            candidate.startsWith(installPrefix, Qt::CaseInsensitive)) {
            return failure(
                QStringLiteral("Skipped path '%1': it points into the Total Commander installation.").arg(value));
        }
    }

    return success(QVariant(value), QStringLiteral("External command path '%1' copied.").arg(value));
}

// ---------------------------------------------------------------------------
// Curated TC -> FC mapping table.
//
// Only semantically correct mappings belong here. Every non-obvious entry is
// commented with the reasoning; values are converted by the converter above
// (TC flags are numeric, not booleans).
// ---------------------------------------------------------------------------

struct TcKeyMapping
{
    const char* section;
    const char* key;
    const char* fcKey;
    TcValueConverter converter;
};

const TcKeyMapping kMappings[] = {
    // Panels: TC 0 = side by side, 1 = stacked; FC stores Qt::Orientation.
    {"Configuration", "PanelsVertical", "layout/orientation", convertPanelOrientation},
    // TC is a bit mask (1 = hidden, 2 = system); FC has a single switch.
    {"Configuration", "ShowHiddenSystem", "behavior/showHidden", convertFlag},
    // TC 0/1/2 = light/dark/follow Windows; FC stores light/dark/system.
    {"Configuration", "DarkMode", "appearance/theme", convertTheme},
    // TC "onlyonce" restricts TC to one running instance, like FC's switch.
    {"Configuration", "onlyonce", "behavior/singleInstance", convertFlag},
    // Closest equivalent: TC Savepanels(+Savepath) restores panels and paths
    // on start; FC does that through smart workspace restore.
    {"Configuration", "Savepanels", "behavior/smartWorkspaceRestore", convertFlag},
    // Closest equivalent: both control background folder-size calculation.
    {"Configuration", "GetDirSize", "behavior/countFolderSizes", convertFlag},
    // External editor/viewer commands. Guarded: paths into the TC
    // installation are skipped (see convertCommandPath).
    {"Configuration", "Editor", "editor/command", convertCommandPath},
    {"Configuration", "Viewer", "preview/command", convertCommandPath},
    // Main panel font. [AllResolutions] is TC's fallback font for displays
    // without a resolution-specific section; those sections are skipped.
    {"Configuration", "FontName", "appearance/fontFamily", convertFontFamily},
    {"Configuration", "FontSize", "appearance/fontSize", convertFontSize},
    {"AllResolutions", "FontName", "appearance/fontFamily", convertFontFamily},
    {"AllResolutions", "FontSize", "appearance/fontSize", convertFontSize},
    // Layout toggles with a direct FC counterpart.
    {"Layout", "CmdLine", "behavior/showCommandLine", convertFlag},
    {"Layout", "KeyButtons", "toolbars/fKeyBar", convertFlag},
    {"Layout", "DriveBar1", "toolbars/driveBar", convertDriveBar},
    // TC's overwrite confirmation maps to FC's conflict policy.
    {"Confirmation", "OverwriteFiles", "operations/defaultConflictPolicy", convertOverwritePolicy},
    // UseTrash: 1 = delete to the Recycle Bin (FC default), 0 = permanent.
    {"Configuration", "UseTrash", "operations/useRecycleBin", convertFlag},
    // Panel display/behaviour toggles ported in the same change as this table.
    {"Configuration", "SpaceMovesDown", "panels/spaceMovesDown", convertFlag},
    {"Configuration", "DirBrackets", "panels/dirBrackets", convertFlag},
    {"Configuration", "ShowCentury", "panels/showCentury", convertFlag},
    {"Configuration", "HistoryLen", "panels/historyLen", convertHistoryLen},
    {"Layout", "StatusBar", "layout/statusBar", convertFlag},
    {"Layout", "TabHeader", "layout/tabHeader", convertFlag},
    // Lister toggles (ViewerWindow/ImageViewerWidget read them live).
    {"Lister", "Wrap", "viewer/wordWrap", convertFlag},
    {"Lister", "ShrinkBitmap", "viewer/shrinkToFit", convertFlag},
    {"Lister", "CenterBitmap", "viewer/centerImage", convertFlag},
};

const TcKeyMapping* findMapping(const QString& section, const QString& key)
{
    for (const TcKeyMapping& mapping : kMappings) {
        if (section.compare(QLatin1String(mapping.section), Qt::CaseInsensitive) == 0 &&
            key.compare(QLatin1String(mapping.key), Qt::CaseInsensitive) == 0) {
            return &mapping;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Keys that are deliberately ignored
// ---------------------------------------------------------------------------

QSet<QString> stringSet(std::initializer_list<const char*> names)
{
    QSet<QString> result;
    result.reserve(static_cast<qsizetype>(names.size()));
    for (const char* name : names) {
        result.insert(QString::fromLatin1(name));
    }
    return result;
}

bool isResolutionSection(const QString& section)
{
    static const QRegularExpression expression(QStringLiteral("^\\d+x\\d+ \\(\\d+x\\d+\\)$"));
    return expression.match(section).hasMatch();
}

const QSet<QString>& skippedSections()
{
    // Plugin configuration, redirect stubs, histories/session data and
    // column/font layout sections that only TC understands.
    static const QSet<QString> sections = stringSet({
        "buttonbarcache",
        "contentplugins",
        "contentplugins64",
        "listerplugins",
        "listerplugins64",
        "packerplugins",
        "packerplugins64",
        "filesystemplugins",
        "filesystemplugins64",
        "colors",
        "colorsdark",
        "searches",
        "user",
        "associations",
        "dirmenu",
        "extensions",
        "shortcuts",
        "shortcutswin",
        "replaceinilocation",
        "lefthistory",
        "righthistory",
        "mkdirhistory",
        "lefttabs",
        "left",
        "right",
        "rename",
        "searchtext",
        "renametemplates",
        "newfilehistory",
        "searchname",
        "searchin",
        "command line history",
        "customfields",
        "hintscustomfield",
        "overwritecustomfield",
        "tabstops",
    });
    return sections;
}

const QSet<QString>& skippedConfigurationKeys()
{
    // Everything in [Configuration] that is TC-internal, per-resolution UI
    // state, a path into the TC installation, a history, or already handled
    // by another FC mechanism. The full per-key reasoning is in
    // docs/TC-SETTINGS-MATRIX.md.
    static const QSet<QString> keys = stringSet({
        "adminshares",
        "admintimeout",
        "altsearch",
        "autoreupload",
        "checkusbhdd",
        "cmtoemfont",
        "commentpreferredformat",
        "comparetool",
        "contextprogress",
        "copyblocksize",
        "copyblocksizeother",
        "copyhugeblocksize",
        "copyhugeblocksizeother",
        "countmarked",
        "countspace",
        "customfieldsindlg",
        "drivelib",
        "drivetipdelay",
        "editwaittime",
        "everything",
        "filetipwindows",
        "firstlang",
        "firsttime",
        "firsttimeiconlib",
        "firsttimeunpack",
        "firsttimezip",
        "fontquality",
        "frequentlyusedlen",
        "hebrewlisterfix",
        "hintmultifilters",
        "historycut",
        "iviewpath",
        "iconsinthread",
        "installdir",
        "keypath",
        "languageini",
        "lastrunas",
        "lastsearchoptions",
        "logfile",
        "logkeepcount",
        "logoptions",
        "logrotatelimit",
        "longnamecopy",
        "longnamestodos",
        "mainmenu",
        "olddriveicons",
        "oldlisticons",
        "oldstyletree",
        "rar",
        "reversehistory",
        "samepartitions",
        "savecommands",
        "savehistory",
        "savepath",
        "small83names",
        "sounddelay",
        "tabdir",
        "thumbslocation",
        "treefilelocation",
        "unicodelistwarn",
        "usefindfortime",
        "useiniinprogramdir",
        "uselongnames",
        "usenewdeffont",
        "version",
        "viewertype",
        "win32tipwindows",
        "win95delete",
        "winsock",
        "zipmagic",
        "firstmnu",
        "lastmd5",
        "pluginbasedir",
        "test",
        "ttciniwritable",
        "x64disableredirection",
        "dirmenulast",
        "historyicons",
        "savefrequentlyused",
        "showfrequentlyusedmaxinmiddle",
        "showlastvisitedinmiddle",
        "historylenstored",
        "historylen",
        "frequentlyusedlenstored",
        "dirusagelocation",
        "historyscrollto",
        "historymaxwidth",
        "iconlib",
        "setencoding",
        "multirenameedit",
    });
    return keys;
}

const QSet<QString>& skippedPackerKeys()
{
    // Packer programs and internal engine switches: FC has its own archive
    // subsystem (and its own external-archiver configuration), so TC's
    // packer setup does not transfer.
    static const QSet<QString> keys = stringSet({
        "ace",
        "arj",
        "lha",
        "uc2",
        "unzip",
        "zip",
        "rar",
        "7zip",
        "defplugin",
        "expertmode",
        "internalunace",
        "internalunarj",
        "internalunlzh",
        "internalunrar",
        "internalunzip",
        "internalzip",
        "zipnt",
        "zip7z",
        "7zpreferplugin",
        "7zinternal",
        "zip83name",
        "zipsetdatetonewest",
        "arjlongnames",
        "lastusedpacker",
        "lastusedpacker64",
    });
    return keys;
}

const QSet<QString>& skippedListerKeys()
{
    static const QSet<QString> keys = stringSet({
        "iviewpath",
        "maximized",
        "olddefaultfonts",
        "preloadfiltertype32",
        "preloadfiltertype64",
        "iview",
    });
    return keys;
}

bool isSkipped(const TcIniEntry& entry)
{
    const QString section = entry.section.toLower();
    const QString key = entry.key.toLower();

    if (isResolutionSection(section)) {
        return true;
    }
    if (skippedSections().contains(section)) {
        return true;
    }
    if (section == QStringLiteral("configuration")) {
        return skippedConfigurationKeys().contains(key);
    }
    if (section == QStringLiteral("allresolutions")) {
        // FontName/FontSize are mapped before this check; everything else is
        // TC's own font setup (charsets, dialog/window fonts).
        static const QSet<QString> internalKeys = stringSet({
            "fontcharset",
            "fontcharsetwindow",
            "fontnamedialog",
            "fontnamewindow",
            "fontsizewindow",
            "fontweightwindow",
            "fontcharsetdialog",
        });
        return internalKeys.contains(key);
    }
    if (section == QStringLiteral("buttonbar") || section == QStringLiteral("buttonbarvertical")) {
        if (key == QStringLiteral("buttonbar") || key.startsWith(QStringLiteral("icondll"))) {
            return true;
        }
        static const QSet<QString> chromeKeys = stringSet({
            "defaultdpi",
            "xpstyle",
            "buttonheight96",
            "buttonheight120",
            "smalliconsize96",
        });
        return chromeKeys.contains(key);
    }
    if (section == QStringLiteral("packer")) {
        return skippedPackerKeys().contains(key);
    }
    if (section == QStringLiteral("lister")) {
        return skippedListerKeys().contains(key);
    }
    if (section == QStringLiteral("layout")) {
        // Obsolete aliases: "Button" is the legacy button bar toggle,
        // "XPthemeBg" only applied to the XP visual style.
        return key == QStringLiteral("button") || key == QStringLiteral("xpthemebg");
    }
    if (section == QStringLiteral("printdir")) {
        return key == QStringLiteral("fontflags");
    }
    return false;
}

QString sourceId(const QString& section, const QString& key)
{
    return section.toLower() + QChar(0x1F) + key.toLower();
}

bool sameSettingValue(const QVariant& left, const QVariant& right)
{
    if (left.isValid() != right.isValid()) {
        return false;
    }
    // QSettings returns stored values as strings ("true", "1", "top"), while
    // scanned values are typed; compare their canonical text form.
    return left.toString() == right.toString();
}

}  // namespace

TcImportScanResult TcSettingsImport::scan(const QString& wincmdIniPath)
{
    TcImportScanResult result;
    if (wincmdIniPath.trimmed().isEmpty()) {
        result.warnings.append(QStringLiteral("Empty Wincmd.ini path."));
        return result;
    }

    const QFileInfo iniInfo(wincmdIniPath);
    if (!iniInfo.exists() || !iniInfo.isFile()) {
        result.warnings.append(QStringLiteral("Wincmd.ini '%1' does not exist.").arg(wincmdIniPath));
        return result;
    }

    const std::optional<QVector<TcIniEntry>> parsed = parseTcIni(iniInfo.absoluteFilePath());
    if (!parsed.has_value()) {
        result.warnings.append(QStringLiteral("Cannot read Wincmd.ini '%1'.").arg(wincmdIniPath));
        return result;
    }

    const QString iniDirectory = QDir::cleanPath(QDir::fromNativeSeparators(iniInfo.absolutePath()));
    const QString iniName = iniInfo.fileName();

    QSet<QString> mappedSources;
    QHash<QString, QString> sourceByTarget;
    for (const TcIniEntry& entry : *parsed) {
        const TcKeyMapping* mapping = findMapping(entry.section, entry.key);
        if (mapping == nullptr) {
            continue;
        }
        mappedSources.insert(sourceId(entry.section, entry.key));

        const QString fcKey = QString::fromLatin1(mapping->fcKey);
        const ConversionResult converted = mapping->converter(entry.value, iniDirectory);
        if (!converted.ok) {
            if (!converted.warning.isEmpty()) {
                result.warnings.append(QStringLiteral("[%1] %2: %3").arg(entry.section, entry.key, converted.warning));
            }
            continue;
        }
        if (sourceByTarget.contains(fcKey)) {
            result.warnings.append(QStringLiteral("[%1] %2 maps to '%3', which was already provided by %4; "
                                                  "ignored.")
                                       .arg(entry.section)
                                       .arg(entry.key)
                                       .arg(fcKey)
                                       .arg(sourceByTarget.value(fcKey)));
            continue;
        }
        sourceByTarget.insert(fcKey, QStringLiteral("[%1] %2").arg(entry.section, entry.key));

        TcSettingChange change;
        change.tcSource = QStringLiteral("%1 [%2] %3").arg(iniName, entry.section, entry.key);
        change.fcKey = fcKey;
        change.currentValue = Settings::instance().value(fcKey);
        change.newValue = converted.value;
        change.note = converted.note;
        result.changes.append(change);
    }

    // Total Commander keeps its colors in a scheme file referenced by
    // [Colors] RedirectSection. Convert the referenced scheme into the custom
    // theme palette, so an imported profile looks like the TCPU one.
    bool colorSchemeImported = false;
    for (const TcIniEntry& entry : *parsed) {
        if (entry.section.compare(QStringLiteral("Colors"), Qt::CaseInsensitive) != 0 ||
            entry.key.compare(QStringLiteral("RedirectSection"), Qt::CaseInsensitive) != 0) {
            continue;
        }
        mappedSources.insert(sourceId(entry.section, entry.key));
        if (colorSchemeImported) {
            continue; // [ColorsDark] usually redirects to the same scheme
        }
        QString schemePath = entry.value.trimmed();
        schemePath.replace(QStringLiteral("%COMMANDER_PATH%"), iniDirectory, Qt::CaseInsensitive);
        if (!schemePath.isEmpty() && !QDir::isAbsolutePath(schemePath)) {
            schemePath = QDir(iniDirectory).filePath(schemePath);
        }
        QString error;
        const QJsonObject palette = TcColorScheme::fromTcSchemeFile(schemePath, &error);
        if (palette.isEmpty()) {
            result.warnings.append(
                QStringLiteral("[Colors] RedirectSection: %1")
                    .arg(error.isEmpty() ? QStringLiteral("cannot read '%1'.").arg(schemePath) : error));
            continue;
        }
        // The scheme wins over a plain DarkMode mapping for the same keys.
        for (int i = result.changes.size() - 1; i >= 0; --i) {
            const QString fcKey = result.changes.at(i).fcKey;
            if (fcKey == QStringLiteral("appearance/theme") ||
                fcKey == QStringLiteral("appearance/customPaletteV1")) {
                result.changes.removeAt(i);
            }
        }
        const QString note = QStringLiteral("TC color scheme '%1' -> custom theme")
                                 .arg(palette.value(QStringLiteral("name")).toString());
        TcSettingChange themeChange;
        themeChange.tcSource = QStringLiteral("%1 [Colors] RedirectSection").arg(iniName);
        themeChange.fcKey = QStringLiteral("appearance/theme");
        themeChange.currentValue = Settings::instance().value(themeChange.fcKey);
        themeChange.newValue = QStringLiteral("custom");
        themeChange.note = note;
        result.changes.append(themeChange);
        TcSettingChange paletteChange;
        paletteChange.tcSource = themeChange.tcSource;
        paletteChange.fcKey = QStringLiteral("appearance/customPaletteV1");
        paletteChange.currentValue = Settings::instance().value(paletteChange.fcKey);
        paletteChange.newValue = QString::fromUtf8(QJsonDocument(palette).toJson(QJsonDocument::Compact));
        paletteChange.note = note;
        result.changes.append(paletteChange);
        colorSchemeImported = true;
    }

    // Keys without an FC equivalent, grouped by section and kept in file order.
    QStringList sectionOrder;
    QHash<QString, QString> sectionNames;
    QHash<QString, QStringList> unmappedKeys;
    for (const TcIniEntry& entry : *parsed) {
        if (mappedSources.contains(sourceId(entry.section, entry.key)) || isSkipped(entry)) {
            continue;
        }
        const QString sectionId = entry.section.toLower();
        if (!unmappedKeys.contains(sectionId)) {
            sectionOrder.append(sectionId);
            sectionNames.insert(sectionId, entry.section);
        }
        QStringList& keys = unmappedKeys[sectionId];
        if (!keys.contains(entry.key, Qt::CaseInsensitive)) {
            keys.append(entry.key);
        }
    }
    for (const QString& sectionId : sectionOrder) {
        result.unmapped.append(QStringLiteral("[%1] %2").arg(sectionNames.value(sectionId),
                                                             unmappedKeys.value(sectionId).join(QStringLiteral(", "))));
    }

    return result;
}

QString TcSettingsImport::backupActiveProfile()
{
    const QString sourcePath = Settings::profileSettingsPath(Settings::instance().activeProfile());
    if (!QFileInfo::exists(sourcePath)) {
        return {};
    }
    const QString timestamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    const QString backupPath = sourcePath + QStringLiteral(".bak-") + timestamp;
    if (QFileInfo::exists(backupPath)) {
        return {};
    }
    if (!QFile::copy(sourcePath, backupPath)) {
        return {};
    }
    return backupPath;
}

int TcSettingsImport::apply(const QList<TcSettingChange>& changes)
{
    int applied = 0;
    for (const TcSettingChange& change : changes) {
        if (change.fcKey.trimmed().isEmpty()) {
            continue;
        }
        if (sameSettingValue(change.currentValue, change.newValue)) {
            continue;
        }
        const QVariant liveValue = Settings::instance().value(change.fcKey);
        if (sameSettingValue(liveValue, change.newValue)) {
            continue;
        }
        Settings::instance().setValue(change.fcKey, change.newValue);
        ++applied;
    }
    if (applied > 0) {
        Settings::instance().sync();
    }
    return applied;
}

}  // namespace fc
