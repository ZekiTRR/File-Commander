#include "fcui/ToolbarDefinitions.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <optional>

namespace fc {
namespace {

QString attribute(const QXmlStreamReader& reader, const char* name)
{
    return reader.attributes().value(QLatin1String(name)).toString();
}

bool isValidPosition(const QString& position)
{
    return position == QStringLiteral("top") || position == QStringLiteral("bottom") ||
           position == QStringLiteral("left") || position == QStringLiteral("right") ||
           position == QStringLiteral("middle");
}

bool isValidIconSize(int iconSize)
{
    return iconSize == 0 || iconSize == 16 || iconSize == 24 || iconSize == 32 || iconSize == 48;
}

bool isValidButtonSize(int buttonSize)
{
    return buttonSize == 0 || (buttonSize >= 20 && buttonSize <= 80);
}

bool parseBoolAttribute(const QXmlStreamReader& reader, const char* name)
{
    const QString value = attribute(reader, name);
    return value == QStringLiteral("true") || value == QStringLiteral("1");
}

int parseSeparatorStyle(const QXmlStreamReader& reader)
{
    const QString style = attribute(reader, "style").toLower();
    if (style == QStringLiteral("space") || style == QStringLiteral("divider"))
    {
        return 1;
    }
    if (style == QStringLiteral("break") || style == QStringLiteral("linebreak"))
    {
        return 2;
    }
    return 0;
}

int parseIntAttribute(const QXmlStreamReader& reader, const char* name, int fallback)
{
    bool ok = false;
    const int value = attribute(reader, name).toInt(&ok);
    return ok ? value : fallback;
}

constexpr int kMaxButtonNestingDepth = 32;

// Parses one <button> element (recursively for submenus). The reader must be
// positioned on the <button> start element and is left after its end element.
std::optional<ToolbarButtonDef> parseButton(QXmlStreamReader& reader, int depth = 0)
{
    if (depth > kMaxButtonNestingDepth)
    {
        reader.skipCurrentElement();
        return std::nullopt;
    }
    const QString typeName = attribute(reader, "type").toLower();

    ToolbarButtonDef def;
    if (typeName == QStringLiteral("action")) {
        def.type = ToolbarButtonType::Action;
    } else if (typeName == QStringLiteral("program")) {
        def.type = ToolbarButtonType::Program;
    } else if (typeName == QStringLiteral("separator")) {
        def.type = ToolbarButtonType::Separator;
    } else if (typeName == QStringLiteral("submenu")) {
        def.type = ToolbarButtonType::Submenu;
    } else if (typeName == QStringLiteral("script")) {
        def.type = ToolbarButtonType::Script;
    } else {
        reader.skipCurrentElement();
        return std::nullopt;
    }

    def.label = attribute(reader, "label");
    def.iconPath = attribute(reader, "icon");
    def.iconIndex = parseIntAttribute(reader, "iconIndex", 0);
    def.tooltip = attribute(reader, "tooltip");
    def.separatorStyle = parseSeparatorStyle(reader);
    def.workingDirectory = attribute(reader, "workDir");
    def.shortcut = attribute(reader, "hotkey");
    def.runMode = qBound(0, parseIntAttribute(reader, "runMode", 0), 4);
    def.waitForExit = parseBoolAttribute(reader, "wait");
    def.throughShell = parseBoolAttribute(reader, "throughShell");
    def.closeShell = reader.attributes().hasAttribute(QStringLiteral("closeShell"))
                         ? parseBoolAttribute(reader, "closeShell")
                         : true;

    if (def.type == ToolbarButtonType::Action) {
        def.id = attribute(reader, "id");
        // Optional <params><param>..</param></params> for parameterized commands.
        while (reader.readNext() != QXmlStreamReader::EndDocument) {
            if (reader.isEndElement()) {
                break;
            }
            if (reader.isStartElement()
                && (reader.name() == QStringLiteral("params") || reader.name() == QStringLiteral("param"))) {
                const bool wrapper = reader.name() == QStringLiteral("params");
                if (wrapper) {
                    while (reader.readNext() != QXmlStreamReader::EndDocument) {
                        if (reader.isEndElement() && reader.name() == QStringLiteral("params")) {
                            break;
                        }
                        if (reader.isStartElement() && reader.name() == QStringLiteral("param")) {
                            def.parameters.append(reader.readElementText());
                        } else if (reader.isStartElement()) {
                            reader.skipCurrentElement();
                        }
                    }
                } else {
                    def.parameters.append(reader.readElementText());
                }
            } else if (reader.isStartElement()) {
                reader.skipCurrentElement();
            }
            if (reader.hasError()) {
                break;
            }
        }
        if (def.id.isEmpty()) {
            return std::nullopt;
        }
        return def;
    }

    if (def.type == ToolbarButtonType::Separator) {
        reader.skipCurrentElement();
        return def;
    }

    if (def.type == ToolbarButtonType::Program || def.type == ToolbarButtonType::Script) {
        def.command = attribute(reader, "command");
        while (reader.readNext() != QXmlStreamReader::EndDocument) {
            if (reader.isEndElement()) {
                break;
            }
            if (reader.isStartElement() && reader.name() == QStringLiteral("args")) {
                while (reader.readNext() != QXmlStreamReader::EndDocument) {
                    if (reader.isEndElement() && reader.name() == QStringLiteral("args")) {
                        break;
                    }
                    if (reader.isStartElement() && reader.name() == QStringLiteral("arg")) {
                        def.arguments.append(reader.readElementText());
                    } else if (reader.isStartElement()) {
                        reader.skipCurrentElement();
                    }
                }
            } else if (reader.isStartElement() && reader.name() == QStringLiteral("arg")) {
                def.arguments.append(reader.readElementText());
            } else if (reader.isStartElement()) {
                reader.skipCurrentElement();
            }
            if (reader.hasError()) {
                break;
            }
        }
        if (def.command.isEmpty()) {
            return std::nullopt;
        }
        return def;
    }

    // Submenu: nested <button> children until the matching end element.
    while (reader.readNext() != QXmlStreamReader::EndDocument) {
        if (reader.isEndElement()) {
            break;
        }
        if (reader.isStartElement() && reader.name() == QStringLiteral("button")) {
            if (const std::optional<ToolbarButtonDef> child = parseButton(reader, depth + 1)) {
                def.children.append(*child);
            }
        } else if (reader.isStartElement()) {
            reader.skipCurrentElement();
        }
        if (reader.hasError()) {
            break;
        }
    }
    return def;
}

// Parses one <toolbar> element; the reader must be on its start element.
std::optional<ToolbarDef> parseToolbar(QXmlStreamReader& reader)
{
    ToolbarDef def;
    def.name = attribute(reader, "name");
    if (def.name.isEmpty()) {
        reader.skipCurrentElement();
        return std::nullopt;
    }

    def.position = attribute(reader, "position");
    if (!isValidPosition(def.position)) {
        def.position = QStringLiteral("top");
    }
    const int iconSize = parseIntAttribute(reader, "iconSize", 0);
    def.iconSize = isValidIconSize(iconSize) ? iconSize : 0;
    const int buttonSize = parseIntAttribute(reader, "buttonSize", 0);
    def.buttonSize = isValidButtonSize(buttonSize) ? buttonSize : 0;
    const int textMode = parseIntAttribute(reader, "textMode", 0);
    def.textMode = textMode < 0 ? 0 : (textMode > 2 ? 2 : textMode);
    const QString visible = attribute(reader, "visible");
    def.visible = visible != QStringLiteral("false") && visible != QStringLiteral("0");
    def.breakBefore = parseBoolAttribute(reader, "breakBefore");
    def.dynamicDrives = parseBoolAttribute(reader, "dynamicDrives");
    def.flat = parseBoolAttribute(reader, "flat");
    def.reportErrors = parseBoolAttribute(reader, "reportErrors");
    def.movable = parseBoolAttribute(reader, "movable");
    def.floatable = parseBoolAttribute(reader, "floatable");

    while (reader.readNext() != QXmlStreamReader::EndDocument) {
        if (reader.isEndElement()) {
            break;
        }
        if (reader.isStartElement() && reader.name() == QStringLiteral("button")) {
            if (const std::optional<ToolbarButtonDef> button = parseButton(reader)) {
                def.buttons.append(*button);
            }
        } else if (reader.isStartElement()) {
            reader.skipCurrentElement();
        }
        if (reader.hasError()) {
            break;
        }
    }
    return def;
}

void writeButton(QXmlStreamWriter& writer, const ToolbarButtonDef& def)
{
    QString typeName;
    switch (def.type) {
    case ToolbarButtonType::Action:
        typeName = QStringLiteral("action");
        break;
    case ToolbarButtonType::Program:
        typeName = QStringLiteral("program");
        break;
    case ToolbarButtonType::Separator:
        typeName = QStringLiteral("separator");
        break;
    case ToolbarButtonType::Submenu:
        typeName = QStringLiteral("submenu");
        break;
    case ToolbarButtonType::Script:
        typeName = QStringLiteral("script");
        break;
    }

    writer.writeStartElement(QStringLiteral("button"));
    writer.writeAttribute(QStringLiteral("type"), typeName);
    if (def.type == ToolbarButtonType::Action && !def.id.isEmpty()) {
        writer.writeAttribute(QStringLiteral("id"), def.id);
    }
    if (def.type == ToolbarButtonType::Program && !def.command.isEmpty()) {
        writer.writeAttribute(QStringLiteral("command"), def.command);
    }
    if (!def.label.isEmpty()) {
        writer.writeAttribute(QStringLiteral("label"), def.label);
    }
    if (!def.iconPath.isEmpty()) {
        writer.writeAttribute(QStringLiteral("icon"), def.iconPath);
    }
    if (def.iconIndex != 0) {
        writer.writeAttribute(QStringLiteral("iconIndex"), QString::number(def.iconIndex));
    }
    if (!def.tooltip.isEmpty()) {
        writer.writeAttribute(QStringLiteral("tooltip"), def.tooltip);
    }
    if (def.type == ToolbarButtonType::Separator) {
        const QString styleName = def.separatorStyle == 1 ? QStringLiteral("space")
                                  : def.separatorStyle == 2 ? QStringLiteral("break")
                                                            : QStringLiteral("line");
        writer.writeAttribute(QStringLiteral("style"), styleName);
    }
    if (!def.shortcut.isEmpty()) {
        writer.writeAttribute(QStringLiteral("hotkey"), def.shortcut);
    }
    if (def.type == ToolbarButtonType::Program) {
        if (!def.workingDirectory.isEmpty()) {
            writer.writeAttribute(QStringLiteral("workDir"), def.workingDirectory);
        }
        if (def.runMode != 0) {
            writer.writeAttribute(QStringLiteral("runMode"), QString::number(qBound(0, def.runMode, 4)));
        }
        if (def.waitForExit) {
            writer.writeAttribute(QStringLiteral("wait"), QStringLiteral("true"));
        }
        if (def.throughShell) {
            writer.writeAttribute(QStringLiteral("throughShell"), QStringLiteral("true"));
            if (!def.closeShell) {
                writer.writeAttribute(QStringLiteral("closeShell"), QStringLiteral("false"));
            }
        }
    }

    if ((def.type == ToolbarButtonType::Program || def.type == ToolbarButtonType::Script)
        && !def.arguments.isEmpty()) {
        writer.writeStartElement(QStringLiteral("args"));
        for (const QString& argument : def.arguments) {
            writer.writeTextElement(QStringLiteral("arg"), argument);
        }
        writer.writeEndElement();
    }
    if (def.type == ToolbarButtonType::Action && !def.parameters.isEmpty()) {
        writer.writeStartElement(QStringLiteral("params"));
        for (const QString& parameter : def.parameters) {
            writer.writeTextElement(QStringLiteral("param"), parameter);
        }
        writer.writeEndElement();
    }
    if (def.type == ToolbarButtonType::Submenu) {
        for (const ToolbarButtonDef& child : def.children) {
            writeButton(writer, child);
        }
    }
    writer.writeEndElement();
}

ToolbarButtonDef makeActionButton(const char* id)
{
    ToolbarButtonDef def;
    def.type = ToolbarButtonType::Action;
    def.id = QString::fromLatin1(id);
    return def;
}

ToolbarButtonDef makeSeparatorButton()
{
    ToolbarButtonDef def;
    def.type = ToolbarButtonType::Separator;
    return def;
}

ToolbarButtonDef makeProgramButton(const char* command, const char* label)
{
    ToolbarButtonDef def;
    def.type = ToolbarButtonType::Program;
    def.command = QString::fromLatin1(command);
    def.label = QString::fromLatin1(label);
    def.tooltip = QString::fromLatin1(label);
    return def;
}

}  // namespace

QString ToolbarDefinitions::filePath()
{
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("toolbars.xml"));
}

QList<ToolbarDef> ToolbarDefinitions::load()
{
    const auto parseFile = [](const QString& path) -> std::optional<QList<ToolbarDef>> {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            return std::nullopt;
        }

        QXmlStreamReader reader(&file);
        QList<ToolbarDef> result;
        bool sawToolbars = false;
        while (reader.readNext() != QXmlStreamReader::EndDocument) {
            if (reader.isStartElement() && reader.name() == QStringLiteral("toolbars")) {
                sawToolbars = true;
            } else if (reader.isStartElement() && reader.name() == QStringLiteral("toolbar")) {
                if (const std::optional<ToolbarDef> toolbar = parseToolbar(reader)) {
                    result.append(*toolbar);
                }
            } else if (reader.isStartElement()) {
                reader.skipCurrentElement();
            }
            if (reader.hasError()) {
                break;
            }
        }

        if (reader.hasError() || !sawToolbars) {
            return std::nullopt;
        }
        return result;
    };

    if (const std::optional<QList<ToolbarDef>> parsed = parseFile(filePath()))
    {
        return *parsed;
    }
    // Fall back to the pre-save backup written by save().
    if (const std::optional<QList<ToolbarDef>> parsed = parseFile(filePath() + QStringLiteral(".bak")))
    {
        return *parsed;
    }
    return {};
}

bool ToolbarDefinitions::save(const QList<ToolbarDef>& defs)
{
    // Atomic replace via a temp file in the same directory; the previous
    // file is kept as toolbars.xml.bak.
    const QString targetPath = filePath();
    const QString tempPath = targetPath + QStringLiteral(".tmp");
    const QString backupPath = targetPath + QStringLiteral(".bak");
    QFile file(tempPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        return false;
    }

    QXmlStreamWriter writer(&file);
    writer.setAutoFormatting(true);
    writer.writeStartDocument();
    writer.writeStartElement(QStringLiteral("toolbars"));
    writer.writeAttribute(QStringLiteral("version"), QStringLiteral("2"));
    const auto boolText = [](bool value) { return value ? QStringLiteral("true") : QStringLiteral("false"); };
    for (const ToolbarDef& def : defs) {
        writer.writeStartElement(QStringLiteral("toolbar"));
        writer.writeAttribute(QStringLiteral("name"), def.name);
        writer.writeAttribute(QStringLiteral("position"),
                              isValidPosition(def.position) ? def.position : QStringLiteral("top"));
        writer.writeAttribute(QStringLiteral("iconSize"), QString::number(def.iconSize));
        writer.writeAttribute(QStringLiteral("buttonSize"),
                              QString::number(isValidButtonSize(def.buttonSize) ? def.buttonSize : 0));
        writer.writeAttribute(QStringLiteral("textMode"), QString::number(def.textMode));
        writer.writeAttribute(QStringLiteral("visible"), boolText(def.visible));
        writer.writeAttribute(QStringLiteral("breakBefore"), boolText(def.breakBefore));
        writer.writeAttribute(QStringLiteral("dynamicDrives"), boolText(def.dynamicDrives));
        writer.writeAttribute(QStringLiteral("flat"), boolText(def.flat));
        writer.writeAttribute(QStringLiteral("reportErrors"), boolText(def.reportErrors));
        writer.writeAttribute(QStringLiteral("movable"), boolText(def.movable));
        writer.writeAttribute(QStringLiteral("floatable"), boolText(def.floatable));
        for (const ToolbarButtonDef& button : def.buttons) {
            writeButton(writer, button);
        }
        writer.writeEndElement();
    }
    writer.writeEndElement();
    writer.writeEndDocument();

    const bool ok = !writer.hasError();
    file.close();
    if (!ok)
    {
        QFile::remove(tempPath);
        return false;
    }
    QFile::remove(backupPath);
    const bool hadTarget = QFileInfo::exists(targetPath);
    if (hadTarget)
    {
        QFile::rename(targetPath, backupPath);
    }
    if (!QFile::rename(tempPath, targetPath))
    {
        if (hadTarget)
        {
            QFile::rename(backupPath, targetPath);
        }
        return false;
    }
    return true;
}

QList<ToolbarDef> ToolbarDefinitions::defaultMainToolbar()
{
    ToolbarDef main;
    main.name = QStringLiteral("Main Toolbar");
    main.position = QStringLiteral("top");
    main.iconSize = 0;
    main.textMode = 0;
    main.visible = true;
    // Adapted from TCClone/data/default.bar (Total Commander's default
    // button bar): ids are MainWindow's registerToolbarAction() keys
    // (deliberately different from the hotkey ids goBack/goForward).
    // Existing toolbars.xml files are authoritative and unaffected;
    // this default only seeds fresh installs.
    main.buttons = {makeActionButton("refresh"),        makeSeparatorButton(),     makeActionButton("briefView"),
                    makeActionButton("detailsView"),    makeActionButton("thumbsView"),
                    makeActionButton("separateTree"),   makeSeparatorButton(),     makeActionButton("flatView"),
                    makeSeparatorButton(),              makeActionButton("invertSelection"),
                    makeSeparatorButton(),              makeActionButton("back"),
                    makeActionButton("forward"),        makeSeparatorButton(),     makeActionButton("createArchive"),
                    makeActionButton("unpackArchive"),  makeSeparatorButton(),     makeActionButton("networkConnect"),
                    makeActionButton("networkConnectNew"), makeSeparatorButton(),  makeActionButton("find"),
                    makeActionButton("multiRename"),    makeActionButton("sync"),
                    makeActionButton("copyFullNames"),  makeSeparatorButton(),     makeProgramButton("notepad.exe", "Notepad")};
    return {main};
}

}  // namespace fc
