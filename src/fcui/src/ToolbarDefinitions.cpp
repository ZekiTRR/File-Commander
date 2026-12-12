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
           position == QStringLiteral("left") || position == QStringLiteral("right");
}

bool isValidIconSize(int iconSize)
{
    return iconSize == 0 || iconSize == 16 || iconSize == 24 || iconSize == 32 || iconSize == 48;
}

int parseIntAttribute(const QXmlStreamReader& reader, const char* name, int fallback)
{
    bool ok = false;
    const int value = attribute(reader, name).toInt(&ok);
    return ok ? value : fallback;
}

// Parses one <button> element (recursively for submenus). The reader must be
// positioned on the <button> start element and is left after its end element.
std::optional<ToolbarButtonDef> parseButton(QXmlStreamReader& reader)
{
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
    } else {
        reader.skipCurrentElement();
        return std::nullopt;
    }

    def.label = attribute(reader, "label");
    def.iconPath = attribute(reader, "icon");
    def.iconIndex = parseIntAttribute(reader, "iconIndex", 0);
    def.tooltip = attribute(reader, "tooltip");

    if (def.type == ToolbarButtonType::Action) {
        def.id = attribute(reader, "id");
        reader.skipCurrentElement();
        if (def.id.isEmpty()) {
            return std::nullopt;
        }
        return def;
    }

    if (def.type == ToolbarButtonType::Separator) {
        reader.skipCurrentElement();
        return def;
    }

    if (def.type == ToolbarButtonType::Program) {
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
            if (const std::optional<ToolbarButtonDef> child = parseButton(reader)) {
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
    const int textMode = parseIntAttribute(reader, "textMode", 0);
    def.textMode = textMode < 0 ? 0 : (textMode > 2 ? 2 : textMode);
    const QString visible = attribute(reader, "visible");
    def.visible = visible != QStringLiteral("false") && visible != QStringLiteral("0");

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

    if (def.type == ToolbarButtonType::Program && !def.arguments.isEmpty()) {
        writer.writeStartElement(QStringLiteral("args"));
        for (const QString& argument : def.arguments) {
            writer.writeTextElement(QStringLiteral("arg"), argument);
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

}  // namespace

QString ToolbarDefinitions::filePath()
{
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("toolbars.xml"));
}

QList<ToolbarDef> ToolbarDefinitions::load()
{
    QFile file(filePath());
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return {};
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
        return {};
    }
    return result;
}

bool ToolbarDefinitions::save(const QList<ToolbarDef>& defs)
{
    QFile file(filePath());
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        return false;
    }

    QXmlStreamWriter writer(&file);
    writer.setAutoFormatting(true);
    writer.writeStartDocument();
    writer.writeStartElement(QStringLiteral("toolbars"));
    for (const ToolbarDef& def : defs) {
        writer.writeStartElement(QStringLiteral("toolbar"));
        writer.writeAttribute(QStringLiteral("name"), def.name);
        writer.writeAttribute(QStringLiteral("position"),
                              isValidPosition(def.position) ? def.position : QStringLiteral("top"));
        writer.writeAttribute(QStringLiteral("iconSize"), QString::number(def.iconSize));
        writer.writeAttribute(QStringLiteral("textMode"), QString::number(def.textMode));
        writer.writeAttribute(QStringLiteral("visible"),
                              def.visible ? QStringLiteral("true") : QStringLiteral("false"));
        for (const ToolbarButtonDef& button : def.buttons) {
            writeButton(writer, button);
        }
        writer.writeEndElement();
    }
    writer.writeEndElement();
    writer.writeEndDocument();

    const bool ok = !writer.hasError();
    file.close();
    return ok;
}

QList<ToolbarDef> ToolbarDefinitions::defaultMainToolbar()
{
    ToolbarDef main;
    main.name = QStringLiteral("Main Toolbar");
    main.position = QStringLiteral("top");
    main.iconSize = 0;
    main.textMode = 0;
    main.visible = true;
    // Ids are MainWindow's registerToolbarAction() keys, in registration
    // order (deliberately different from the hotkey ids goBack/goForward).
    main.buttons = {makeActionButton("back"),       makeActionButton("forward"),   makeActionButton("up"),
                    makeActionButton("refresh"),    makeSeparatorButton(),         makeActionButton("copy"),
                    makeActionButton("move"),       makeActionButton("delete"),    makeActionButton("view"),
                    makeSeparatorButton(),          makeActionButton("settings"),  makeActionButton("duplicate"),
                    makeSeparatorButton(),          makeActionButton("copyfiles"), makeActionButton("cutfiles"),
                    makeActionButton("pastefiles"), makeSeparatorButton(),         makeActionButton("attributes"),
                    makeActionButton("runas"),      makeActionButton("shortcut")};
    return {main};
}

}  // namespace fc
