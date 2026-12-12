#include "fcui/ToolbarTcBar.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QVector>

#include <optional>

namespace fc {
namespace {

// ---------------------------------------------------------------------------
// TC cm_* <-> FileCommander action-id equivalence table.
//
// Extracted from Double Commander's COMMANDS_LIST_TC (465 entries) in
// utotalcommander.pas: every entry below is a TC command from that table
// whose DC equivalent (or, where DC has none, its TC description) has a
// sensible FileCommander equivalent among the toolbar-registry ids.
// tcIcon is TC's stock wcmicons.dll icon index from the same table
// (-1 = TC has no stock icon for the command); it is used on export for
// buttons without an explicit icon. TC commands without a sensible
// FileCommander equivalent are deliberately absent: they import as
// placeholder Program buttons (see importButtonsFromBar()).
//
// Order matters for export: the first entry for a given FileCommander
// id is the preferred TC command to write back.
// ---------------------------------------------------------------------------

struct TcCommandMapping
{
    const char* tcName;
    const char* fcId;
    int tcIcon;
};

static const TcCommandMapping kTcCommandMappings[] = {
    // back / forward / up / refresh
    {"cm_GotoPreviousDir", "back", 18},
    {"cm_GotoPreviousLocalDir", "back", 18},
    {"cm_GotoNextDir", "forward", 19},
    {"cm_GotoNextLocalDir", "forward", 19},
    {"cm_GoToParent", "up", 15},
    {"cm_RereadSource", "refresh", 0},
    // copy / move / rename / delete (to other panel / same panel)
    {"cm_Copy", "copy", 62},
    {"cm_CopyOtherpanel", "copy", 62},
    {"cm_MoveOnly", "move", 63},
    {"cm_RenMov", "move", 63},
    {"cm_RenameOnly", "rename", 32},
    {"cm_RenameSingleFile", "rename", 32},
    {"cm_Delete", "delete", 64},
    {"cm_CopySamepanel", "duplicate", 62},
    // view / viewer pane
    {"cm_List", "view", 27},
    {"cm_ListInternalOnly", "view", 27},
    {"cm_SrcQuickview", "toggleViewer", 22},
    {"cm_SrcHideQuickview", "toggleViewer", 22},
    // settings & dialogs
    {"cm_Config", "settings", 34},
    {"cm_ButtonConfig", "customizeToolbars", 14},
    {"cm_ColorConfig", "fileColors", 34},
    {"cm_Properties", "properties", -1},
    {"cm_VersionInfo", "properties", -1},
    {"cm_About", "about", -1},
    {"cm_Exit", "quit", -1},
    // clipboard file operations
    {"cm_CopyToClipboard", "copyfiles", -1},
    {"cm_CutToClipboard", "cutfiles", -1},
    {"cm_PasteFromClipboard", "pastefiles", -1},
    {"cm_CopySrcPathToClip", "copyPath", 45},
    {"cm_CopyNamesToClip", "copyNames", 45},
    // attributes / run-as / shortcut / new folder
    {"cm_SetAttrib", "attributes", 33},
    {"cm_OpenAsUser", "runas", -1},
    {"cm_CreateShortcut", "shortcut", 65},
    {"cm_MkDir", "newFolder", 29},
    // find / rename / archives / hashes
    {"cm_SearchFor", "find", 47},
    {"cm_SearchStandalone", "find", 47},
    {"cm_MultiRenameFiles", "multiRename", 46},
    {"cm_PackFiles", "createArchive", 30},
    {"cm_TestArchive", "testArchive", 60},
    {"cm_CRCcreate", "hashDialog", -1},
    {"cm_CRCcheck", "hashDialog", 61},
    {"cm_GetFileSpace", "diskAnalyzer", -1},
    {"cm_CountDirContent", "folderSizes", 36},
    // compare / synchronize
    {"cm_CompareDirs", "compareDirs", 35},
    {"cm_CompareDirsWithSubdirs", "compareDirs", 35},
    {"cm_FileSync", "sync", 48},
    {"cm_CompareFilesByContent", "compareFiles", 49},
    {"cm_IntCompareFilesByContent", "compareFiles", 49},
    // split / combine / terminal / command palette
    {"cm_Split", "split", 68},
    {"cm_Combine", "combine", 69},
    {"cm_ExecuteDOS", "terminal", -1},
    {"cm_CommandBrowser", "commandPalette", 82},
    // selection
    {"cm_SelectAll", "selectAll", 44},
    {"cm_SelectAllBoth", "selectAll", 44},
    {"cm_SelectAllFiles", "selectAll", 44},
    {"cm_SelectAllFolders", "selectAll", 44},
    {"cm_SpreadSelection", "selectMask", 39},
    {"cm_ExchangeSelection", "invertSelection", 11},
    {"cm_ExchangeSelBoth", "invertSelection", 11},
    {"cm_ExchangeSelFiles", "invertSelection", 11},
    {"cm_ExchangeSelFolders", "invertSelection", 11},
    // drives / address bar / panel arrangement
    {"cm_LeftOpenDrives", "driveLeft", -1},
    {"cm_RightOpenDrives", "driveRight", -1},
    {"cm_EditPath", "address", -1},
    {"cm_SrcPathFocus", "address", -1},
    {"cm_VerticalPanels", "orientation", 23},
    // export listing
    {"cm_SaveDetailsToFile", "export", -1},
    {"cm_SaveDetailsToFileA", "export", -1},
    {"cm_SaveDetailsToFileW", "export", -1},
};

constexpr int kMaxSubmenuDepth = 10;
constexpr int kMaxButtons = 10000;

[[nodiscard]] const TcCommandMapping* findMappingByTcName(const QString& tcName)
{
    for (const TcCommandMapping& mapping : kTcCommandMappings) {
        if (tcName.compare(QString::fromLatin1(mapping.tcName), Qt::CaseInsensitive) == 0) {
            return &mapping;
        }
    }
    return nullptr;
}

[[nodiscard]] const TcCommandMapping* findMappingByFcId(const QString& fcId)
{
    for (const TcCommandMapping& mapping : kTcCommandMappings) {
        if (fcId.compare(QString::fromLatin1(mapping.fcId), Qt::CaseInsensitive) == 0) {
            return &mapping;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Small text helpers
// ---------------------------------------------------------------------------

QString cleanValue(QString value)
{
    while (!value.isEmpty() && value.at(0) == QChar(0xFEFF)) {
        value.remove(0, 1);
    }
    return value.trimmed();
}

QString trimQuotes(const QString& value)
{
    const QString trimmed = cleanValue(value);
    if (trimmed.size() >= 2 && trimmed.at(0) == QChar(u'"') &&
        trimmed.at(trimmed.size() - 1) == QChar(u'"')) {
        return trimmed.mid(1, trimmed.size() - 2);
    }
    return trimmed;
}

bool isIntegerText(const QString& text)
{
    if (text.isEmpty()) {
        return false;
    }
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (i == 0 && (ch == QChar(u'+') || ch == QChar(u'-'))) {
            if (text.size() == 1) {
                return false;
            }
            continue;
        }
        if (!ch.isDigit()) {
            return false;
        }
    }
    return true;
}

// Parses a TC icon spec "<path>[,<index>]". Returns true (and fills the
// outputs) only when the value looks like an icon file -- a known icon
// extension, a path separator, or a "<name>,<number>" spec -- so plain
// caption text in button<N> is not mistaken for an icon.
bool parseIconSpec(const QString& rawValue, QString& pathOut, int& indexOut)
{
    const QString value = trimQuotes(rawValue);
    if (value.isEmpty()) {
        return false;
    }

    QString pathPart = value;
    int index = 0;
    bool hasIndexSuffix = false;
    const int comma = value.lastIndexOf(QChar(u','));
    if (comma > 0) {
        const QString suffix = value.mid(comma + 1).trimmed();
        bool ok = false;
        const int parsed = suffix.toInt(&ok);
        if (ok && isIntegerText(suffix)) {
            pathPart = value.left(comma).trimmed();
            index = parsed;
            hasIndexSuffix = true;
        }
    }
    pathPart = trimQuotes(pathPart);
    if (pathPart.isEmpty()) {
        return false;
    }

    static const QStringList kIconExtensions = {
        QStringLiteral("dll"), QStringLiteral("exe"),  QStringLiteral("ico"),
        QStringLiteral("icl"), QStringLiteral("png"),  QStringLiteral("bmp"),
        QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("gif"),
        QStringLiteral("svg"), QStringLiteral("webp"), QStringLiteral("cur"),
        QStringLiteral("ani"), QStringLiteral("lnk"),
    };
    const QString extension = QFileInfo(pathPart).suffix().toLower();
    bool iconLike = kIconExtensions.contains(extension) || pathPart.contains(QChar(u'/')) ||
                    pathPart.contains(QChar(u'\\'));
    if (!iconLike && hasIndexSuffix && pathPart.contains(QChar(u'.'))) {
        iconLike = true;
    }
    if (!iconLike) {
        return false;
    }

    pathOut = pathPart;
    indexOut = index;
    return true;
}

// Splits a TC param<N> string on whitespace, keeping double-quoted
// sections (including \" escapes) together. Backslashes not followed
// by a quote stay literal, so Windows paths survive intact.
QStringList splitArguments(const QString& text)
{
    QStringList result;
    QString current;
    bool inQuotes = false;
    bool hasToken = false;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (ch == QChar(u'\\') && i + 1 < text.size() && text.at(i + 1) == QChar(u'"')) {
            current += QChar(u'"');
            ++i;
            hasToken = true;
            continue;
        }
        if (ch == QChar(u'"')) {
            inQuotes = !inQuotes;
            hasToken = true;
            continue;
        }
        if (!inQuotes && ch.isSpace()) {
            if (hasToken) {
                result.append(current);
                current.clear();
                hasToken = false;
            }
            continue;
        }
        current += ch;
        hasToken = true;
    }
    if (hasToken) {
        result.append(current);
    }
    return result;
}

QString joinArguments(const QStringList& arguments)
{
    QStringList quoted;
    quoted.reserve(arguments.size());
    for (const QString& argument : arguments) {
        bool needsQuotes = argument.isEmpty();
        for (const QChar ch : argument) {
            if (ch.isSpace() || ch == QChar(u'"')) {
                needsQuotes = true;
                break;
            }
        }
        if (needsQuotes) {
            quoted.append(QStringLiteral("\"") +
                          QString(argument).replace(QStringLiteral("\""), QStringLiteral("\\\"")) +
                          QStringLiteral("\""));
        } else {
            quoted.append(argument);
        }
    }
    return quoted.join(QChar(u' '));
}

// ---------------------------------------------------------------------------
// "[TC: ...]" tooltip marker: preserves param/path/hotkey values that
// FileCommander button definitions cannot represent, so export can
// restore them. Format: [TC: <cmd>; param: ..; path: ..; hotkey: ..]
// ---------------------------------------------------------------------------

QString buildTcMarker(const QString& command, const QString& param, const QString& path,
                      const QString& hotkey)
{
    QStringList parts;
    parts.append(QStringLiteral("TC: ") + command);
    if (!param.isEmpty()) {
        parts.append(QStringLiteral("param: ") + param);
    }
    if (!path.isEmpty()) {
        parts.append(QStringLiteral("path: ") + path);
    }
    if (!hotkey.isEmpty()) {
        parts.append(QStringLiteral("hotkey: ") + hotkey);
    }
    return QStringLiteral("[") + parts.join(QStringLiteral("; ")) + QStringLiteral("]");
}

QString appendTcMarker(const QString& tooltip, const QString& marker)
{
    return tooltip.isEmpty() ? marker : tooltip + QStringLiteral(" ") + marker;
}

QString extractTcCommandFromText(const QString& text)
{
    const QRegularExpression re(QStringLiteral("(?i)\\[TC:\\s*(cm_[A-Za-z0-9_]+)"));
    const QRegularExpressionMatch match = re.match(text);
    return match.hasMatch() ? match.captured(1) : QString();
}

QString extractMarkerField(const QString& text, const QString& field)
{
    const int start = text.indexOf(QStringLiteral("[TC:"), 0, Qt::CaseInsensitive);
    if (start < 0) {
        return {};
    }
    const int end = text.indexOf(QChar(u']'), start);
    if (end < 0) {
        return {};
    }
    const QString inner = text.mid(start + 1, end - start - 1);
    const QRegularExpression re(QStringLiteral("(?i)(?:^|;\\s*)") + field +
                                QStringLiteral(":\\s*(.*?)(?=;\\s*(?:param|path|hotkey):|$)"));
    const QRegularExpressionMatch match = re.match(inner);
    return match.hasMatch() ? match.captured(1).trimmed() : QString();
}

QString stripTcMarker(const QString& text)
{
    QString stripped = text;
    stripped.remove(QRegularExpression(QStringLiteral("\\s*\\[TC:[^\\]]*\\]")));
    return stripped.trimmed();
}

// Expands the %COMMANDER_*% variables TC writes into wincmd.ini/.BAR
// paths, mirroring Double Commander's ReplaceTCEnvVars. The TC
// executable location is unknown here, so %COMMANDER_PATH% falls back
// to the config/bar directory and %COMMANDER_EXE% is left untouched.
QString expandTcEnvVars(QString text, const QString& configDir, const QString& configFile)
{
    if (text.isEmpty() || configDir.isEmpty()) {
        return text;
    }
    const QString drive =
        (configDir.size() >= 2 && configDir.at(1) == QChar(u':')) ? configDir.left(2) : QString();
    // The "\.." form must be replaced before "%COMMANDER_INI%" itself.
    text.replace(QStringLiteral("%COMMANDER_INI%\\.."), configDir, Qt::CaseInsensitive);
    if (!configFile.isEmpty()) {
        text.replace(QStringLiteral("%COMMANDER_INI%"), configFile, Qt::CaseInsensitive);
    }
    text.replace(QStringLiteral("%COMMANDER_PATH%"), configDir, Qt::CaseInsensitive);
    if (!drive.isEmpty()) {
        text.replace(QStringLiteral("%COMMANDER_DRIVE%"), drive, Qt::CaseInsensitive);
    }
    return text;
}

QString resolveTcPath(const QString& text, const QString& baseDir, const QString& configDir,
                      const QString& configFile)
{
    const QString expanded = expandTcEnvVars(trimQuotes(text), configDir, configFile);
    if (expanded.isEmpty()) {
        return {};
    }
    const QFileInfo info(expanded);
    const QString joined = info.isAbsolute() ? expanded : QDir(baseDir).filePath(expanded);
    return QDir::cleanPath(QFileInfo(joined).absoluteFilePath());
}

QString normalizedBarKey(const QString& path)
{
    return QDir::cleanPath(path).toLower();
}

ToolbarButtonDef makeSeparator()
{
    ToolbarButtonDef def;
    def.type = ToolbarButtonType::Separator;
    return def;
}

// ---------------------------------------------------------------------------
// Minimal INI reader for TC files. TC config files are either ANSI
// (with some values carrying an EF BB BF prefix marking UTF-8 content)
// or UTF-8; decoding tries UTF-8 first and falls back to the local
// 8-bit code page. Section and key names are stored lower-cased.
// ---------------------------------------------------------------------------

struct IniFile
{
    QHash<QString, QHash<QString, QString>> sections;

    [[nodiscard]] QString value(const QString& section, const QString& key) const
    {
        const auto sectionIt = sections.constFind(section);
        if (sectionIt == sections.constEnd()) {
            return {};
        }
        const auto keyIt = sectionIt.value().constFind(key);
        return keyIt == sectionIt.value().constEnd() ? QString() : keyIt.value();
    }

    [[nodiscard]] bool contains(const QString& section, const QString& key) const
    {
        const auto sectionIt = sections.constFind(section);
        return sectionIt != sections.constEnd() && sectionIt.value().contains(key);
    }
};

QString decodeIniText(const QByteArray& bytes)
{
    const auto byteAt = [&bytes](int index) -> unsigned char {
        return static_cast<unsigned char>(bytes.at(index));
    };
    const bool utf16Le = bytes.size() >= 2 && byteAt(0) == 0xFF && byteAt(1) == 0xFE;
    const bool utf16Be = bytes.size() >= 2 && byteAt(0) == 0xFE && byteAt(1) == 0xFF;
    if (utf16Le || utf16Be) {
        QVector<char16_t> units;
        for (int i = 2; i + 1 < bytes.size(); i += 2) {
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

std::optional<IniFile> parseIniFile(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    const QString text = decodeIniText(file.readAll());

    IniFile ini;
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
            const int close = line.indexOf(QChar(u']'));
            if (close > 0) {
                section = line.mid(1, close - 1).trimmed().toLower();
                if (!ini.sections.contains(section)) {
                    ini.sections.insert(section, {});
                }
                continue;
            }
        }
        const int equals = line.indexOf(QChar(u'='));
        if (equals < 0) {
            continue;
        }
        const QString key = line.left(equals).trimmed().toLower();
        if (key.isEmpty()) {
            continue;
        }
        QString value = line.mid(equals + 1).trimmed();
        while (!value.isEmpty() && value.at(0) == QChar(0xFEFF)) {
            value.remove(0, 1);
        }
        ini.sections[section][key] = value;
    }
    return ini;
}

// ---------------------------------------------------------------------------
// Import
// ---------------------------------------------------------------------------

struct ImportContext
{
    QStringList warnings;
    QSet<QString> visitedBars;  // normalized absolute paths, cycle guard
    QString configDir;
    QString configFile;
};

QList<ToolbarButtonDef> importButtonsFromBar(const QString& absoluteBarPath, ImportContext& context,
                                             int depth)
{
    QList<ToolbarButtonDef> result;
    context.visitedBars.insert(normalizedBarKey(absoluteBarPath));

    const std::optional<IniFile> ini = parseIniFile(absoluteBarPath);
    if (!ini.has_value()) {
        context.warnings.append(QStringLiteral("Cannot read button bar file '%1'.").arg(absoluteBarPath));
        return result;
    }
    const QHash<QString, QString> section = ini->sections.value(QStringLiteral("buttonbar"));
    const auto sectionValue = [&section](const QString& key) { return cleanValue(section.value(key)); };
    const auto sectionContains = [&section](const QString& key) { return section.contains(key); };

    // Highest <N> among button<N>/cmd<N>/... keys (for a missing or
    // wrong Buttoncount we still know where the buttons end).
    int maxIndex = 0;
    const QRegularExpression keyRe(
        QStringLiteral("^(?:button|cmd|param|path|menu|iconic|hotkey|misk|icon|tooltip|hint)(\\d+)$"));
    for (auto it = section.constBegin(); it != section.constEnd(); ++it) {
        const QRegularExpressionMatch match = keyRe.match(it.key());
        if (match.hasMatch()) {
            maxIndex = qMax(maxIndex, match.captured(1).toInt());
        }
    }

    bool countOk = false;
    int expected = sectionValue(QStringLiteral("buttoncount")).toInt(&countOk);
    if (!countOk || expected <= 0) {
        if (maxIndex > 0) {
            context.warnings.append(
                QStringLiteral("Button bar '%1' has no usable Buttoncount; assuming %2 buttons.")
                    .arg(absoluteBarPath)
                    .arg(maxIndex));
            expected = maxIndex;
        } else {
            context.warnings.append(
                QStringLiteral("Button bar '%1' contains no buttons.").arg(absoluteBarPath));
            return result;
        }
    }
    if (expected > kMaxButtons) {
        context.warnings.append(QStringLiteral("Button bar '%1' declares %2 buttons; only the first %3 "
                                               "are imported.")
                                    .arg(absoluteBarPath)
                                    .arg(expected)
                                    .arg(kMaxButtons));
        expected = kMaxButtons;
    }

    const QString barDir = QFileInfo(absoluteBarPath).absolutePath();

    for (int n = 1; n <= expected; ++n) {
        const QString suffix = QString::number(n);
        const auto key = [&suffix](const char* prefix) {
            return QString::fromLatin1(prefix) + suffix;
        };
        const bool anyKey = sectionContains(key("button")) || sectionContains(key("cmd")) ||
                            sectionContains(key("param")) || sectionContains(key("path")) ||
                            sectionContains(key("menu")) || sectionContains(key("iconic")) ||
                            sectionContains(key("hotkey")) || sectionContains(key("misk")) ||
                            sectionContains(key("icon")) || sectionContains(key("tooltip")) ||
                            sectionContains(key("hint"));
        if (!anyKey) {
            if (n > maxIndex) {
                context.warnings.append(
                    QStringLiteral("Button bar '%1' declares %2 buttons but button %3 is missing; "
                                   "stopped there.")
                        .arg(absoluteBarPath)
                        .arg(expected)
                        .arg(n));
                break;
            }
            context.warnings.append(
                QStringLiteral("Button %1 in '%2' is missing; skipped.").arg(n).arg(absoluteBarPath));
            continue;
        }

        const QString buttonText = sectionValue(key("button"));
        const QString cmdText = trimQuotes(sectionValue(key("cmd")));
        QString menuText = sectionValue(key("menu"));
        if (menuText.isEmpty()) {
            menuText = sectionValue(key("tooltip"));
        }
        if (menuText.isEmpty()) {
            menuText = sectionValue(key("hint"));
        }
        const QString paramText = sectionValue(key("param"));
        const QString pathText = trimQuotes(sectionValue(key("path")));
        const QString iconicText = sectionValue(key("iconic"));
        QString hotkeyText = sectionValue(key("hotkey"));
        if (hotkeyText.isEmpty()) {
            hotkeyText = sectionValue(key("misk"));
        }

        // Double Commander's own .bar files mark separators with
        // menu<N>="-"; TC marks them with an empty button<N> (and an
        // empty cmd<N>). An entry with a command but an empty
        // button<N> is a normal button without an icon (export writes
        // those), hence the cmd<N> half of the TC separator check; an
        // entry with only a label/icon and no command is skipped below.
        if (menuText == QStringLiteral("-") || (cmdText.isEmpty() && buttonText.isEmpty())) {
            result.append(makeSeparator());
            continue;
        }
        if (cmdText.isEmpty()) {
            context.warnings.append(QStringLiteral("Button %1 in '%2' has a label/icon but no "
                                                   "command; skipped.")
                                        .arg(n)
                                        .arg(absoluteBarPath));
            continue;
        }

        // button<N> is the icon spec in real TC/DC bars; a value that
        // does not look like an icon file is kept as the button label.
        QString iconPath;
        int iconIndex = 0;
        QString buttonLabel;
        if (!parseIconSpec(buttonText, iconPath, iconIndex)) {
            buttonLabel = buttonText;
        } else {
            iconPath = expandTcEnvVars(iconPath, context.configDir, context.configFile);
        }

        // iconic<N>=1 marks a sub-bar. A non-numeric iconic<N> is
        // tolerated as an icon spec (some writers abuse the key).
        bool iconicFlag = false;
        if (!iconicText.isEmpty()) {
            bool ok = false;
            const int flagValue = iconicText.toInt(&ok);
            if (ok) {
                iconicFlag = flagValue != 0;
            } else if (iconPath.isEmpty()) {
                QString parsedPath;
                int parsedIndex = 0;
                if (parseIconSpec(iconicText, parsedPath, parsedIndex)) {
                    iconPath = expandTcEnvVars(parsedPath, context.configDir, context.configFile);
                    iconIndex = parsedIndex;
                }
            }
        }
        if (iconPath.isEmpty()) {
            QString parsedPath;
            int parsedIndex = 0;
            if (parseIconSpec(sectionValue(key("icon")), parsedPath, parsedIndex)) {
                iconPath = expandTcEnvVars(parsedPath, context.configDir, context.configFile);
                iconIndex = parsedIndex;
            }
        }

        const bool looksLikeCm =
            cmdText.size() >= 3 && cmdText.left(3).compare(QStringLiteral("cm_"), Qt::CaseInsensitive) == 0;
        const bool cmdIsBar =
            QFileInfo(cmdText).suffix().compare(QStringLiteral("bar"), Qt::CaseInsensitive) == 0;

        if (iconicFlag || cmdIsBar) {
            ToolbarButtonDef def;
            def.type = ToolbarButtonType::Submenu;
            def.label = buttonLabel;
            def.iconPath = iconPath;
            def.iconIndex = iconIndex;
            def.tooltip = menuText;
            if (!paramText.isEmpty() || !pathText.isEmpty() || !hotkeyText.isEmpty()) {
                def.tooltip = appendTcMarker(def.tooltip,
                                             buildTcMarker(cmdText, paramText, pathText, hotkeyText));
                context.warnings.append(QStringLiteral("Sub-bar button %1 in '%2': parameters, start "
                                                       "path and hotkey have no FileCommander "
                                                       "equivalent and were ignored (kept in the tooltip).")
                                            .arg(n)
                                            .arg(absoluteBarPath));
            }

            const QString subBarPath =
                resolveTcPath(cmdText, barDir, context.configDir, context.configFile);
            if (subBarPath.isEmpty()) {
                context.warnings.append(
                    QStringLiteral("Sub-bar button %1 in '%2' has no usable sub-bar file; imported "
                                   "as an empty submenu.")
                        .arg(n)
                        .arg(absoluteBarPath));
            } else if (depth >= kMaxSubmenuDepth) {
                context.warnings.append(
                    QStringLiteral("Sub-bar button %1 in '%2' exceeds the maximum submenu depth "
                                   "(%3); imported as an empty submenu referencing '%4'.")
                        .arg(n)
                        .arg(absoluteBarPath)
                        .arg(kMaxSubmenuDepth)
                        .arg(subBarPath));
            } else if (context.visitedBars.contains(normalizedBarKey(subBarPath))) {
                context.warnings.append(
                    QStringLiteral("Sub-bar button %1 in '%2' references '%3', which was already "
                                   "imported (cycle); imported as an empty submenu.")
                        .arg(n)
                        .arg(absoluteBarPath)
                        .arg(subBarPath));
            } else if (!QFileInfo::exists(subBarPath)) {
                context.warnings.append(
                    QStringLiteral("Sub-bar button %1 in '%2' references '%3', which does not exist; "
                                   "imported as an empty submenu.")
                        .arg(n)
                        .arg(absoluteBarPath)
                        .arg(subBarPath));
            } else {
                def.children = importButtonsFromBar(subBarPath, context, depth + 1);
            }
            result.append(def);
            continue;
        }

        if (looksLikeCm) {
            const TcCommandMapping* mapping = findMappingByTcName(cmdText);
            if (mapping != nullptr) {
                ToolbarButtonDef def;
                def.type = ToolbarButtonType::Action;
                def.id = QString::fromLatin1(mapping->fcId);
                def.label = buttonLabel;
                def.iconPath = iconPath;
                def.iconIndex = iconIndex;
                def.tooltip = menuText;

                QStringList ignored;
                if (!paramText.isEmpty()) {
                    ignored.append(QStringLiteral("parameters"));
                }
                if (!pathText.isEmpty()) {
                    ignored.append(QStringLiteral("start path"));
                }
                if (!hotkeyText.isEmpty()) {
                    ignored.append(QStringLiteral("hotkey"));
                }
                if (!ignored.isEmpty()) {
                    def.tooltip =
                        appendTcMarker(def.tooltip,
                                       buildTcMarker(cmdText, paramText, pathText, hotkeyText));
                    context.warnings.append(
                        QStringLiteral("Button %1 in '%2': TC command '%3' has %4, which the "
                                       "FileCommander action '%5' cannot take; the value was "
                                       "ignored and preserved in the tooltip.")
                            .arg(n)
                            .arg(absoluteBarPath)
                            .arg(cmdText)
                            .arg(ignored.join(QStringLiteral(", ")))
                            .arg(def.id));
                }
                result.append(def);
            } else {
                // No FileCommander equivalent: mirror Double Commander
                // and import a disabled-looking placeholder program.
                ToolbarButtonDef def;
                def.type = ToolbarButtonType::Program;
                def.command = QStringLiteral("???: ") + cmdText;
                def.label = buttonLabel.isEmpty() ? cmdText : buttonLabel;
                def.iconPath = iconPath;
                def.iconIndex = iconIndex;
                def.arguments =
                    splitArguments(expandTcEnvVars(paramText, context.configDir, context.configFile));
                const QString note =
                    QStringLiteral("No FileCommander equivalent for TC command '%1'").arg(cmdText);
                def.tooltip = menuText.isEmpty() ? note : menuText + QStringLiteral(" (") + note +
                                                        QStringLiteral(")");
                if (!pathText.isEmpty() || !hotkeyText.isEmpty()) {
                    def.tooltip = appendTcMarker(def.tooltip,
                                                 buildTcMarker(cmdText, QString(), pathText, hotkeyText));
                }
                context.warnings.append(
                    QStringLiteral("Button %1 in '%2': no FileCommander equivalent for TC command "
                                   "'%3'; imported as a placeholder program button.")
                        .arg(n)
                        .arg(absoluteBarPath)
                        .arg(cmdText));
                result.append(def);
            }
            continue;
        }

        // Plain program button.
        ToolbarButtonDef def;
        def.type = ToolbarButtonType::Program;
        def.command = expandTcEnvVars(cmdText, context.configDir, context.configFile);
        def.label = buttonLabel;
        def.iconPath = iconPath;
        def.iconIndex = iconIndex;
        def.tooltip = menuText;
        def.arguments =
            splitArguments(expandTcEnvVars(paramText, context.configDir, context.configFile));
        if (!pathText.isEmpty() || !hotkeyText.isEmpty()) {
            def.tooltip =
                appendTcMarker(def.tooltip, buildTcMarker(cmdText, QString(), pathText, hotkeyText));
            QStringList ignored;
            if (!pathText.isEmpty()) {
                ignored.append(QStringLiteral("start path"));
            }
            if (!hotkeyText.isEmpty()) {
                ignored.append(QStringLiteral("hotkey"));
            }
            context.warnings.append(
                QStringLiteral("Button %1 in '%2': program '%3' has %4, which FileCommander "
                               "program buttons cannot represent; the value was ignored and "
                               "preserved in the tooltip.")
                    .arg(n)
                    .arg(absoluteBarPath)
                    .arg(def.command)
                    .arg(ignored.join(QStringLiteral(", "))));
        }
        result.append(def);
    }

    return result;
}

// ---------------------------------------------------------------------------
// Export
// ---------------------------------------------------------------------------

struct ExportContext
{
    QString targetDir;
    QString baseName;
    QString timestamp;
    int nextSubBarIndex = 1;
};

QString iconSpecFor(const ToolbarButtonDef& def, int fallbackTcIcon)
{
    if (!def.iconPath.isEmpty()) {
        return def.iconPath + QStringLiteral(",") + QString::number(def.iconIndex);
    }
    if (fallbackTcIcon >= 0) {
        return QStringLiteral("wcmicons.dll,%1").arg(fallbackTcIcon);
    }
    return {};
}

// The TC-side tooltip (menu<N>): the button tooltip with any "[TC: ...]"
// marker removed, falling back to the label (TC has no separate caption
// field). The "no equivalent" note generated for placeholder buttons is
// stripped again so it does not end up in the exported file.
QString menuTextFor(const ToolbarButtonDef& def)
{
    QString menu = stripTcMarker(def.tooltip).trimmed();
    menu.remove(QRegularExpression(
        QStringLiteral("\\s*\\(No FileCommander equivalent for TC command '[^']*'\\)")));
    menu.remove(QRegularExpression(
        QStringLiteral("^No FileCommander equivalent for TC command '[^']*'$")));
    menu = menu.trimmed();
    if (!menu.isEmpty()) {
        return menu;
    }

    QString label = stripTcMarker(def.label);
    if (def.type == ToolbarButtonType::Program &&
        def.command.startsWith(QStringLiteral("???:")) &&
        label == def.command.mid(4).trimmed()) {
        // Placeholder label synthesized on import from the cm_* name.
        return {};
    }
    return label;
}

QString markerFieldFor(const ToolbarButtonDef& def, const QString& field)
{
    QString value = extractMarkerField(def.tooltip, field);
    if (value.isEmpty()) {
        value = extractMarkerField(def.label, field);
    }
    return value;
}

struct PendingBarEntry
{
    QString button;
    QString cmd;
    QString param;
    QString path;
    QString menu;
    int iconic = 0;
};

bool writeBarFile(const QList<ToolbarButtonDef>& buttons, const QString& filePath, ExportContext& context,
                  int depth, QString& errorMessage)
{
    if (depth > kMaxSubmenuDepth) {
        errorMessage = QStringLiteral("Submenu nesting in '%1' exceeds the maximum depth of %2.")
                           .arg(filePath)
                           .arg(kMaxSubmenuDepth);
        return false;
    }

    QList<PendingBarEntry> entries;
    entries.reserve(buttons.size());
    for (const ToolbarButtonDef& def : buttons) {
        switch (def.type) {
        case ToolbarButtonType::Separator: {
            entries.append(PendingBarEntry{});
            break;
        }
        case ToolbarButtonType::Action: {
            if (def.id.isEmpty()) {
                continue;
            }
            QString cmd;
            int tcIcon = -1;
            if (const TcCommandMapping* mapping = findMappingByFcId(def.id); mapping != nullptr) {
                cmd = QString::fromLatin1(mapping->tcName);
                tcIcon = mapping->tcIcon;
            } else {
                QString recovered = extractTcCommandFromText(def.tooltip);
                if (recovered.isEmpty()) {
                    recovered = extractTcCommandFromText(def.label);
                }
                if (!recovered.isEmpty()) {
                    cmd = recovered;
                    if (const TcCommandMapping* recoveredMapping = findMappingByTcName(recovered);
                        recoveredMapping != nullptr) {
                        tcIcon = recoveredMapping->tcIcon;
                    }
                } else {
                    // Mirror Double Commander: write the command itself.
                    cmd = def.id;
                }
            }
            PendingBarEntry entry;
            entry.button = iconSpecFor(def, tcIcon);
            entry.cmd = cmd;
            entry.param = markerFieldFor(def, QStringLiteral("param"));
            entry.path = markerFieldFor(def, QStringLiteral("path"));
            entry.menu = menuTextFor(def);
            entry.iconic = 0;
            entries.append(entry);
            break;
        }
        case ToolbarButtonType::Program: {
            const QString commandText = def.command.trimmed();
            if (commandText.isEmpty()) {
                continue;
            }
            QString cmd = commandText;
            if (cmd.startsWith(QStringLiteral("???: "))) {
                cmd = cmd.mid(5).trimmed();
            } else if (cmd.startsWith(QStringLiteral("???:"))) {
                cmd = cmd.mid(4).trimmed();
            }
            PendingBarEntry entry;
            entry.button = iconSpecFor(def, -1);
            entry.cmd = cmd;
            entry.param =
                def.arguments.isEmpty() ? markerFieldFor(def, QStringLiteral("param"))
                                        : joinArguments(def.arguments);
            entry.path = markerFieldFor(def, QStringLiteral("path"));
            entry.menu = menuTextFor(def);
            entry.iconic = 0;
            entries.append(entry);
            break;
        }
        case ToolbarButtonType::Submenu: {
            const QString subBarName =
                QStringLiteral("%1_SubBar%2_%3.BAR")
                    .arg(context.baseName,
                         QString::number(context.nextSubBarIndex++).rightJustified(2, QChar(u'0')),
                         context.timestamp);
            const QString subBarPath =
                QDir::cleanPath(QFileInfo(QDir(context.targetDir).filePath(subBarName)).absoluteFilePath());
            if (!writeBarFile(def.children, subBarPath, context, depth + 1, errorMessage)) {
                return false;
            }
            PendingBarEntry entry;
            entry.button = iconSpecFor(def, -1);
            entry.cmd = subBarPath;
            entry.menu = menuTextFor(def);
            entry.iconic = 1;
            entries.append(entry);
            break;
        }
        }
    }

    QStringList lines;
    lines.append(QStringLiteral("[Buttonbar]"));
    lines.append(QStringLiteral("Buttoncount=%1").arg(entries.size()));
    for (int i = 0; i < entries.size(); ++i) {
        const PendingBarEntry& entry = entries.at(i);
        const QString suffix = QString::number(i + 1);
        lines.append(QStringLiteral("button") + suffix + QStringLiteral("=") + entry.button);
        lines.append(QStringLiteral("cmd") + suffix + QStringLiteral("=") + entry.cmd);
        if (!entry.param.isEmpty()) {
            lines.append(QStringLiteral("param") + suffix + QStringLiteral("=") + entry.param);
        }
        if (!entry.path.isEmpty()) {
            lines.append(QStringLiteral("path") + suffix + QStringLiteral("=") + entry.path);
        }
        if (!entry.menu.isEmpty()) {
            lines.append(QStringLiteral("menu") + suffix + QStringLiteral("=") + entry.menu);
        }
        lines.append(QStringLiteral("iconic") + suffix + QStringLiteral("=") +
                     QString::number(entry.iconic));
    }

    const QString dir = QFileInfo(filePath).absolutePath();
    if (!QDir().mkpath(dir)) {
        errorMessage = QStringLiteral("Cannot create directory '%1' for the button bar file.").arg(dir);
        return false;
    }

    const QString content =
        QChar(0xFEFF) + lines.join(QStringLiteral("\r\n")) + QStringLiteral("\r\n");
    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        errorMessage =
            QStringLiteral("Cannot write button bar file '%1': %2").arg(filePath, file.errorString());
        return false;
    }
    const QByteArray bytes = content.toUtf8();
    if (file.write(bytes) != bytes.size()) {
        errorMessage =
            QStringLiteral("Cannot write button bar file '%1': %2").arg(filePath, file.errorString());
        file.close();
        return false;
    }
    file.close();
    if (file.error() != QFile::NoError) {
        errorMessage =
            QStringLiteral("Cannot write button bar file '%1': %2").arg(filePath, file.errorString());
        return false;
    }
    return true;
}

}  // namespace

QString fcActionIdForTcCommand(const QString& tcName)
{
    const TcCommandMapping* mapping = findMappingByTcName(tcName);
    return mapping != nullptr ? QString::fromLatin1(mapping->fcId) : QString();
}

QString tcCommandForFcActionId(const QString& fcId)
{
    const TcCommandMapping* mapping = findMappingByFcId(fcId);
    return mapping != nullptr ? QString::fromLatin1(mapping->tcName) : QString();
}

TcBarImportResult importTcBarFile(const QString& path)
{
    TcBarImportResult result;
    if (path.trimmed().isEmpty()) {
        result.warnings.append(QStringLiteral("Empty button bar path."));
        return result;
    }

    const QFileInfo inputInfo(path);
    if (!inputInfo.exists()) {
        result.warnings.append(QStringLiteral("Button bar file '%1' does not exist.").arg(path));
        return result;
    }

    const std::optional<IniFile> ini = parseIniFile(inputInfo.absoluteFilePath());
    if (!ini.has_value()) {
        result.warnings.append(QStringLiteral("Cannot read button bar file '%1'.").arg(path));
        return result;
    }

    const QString configDir = inputInfo.absolutePath();
    QString configFile = inputInfo.absoluteFilePath();
    QString barPath;

    const bool isBarFile = ini->contains(QStringLiteral("buttonbar"), QStringLiteral("buttoncount")) ||
                           ini->contains(QStringLiteral("buttonbar"), QStringLiteral("cmd1")) ||
                           ini->contains(QStringLiteral("buttonbar"), QStringLiteral("button1"));
    if (isBarFile) {
        barPath = QDir::cleanPath(inputInfo.absoluteFilePath());
        // No separate wincmd.ini is known in this mode; %COMMANDER_INI%
        // inside the bar then refers to the bar file itself (an
        // approximation -- use the wincmd.ini entry point for exact
        // expansion).
        configFile = barPath;
    } else {
        const QString pointed = trimQuotes(ini->value(QStringLiteral("buttonbar"),
                                                      QStringLiteral("buttonbar")));
        const QString fallback = QDir(configDir).filePath(QStringLiteral("DEFAULT.bar"));
        if (!pointed.isEmpty()) {
            const QString resolved = resolveTcPath(pointed, configDir, configDir, configFile);
            if (QFileInfo::exists(resolved)) {
                barPath = resolved;
            } else if (QFileInfo::exists(fallback)) {
                result.warnings.append(
                    QStringLiteral("Button bar '%1' pointed to by '%2' does not exist; using "
                                   "'%3' instead.")
                        .arg(resolved)
                        .arg(path)
                        .arg(fallback));
                barPath = QDir::cleanPath(QFileInfo(fallback).absoluteFilePath());
            } else {
                result.warnings.append(
                    QStringLiteral("Button bar '%1' pointed to by '%2' does not exist.")
                        .arg(resolved)
                        .arg(path));
                return result;
            }
        } else if (QFileInfo::exists(fallback)) {
            result.warnings.append(
                QStringLiteral("'%1' has no [Buttonbar] Buttonbar entry; using '%2' instead.")
                    .arg(path)
                    .arg(fallback));
            barPath = QDir::cleanPath(QFileInfo(fallback).absoluteFilePath());
        } else {
            result.warnings.append(
                QStringLiteral("'%1' is neither a TC .BAR file nor a wincmd.ini with a "
                               "[Buttonbar] Buttonbar entry.")
                    .arg(path));
            return result;
        }
    }

    ImportContext context;
    context.configDir = configDir;
    context.configFile = configFile;
    context.visitedBars.insert(normalizedBarKey(barPath));

    ToolbarDef toolbar;
    toolbar.name = QFileInfo(barPath).completeBaseName();
    if (toolbar.name.isEmpty()) {
        toolbar.name = QFileInfo(barPath).fileName();
    }
    toolbar.buttons = importButtonsFromBar(barPath, context, 0);
    result.warnings = context.warnings;
    result.toolbars.append(toolbar);
    return result;
}

bool exportTcBarFile(const QList<ToolbarDef>& toolbars, const QString& path, QString* errorMessage)
{
    const auto fail = [errorMessage](const QString& message) {
        if (errorMessage != nullptr) {
            *errorMessage = message;
        }
        return false;
    };

    if (errorMessage != nullptr) {
        *errorMessage = QString();
    }
    if (toolbars.isEmpty()) {
        return fail(QStringLiteral("Cannot export a button bar: no toolbar was given."));
    }
    if (path.trimmed().isEmpty()) {
        return fail(QStringLiteral("Cannot export a button bar: the target path is empty."));
    }

    const QString targetPath = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    ExportContext context;
    context.targetDir = QFileInfo(targetPath).absolutePath();
    context.baseName = QFileInfo(targetPath).completeBaseName();
    if (context.baseName.isEmpty()) {
        context.baseName = QStringLiteral("Toolbar");
    }
    context.timestamp =
        QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_hhmmss"));

    QString writeError;
    if (!writeBarFile(toolbars.first().buttons, targetPath, context, 0, writeError)) {
        return fail(writeError);
    }
    return true;
}

}  // namespace fc
