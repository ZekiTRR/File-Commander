#include "fcui/ToolbarDcBar.h"

#include "fcui/ToolbarTcBar.h"

#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QUuid>
#include <QXmlStreamWriter>

#include <optional>
#include <utility>

namespace fc {
namespace {

constexpr int kMaxDepth = 10;
constexpr int kMaxButtons = 10000;

QString childText(const QDomElement& element, const QString& name)
{
    for (QDomNode child = element.firstChild(); !child.isNull(); child = child.nextSibling())
    {
        if (child.isElement() && child.toElement().tagName() == name)
        {
            return child.toElement().text().trimmed();
        }
    }
    for (QDomNode child = element.firstChild(); !child.isNull(); child = child.nextSibling())
    {
        if (child.isElement() && child.toElement().tagName().compare(name, Qt::CaseInsensitive) == 0)
        {
            return child.toElement().text().trimmed();
        }
    }
    return {};
}

QStringList childTexts(const QDomElement& element, const QString& name)
{
    QStringList result;
    for (QDomNode child = element.firstChild(); !child.isNull(); child = child.nextSibling())
    {
        if (child.isElement() && child.toElement().tagName() == name)
        {
            result.append(child.toElement().text().trimmed());
        }
    }
    return result;
}

std::optional<QDomElement> findChild(const QDomElement& element, const QString& name)
{
    for (QDomNode child = element.firstChild(); !child.isNull(); child = child.nextSibling())
    {
        if (child.isElement() && child.toElement().tagName() == name)
        {
            return child.toElement();
        }
    }
    return std::nullopt;
}

std::optional<QDomElement> findRow(const QDomElement& element, int depth = 0)
{
    if (!element.isNull() && element.tagName() == QStringLiteral("Row"))
    {
        return element;
    }
    if (depth > 6)
    {
        return std::nullopt;
    }
    for (QDomNode child = element.firstChild(); !child.isNull(); child = child.nextSibling())
    {
        if (!child.isElement())
        {
            continue;
        }
        if (const std::optional<QDomElement> nested = findChild(child.toElement(), QStringLiteral("Row")))
        {
            return nested;
        }
        if (const auto found = findRow(child.toElement(), depth + 1))
        {
            return found;
        }
    }
    return std::nullopt;
}

void applyIconText(const QString& iconText, ToolbarButtonDef& button)
{
    const qsizetype comma = iconText.lastIndexOf(u',');
    if (comma > 0)
    {
        bool ok = false;
        const int index = iconText.mid(comma + 1).toInt(&ok);
        if (ok)
        {
            button.iconPath = iconText.left(comma).trimmed();
            button.iconIndex = index;
            return;
        }
    }
    button.iconPath = iconText;
}

void applyCommonFields(const QDomElement& element, ToolbarButtonDef& button)
{
    button.label = childText(element, QStringLiteral("Text"));
    button.tooltip = childText(element, QStringLiteral("Hint"));
    applyIconText(childText(element, QStringLiteral("Icon")), button);
}

// Splits a DC/TC parameter string on whitespace, honoring double quotes
// (quotes removed). Backslash is an ordinary character on Windows.
QStringList splitParams(const QString& params)
{
    QStringList result;
    QString current;
    bool inQuotes = false;
    bool haveToken = false;
    for (const QChar ch : params)
    {
        if (ch == u'"')
        {
            inQuotes = !inQuotes;
            haveToken = true;
        }
        else if (!inQuotes && ch.isSpace())
        {
            if (haveToken)
            {
                result.append(current);
                current.clear();
                haveToken = false;
            }
        }
        else
        {
            current += ch;
            haveToken = true;
        }
    }
    if (haveToken)
    {
        result.append(current);
    }
    return result;
}

QString joinParams(const QStringList& params)
{
    QStringList quoted;
    quoted.reserve(params.size());
    for (const QString& param : params)
    {
        quoted.append(param.contains(u' ') || param.contains(u'"') ? u'"' + param + u'"' : param);
    }
    return quoted.join(u' ');
}

void importItems(const QDomElement& parent, QList<ToolbarButtonDef>& buttons, QStringList& warnings, int depth,
                 int& totalCount)
{
    for (QDomNode node = parent.firstChild(); !node.isNull() && totalCount < kMaxButtons; node = node.nextSibling())
    {
        if (!node.isElement())
        {
            continue;
        }
        const QDomElement element = node.toElement();
        const QString tag = element.tagName();
        ++totalCount;

        ToolbarButtonDef button;
        if (tag == QStringLiteral("Separator"))
        {
            button.type = ToolbarButtonType::Separator;
            const QString styleText = childText(element, QStringLiteral("Style"));
            bool ok = false;
            int style = styleText.toInt(&ok);
            if (!ok)
            {
                if (styleText.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0)
                {
                    style = 1;
                }
                else if (styleText.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0)
                {
                    style = 0;
                }
                else
                {
                    style = 0;
                }
            }
            button.separatorStyle = std::clamp(style, 0, 2);
        }
        else if (tag == QStringLiteral("Command"))
        {
            applyCommonFields(element, button);
            const QString command = childText(element, QStringLiteral("Command"));
            const QStringList params = childTexts(element, QStringLiteral("Param"));
            const QString fcId = fcActionIdForTcCommand(command);
            if (command.isEmpty())
            {
                warnings.append(QStringLiteral("Skipped a DC Command item without a command."));
                continue;
            }
            if (!fcId.isEmpty())
            {
                button.type = ToolbarButtonType::Action;
                button.id = fcId;
                button.parameters = params;
            }
            else
            {
                button.type = ToolbarButtonType::Program;
                button.command = QStringLiteral("???: ") + command;
                button.arguments = params;
                warnings.append(QStringLiteral("No FileCommander equivalent for DC command '%1'; kept as a placeholder.").arg(command));
            }
        }
        else if (tag == QStringLiteral("Program"))
        {
            applyCommonFields(element, button);
            const QString command = childText(element, QStringLiteral("Command"));
            if (command.isEmpty())
            {
                warnings.append(QStringLiteral("Skipped a DC Program item without a command."));
                continue;
            }
            button.type = ToolbarButtonType::Program;
            button.command = command;
            button.arguments = splitParams(childText(element, QStringLiteral("Params")));
            button.workingDirectory = childText(element, QStringLiteral("StartPath"));
        }
        else if (tag == QStringLiteral("Menu"))
        {
            applyCommonFields(element, button);
            button.type = ToolbarButtonType::Submenu;
            if (button.label.isEmpty())
            {
                button.label = button.tooltip;
                button.tooltip.clear();
            }
            if (depth < kMaxDepth)
            {
                if (const std::optional<QDomElement> menuItems = findChild(element, QStringLiteral("MenuItems")))
                {
                    importItems(*menuItems, button.children, warnings, depth + 1, totalCount);
                }
            }
            else
            {
                warnings.append(QStringLiteral("DC submenu nesting exceeds the depth limit; deeper items dropped."));
            }
        }
        else if (tag == QStringLiteral("Drive"))
        {
            applyCommonFields(element, button);
            button.type = ToolbarButtonType::Program;
            button.command = QStringLiteral("???: DC Drive item");
            warnings.append(QStringLiteral("DC Drive items have no FileCommander equivalent; kept as a placeholder."));
        }
        else if (tag == QStringLiteral("Normal"))
        {
            warnings.append(QStringLiteral("Skipped a DC Normal (icon-only) item; FileCommander has no equivalent button type."));
            continue;
        }
        else
        {
            warnings.append(QStringLiteral("Skipped unknown DC toolbar element '<%1>'.").arg(tag));
            continue;
        }
        buttons.append(std::move(button));
    }
}

// ---------------------------------------------------------------------------
// Export helpers
// ---------------------------------------------------------------------------

void writeCommonFields(QXmlStreamWriter& writer, const ToolbarButtonDef& button)
{
    writer.writeTextElement(QStringLiteral("ID"), QUuid::createUuid().toString(QUuid::WithBraces).toUpper());
    if (!button.label.isEmpty())
    {
        writer.writeTextElement(QStringLiteral("Text"), button.label);
    }
    if (!button.iconPath.isEmpty())
    {
        const QString icon = button.iconIndex != 0
                                 ? QStringLiteral("%1,%2").arg(button.iconPath).arg(button.iconIndex)
                                 : button.iconPath;
        writer.writeTextElement(QStringLiteral("Icon"), icon);
    }
    if (!button.tooltip.isEmpty())
    {
        writer.writeTextElement(QStringLiteral("Hint"), button.tooltip);
    }
}

void writeDcItem(QXmlStreamWriter& writer, const ToolbarButtonDef& button, int depth);

void writeDcItems(QXmlStreamWriter& writer, const QList<ToolbarButtonDef>& buttons, int depth)
{
    for (const ToolbarButtonDef& button : buttons)
    {
        writeDcItem(writer, button, depth);
    }
}

void writeDcItem(QXmlStreamWriter& writer, const ToolbarButtonDef& button, int depth)
{
    switch (button.type)
    {
    case ToolbarButtonType::Separator:
        writer.writeStartElement(QStringLiteral("Separator"));
        writer.writeTextElement(QStringLiteral("Style"), QString::number(std::clamp(button.separatorStyle, 0, 2)));
        writer.writeEndElement();
        return;
    case ToolbarButtonType::Action: {
        if (button.id.isEmpty())
        {
            return;
        }
        QString command = tcCommandForFcActionId(button.id);
        if (command.isEmpty())
        {
            command = button.id;
        }
        writer.writeStartElement(QStringLiteral("Command"));
        writeCommonFields(writer, button);
        writer.writeTextElement(QStringLiteral("Command"), command);
        for (const QString& param : button.parameters)
        {
            writer.writeTextElement(QStringLiteral("Param"), param);
        }
        writer.writeEndElement();
        return;
    }
    case ToolbarButtonType::Program: {
        if (button.command.isEmpty())
        {
            return;
        }
        if (button.command.startsWith(QStringLiteral("???: ")))
        {
            writer.writeStartElement(QStringLiteral("Command"));
            writeCommonFields(writer, button);
            writer.writeTextElement(QStringLiteral("Command"), button.command.mid(5));
            for (const QString& param : button.arguments)
            {
                writer.writeTextElement(QStringLiteral("Param"), param);
            }
            writer.writeEndElement();
            return;
        }
        writer.writeStartElement(QStringLiteral("Program"));
        writeCommonFields(writer, button);
        writer.writeTextElement(QStringLiteral("Command"), button.command);
        const QString params = joinParams(button.arguments);
        if (!params.isEmpty())
        {
            writer.writeTextElement(QStringLiteral("Params"), params);
        }
        if (!button.workingDirectory.isEmpty())
        {
            writer.writeTextElement(QStringLiteral("StartPath"), button.workingDirectory);
        }
        writer.writeEndElement();
        return;
    }
    case ToolbarButtonType::Submenu:
        writer.writeStartElement(QStringLiteral("Menu"));
        writeCommonFields(writer, button);
        if (!button.children.isEmpty() && depth < kMaxDepth)
        {
            writer.writeStartElement(QStringLiteral("MenuItems"));
            writeDcItems(writer, button.children, depth + 1);
            writer.writeEndElement();
        }
        writer.writeEndElement();
        return;
    case ToolbarButtonType::Script:
        return; // no DC equivalent
    }
}

} // namespace

DcBarImportResult importDcToolbarFile(const QString& path)
{
    DcBarImportResult result;
    if (path.trimmed().isEmpty())
    {
        result.warnings.append(QStringLiteral("Empty toolbar file path."));
        return result;
    }
    const QFileInfo info(path);
    if (!info.exists())
    {
        result.warnings.append(QStringLiteral("Toolbar file '%1' does not exist.").arg(path));
        return result;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        result.warnings.append(QStringLiteral("Cannot read toolbar file '%1'.").arg(path));
        return result;
    }
    QDomDocument document;
    QString errorMessage;
    if (!document.setContent(&file, &errorMessage))
    {
        result.warnings.append(QStringLiteral("'%1' is not a DC .toolbar XML file (%2).").arg(path, errorMessage));
        return result;
    }
    const std::optional<QDomElement> row = findRow(document.documentElement());
    if (!row)
    {
        result.warnings.append(QStringLiteral("'%1' contains no DC toolbar Row.").arg(path));
        return result;
    }

    ToolbarDef toolbar;
    toolbar.name = info.completeBaseName();
    int totalCount = 0;
    importItems(*row, toolbar.buttons, result.warnings, 0, totalCount);
    result.toolbars.append(std::move(toolbar));
    return result;
}

bool exportDcToolbarFile(const QList<ToolbarDef>& toolbars, const QString& path, QString* errorMessage)
{
    if (toolbars.isEmpty())
    {
        if (errorMessage != nullptr)
        {
            *errorMessage = QStringLiteral("There is no toolbar to export.");
        }
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
    {
        if (errorMessage != nullptr)
        {
            *errorMessage = QStringLiteral("Cannot write '%1': %2").arg(path, file.errorString());
        }
        return false;
    }
    QXmlStreamWriter writer(&file);
    writer.setAutoFormatting(true);
    writer.writeStartDocument();
    writer.writeStartElement(QStringLiteral("configuration"));
    writer.writeStartElement(QStringLiteral("Toolbars"));
    writer.writeStartElement(QStringLiteral("MainToolbar"));
    writer.writeStartElement(QStringLiteral("Row"));
    writeDcItems(writer, toolbars.constFirst().buttons, 0);
    writer.writeEndElement(); // Row
    writer.writeEndElement(); // MainToolbar
    writer.writeEndElement(); // Toolbars
    writer.writeEndElement(); // configuration
    writer.writeEndDocument();
    file.close();
    if (file.error() != QFileDevice::NoError)
    {
        if (errorMessage != nullptr)
        {
            *errorMessage = QStringLiteral("Cannot write '%1': %2").arg(path, file.errorString());
        }
        return false;
    }
    return true;
}

} // namespace fc
