#include "fcui/TcUsercmdImport.h"

#include "fcui/ToolbarTcBar.h"

#include <QFile>
#include <QFileInfo>
#include <QHash>

namespace fc {
namespace {

// ---------------------------------------------------------------------------
// Total Commander INI reader.
//
// QSettings' INI reader cannot be used for TC files: they are commonly
// UTF-16 (with a BOM), and QSettings treats '\' as an escape character, so a
// literal Windows path such as "%COMMANDER_PATH%\scripts\Hidcon.exe" would
// lose its backslashes (and "\t" would even become a tab). TC stores every
// value verbatim. This reader decodes the BOM-marked encodings and keeps the
// values literal, mirroring the INI reader in ToolbarTcBar.cpp; sections keep
// their file order.
// ---------------------------------------------------------------------------

struct IniSection
{
    QString name;
    QHash<QString, QString> values;  // keys lower-cased
};

struct IniDocument
{
    QList<IniSection> sections;       // file order, duplicate sections merged
    QHash<QString, int> indexByName;  // lower-cased section name -> position
};

QString decodeIniText(const QByteArray& bytes)
{
    const auto byteAt = [&bytes](int index) { return static_cast<unsigned char>(bytes.at(index)); };
    if (bytes.size() >= 2) {
        const bool utf16Le = byteAt(0) == 0xFF && byteAt(1) == 0xFE;
        const bool utf16Be = byteAt(0) == 0xFE && byteAt(1) == 0xFF;
        if (utf16Le || utf16Be) {
            const int unitCount = (bytes.size() - 2) / 2;
            if (unitCount == 0) {
                return QString();
            }
            QList<char16_t> units;
            units.reserve(unitCount);
            for (int i = 0; i < unitCount; ++i) {
                const auto first = byteAt(2 + i * 2);
                const auto second = byteAt(3 + i * 2);
                units.append(utf16Le ? static_cast<char16_t>(first | (second << 8))
                                     : static_cast<char16_t>((first << 8) | second));
            }
            return QString::fromUtf16(units.constData(), units.size());
        }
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

IniDocument parseIniText(const QString& text)
{
    IniDocument document;
    int currentIndex = -1;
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
                const QString name = line.mid(1, close - 1).trimmed();
                if (!name.isEmpty()) {
                    const auto existing = document.indexByName.constFind(name.toLower());
                    if (existing != document.indexByName.constEnd()) {
                        currentIndex = existing.value();
                    } else {
                        IniSection section;
                        section.name = name;
                        document.indexByName.insert(name.toLower(), document.sections.size());
                        document.sections.append(section);
                        currentIndex = document.sections.size() - 1;
                    }
                }
                continue;
            }
        }
        const int equals = line.indexOf(QChar(u'='));
        if (equals <= 0 || currentIndex < 0) {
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
        document.sections[currentIndex].values.insert(key, value);
    }
    return document;
}

// ---------------------------------------------------------------------------
// Small text helpers
// ---------------------------------------------------------------------------

// Removes one pair of surrounding double quotes (TC often quotes cmd=).
QString trimQuotes(const QString& value)
{
    const QString trimmed = value.trimmed();
    if (trimmed.size() >= 2 && trimmed.at(0) == QChar(u'"') && trimmed.at(trimmed.size() - 1) == QChar(u'"')) {
        return trimmed.mid(1, trimmed.size() - 2);
    }
    return trimmed;
}

// Splits a TC param= string on whitespace, keeping double-quoted sections
// (including \" escapes) together. Backslashes not followed by a quote stay
// literal, so Windows paths survive intact. Same algorithm as ToolbarTcBar.cpp.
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

// FileCommander's placeholder grammar (PlaceholderExpander.h) expands these
// variable letters; %NAME% environment variables are handled separately.
// Total Commander knows many more placeholders, which FileCommander leaves in
// the argument text untouched.
bool isFcPlaceholderLetter(QChar ch)
{
    switch (ch.unicode()) {
    case u'f':
    case u'd':
    case u'z':
    case u'o':
    case u'e':
    case u'v':
    case u'a':
    case u'n':
    case u'p':
    case u't':
    case u'D':
    case u'Z':
    case u'A':
    case u'F':
    case u'L':
    case u'R':
    case u'P':
    case u'T':
    case u'N':
        return true;
    default:
        return false;
    }
}

// Returns the TC placeholders in text that FileCommander does not expand.
// %NAME% environment variables and %% count as supported.
QStringList unsupportedPlaceholders(const QString& text)
{
    QStringList result;
    for (int i = 0; i + 1 < text.size(); ++i) {
        if (text.at(i) != QChar(u'%')) {
            continue;
        }
        // %NAME% environment variable: at least two name characters and a
        // closing %.
        int nameEnd = i + 1;
        while (nameEnd < text.size() && (text.at(nameEnd).isLetterOrNumber() || text.at(nameEnd) == QChar(u'_'))) {
            ++nameEnd;
        }
        if (nameEnd - (i + 1) >= 2 && nameEnd < text.size() && text.at(nameEnd) == QChar(u'%')) {
            i = nameEnd;
            continue;
        }
        const QChar next = text.at(i + 1);
        if (next == QChar(u'%')) {
            ++i;
            continue;
        }
        if (next == QChar(u'|')) {
            result.append(QStringLiteral("%|...|"));
            continue;
        }
        if (!next.isLetter()) {
            continue;
        }
        if (!isFcPlaceholderLetter(next)) {
            result.append(QStringLiteral("%") + next);
        } else if (i + 3 < text.size() && text.at(i + 2) == QChar(u':') && text.at(i + 3) == QChar(u'~')) {
            // TC substring field, e.g. %N:~2,5.
            result.append(QStringLiteral("%1:~...").arg(next));
        }
    }
    result.removeDuplicates();
    return result;
}

// ---------------------------------------------------------------------------
// Button field helpers
// ---------------------------------------------------------------------------

// button= is the TC button icon: "<path>[,<index>]". A .bar file cannot be
// used as an icon and is dropped.
void applyIcon(const QString& rawValue, const QString& sectionName, ToolbarButtonDef& button,
               TcUsercmdImportResult& result)
{
    const QString value = trimQuotes(rawValue);
    if (value.isEmpty()) {
        return;
    }

    QString pathPart = value;
    int iconIndex = 0;
    const int comma = value.lastIndexOf(QChar(u','));
    if (comma > 0) {
        bool ok = false;
        const int parsed = value.mid(comma + 1).trimmed().toInt(&ok);
        if (ok) {
            pathPart = value.left(comma).trimmed();
            iconIndex = parsed;
        }
    }
    if (pathPart.isEmpty()) {
        result.warnings.append(
            QStringLiteral("Section [%1]: button= has no usable icon path; ignored.").arg(sectionName));
        return;
    }
    if (QFileInfo(pathPart).suffix().compare(QStringLiteral("bar"), Qt::CaseInsensitive) == 0) {
        result.warnings.append(
            QStringLiteral("Section [%1]: button= references the button bar '%2'; a .bar file cannot be "
                           "imported as an icon, so it was dropped.")
                .arg(sectionName, pathPart));
        return;
    }
    button.iconPath = pathPart;
    button.iconIndex = iconIndex;
}

void applyOptionalFields(const IniSection& section, ToolbarButtonDef& button, TcUsercmdImportResult& result)
{
    applyIcon(section.values.value(QStringLiteral("button")), section.name, button, result);

    const QString iconic = section.values.value(QStringLiteral("iconic")).trimmed();
    if (!iconic.isEmpty() && iconic != QStringLiteral("0")) {
        result.warnings.append(QStringLiteral("Section [%1]: iconic=%2 has no FileCommander equivalent; ignored.")
                                   .arg(section.name, iconic));
    }
}

}  // namespace

TcUsercmdImportResult importTcUsercmdFile(const QString& iniPath, const QString& toolbarName)
{
    TcUsercmdImportResult result;

    const QString path = iniPath.trimmed();
    if (path.isEmpty()) {
        result.warnings.append(QStringLiteral("Empty user command file path."));
        return result;
    }

    QFile file(path);
    if (!file.exists()) {
        result.warnings.append(QStringLiteral("User command file '%1' does not exist.").arg(path));
        return result;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        result.warnings.append(QStringLiteral("Cannot read user command file '%1': %2").arg(path, file.errorString()));
        return result;
    }
    const IniDocument document = parseIniText(decodeIniText(file.readAll()));
    file.close();

    ToolbarDef toolbar;
    const QString requestedName = toolbarName.trimmed();
    toolbar.name = requestedName.isEmpty() ? QStringLiteral("TC User Commands") : requestedName;

    int sectionCount = 0;
    int tcInstallReferences = 0;
    for (const IniSection& section : document.sections) {
        if (!section.name.startsWith(QStringLiteral("em_"), Qt::CaseInsensitive)) {
            continue;
        }
        ++sectionCount;

        // TC's cmd= is the program (or internal command); one pair of
        // surrounding quotes is common and removed.
        const QString cmd = trimQuotes(section.values.value(QStringLiteral("cmd")));
        if (cmd.isEmpty()) {
            result.warnings.append(QStringLiteral("Section [%1] has no cmd= value; skipped.").arg(section.name));
            ++result.skipped;
            continue;
        }

        const QString menu = section.values.value(QStringLiteral("menu")).trimmed();
        const QString tooltip = section.values.value(QStringLiteral("tooltip")).trimmed();
        const QString param = section.values.value(QStringLiteral("param")).trimmed();
        const QString startPath = section.values.value(QStringLiteral("path")).trimmed();
        const QString startDir = section.values.value(QStringLiteral("startdir")).trimmed();
        const QString workingDirectory = startPath.isEmpty() ? startDir : startPath;

        ToolbarButtonDef button;
        button.label = menu.isEmpty() ? section.name : menu;
        button.tooltip = tooltip;

        const bool isInternalCommand =
            cmd.size() >= 3 && cmd.left(3).compare(QStringLiteral("cm_"), Qt::CaseInsensitive) == 0;
        if (isInternalCommand) {
            // Reuse the cm_* -> FileCommander action-id table of
            // ToolbarTcBar.cpp through its public lookup.
            const QString actionId = fcActionIdForTcCommand(cmd);
            if (actionId.isEmpty()) {
                result.warnings.append(
                    QStringLiteral("No FileCommander equivalent for TC command '%1' (section [%2]); skipped.")
                        .arg(cmd, section.name));
                ++result.skipped;
                continue;
            }
            button.type = ToolbarButtonType::Action;
            button.id = actionId;
            applyOptionalFields(section, button, result);
            if (!param.isEmpty() || !workingDirectory.isEmpty()) {
                result.warnings.append(
                    QStringLiteral("Section [%1]: TC command '%2' has parameters or a start path that "
                                   "FileCommander action '%3' cannot take; ignored.")
                        .arg(section.name, cmd, actionId));
            }
            toolbar.buttons.append(button);
            ++result.importedCommands;
            ++result.importedActions;
            continue;
        }

        button.type = ToolbarButtonType::Program;
        button.command = cmd;
        button.arguments = splitArguments(param);
        button.workingDirectory = workingDirectory;
        applyOptionalFields(section, button, result);

        if (cmd.contains(QStringLiteral("%COMMANDER_PATH%"), Qt::CaseInsensitive)) {
            ++tcInstallReferences;
        }

        QStringList placeholderTexts;
        placeholderTexts.append(button.command);
        placeholderTexts += button.arguments;
        placeholderTexts.append(button.workingDirectory);
        QStringList unsupported;
        for (const QString& text : placeholderTexts) {
            unsupported.append(unsupportedPlaceholders(text));
        }
        unsupported.removeDuplicates();
        if (!unsupported.isEmpty()) {
            result.warnings.append(
                QStringLiteral("Section [%1]: TC placeholder(s) %2 are not expanded by FileCommander; "
                               "they are passed literally.")
                    .arg(section.name, unsupported.join(QStringLiteral(", "))));
        }

        toolbar.buttons.append(button);
        ++result.importedCommands;
    }

    if (sectionCount == 0) {
        result.warnings.append(QStringLiteral("No [em_*] user command sections found in '%1'.").arg(path));
    }
    if (tcInstallReferences > 0) {
        result.warnings.append(
            QStringLiteral("%1 imported command(s) reference %COMMANDER_PATH%; the literal paths point "
                           "into the Total Commander installation and must be adjusted after import.")
                .arg(tcInstallReferences));
    }

    result.toolbars.append(toolbar);
    return result;
}

}  // namespace fc
