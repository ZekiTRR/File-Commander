#include "fcui/ToolbarDefinitions.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QSaveFile>
#include <QUuid>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <cmath>
#include <limits>
#include <optional>

namespace fc {
namespace {

constexpr int kMaxButtonNestingDepth = 32;
constexpr int kMaxButtonsPerContainer = 4096;
constexpr int kMaxToolbars = 256;
constexpr qint64 kMaxClipboardBytes = 1024 * 1024;
constexpr qint64 kMaxConfigurationBytes = 16 * 1024 * 1024;

void setError(QString* error, const QString& message)
{
    if (error != nullptr) {
        *error = message;
    }
}

bool buttonContainerWithinLimits(qsizetype size, QString* error)
{
    if (size > kMaxButtonsPerContainer) {
        setError(error, QStringLiteral("button container has too many entries"));
        return false;
    }
    return true;
}

struct ButtonTreeLimits {
    // Configuration limits apply to each toolbar/children container separately.
    // Clipboard limits additionally count the whole tree, including submenu
    // nodes and the root. In both cases the root has depth zero (max depth 32).
    bool limitTotal = false;
    int count = 0;

    bool visit(int depth, QString* error)
    {
        if (depth > kMaxButtonNestingDepth) {
            setError(error, QStringLiteral("button nesting is too deep"));
            return false;
        }
        if (limitTotal && count >= kMaxButtonsPerContainer) {
            setError(error, QStringLiteral("button tree has too many entries"));
            return false;
        }
        ++count;
        return true;
    }
};

bool buttonTreeWithinLimits(const ToolbarButtonDef& button, int depth,
                            ButtonTreeLimits* limits, QString* error)
{
    if (!limits->visit(depth, error) ||
        !buttonContainerWithinLimits(button.children.size(), error)) {
        return false;
    }
    for (const ToolbarButtonDef& child : button.children) {
        if (!buttonTreeWithinLimits(child, depth + 1, limits, error)) {
            return false;
        }
    }
    return true;
}

bool toolbarTreesWithinLimits(const QList<ToolbarDef>& defs, QString* error)
{
    if (defs.size() > kMaxToolbars) {
        setError(error, QStringLiteral("too many toolbars"));
        return false;
    }
    for (const ToolbarDef& def : defs) {
        if (!buttonContainerWithinLimits(def.buttons.size(), error)) {
            return false;
        }
        ButtonTreeLimits limits;
        for (const ToolbarButtonDef& button : def.buttons) {
            if (!buttonTreeWithinLimits(button, 0, &limits, error)) {
                return false;
            }
        }
    }
    return true;
}

QString newUid()
{
    return QStringLiteral("btn_") + QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QString stableUid(const QString& seed)
{
    const QByteArray digest = QCryptographicHash::hash(seed.toUtf8(), QCryptographicHash::Sha1).toHex();
    return QStringLiteral("btn_") + QString::fromLatin1(digest.left(20));
}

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

int parseIntAttribute(const QXmlStreamReader& reader, const char* name, int fallback)
{
    bool ok = false;
    const int value = attribute(reader, name).toInt(&ok);
    return ok ? value : fallback;
}

int parseSeparatorStyle(const QXmlStreamReader& reader)
{
    const QString style = attribute(reader, "style").toLower();
    if (style == QStringLiteral("space") || style == QStringLiteral("divider")) {
        return 1;
    }
    if (style == QStringLiteral("break") || style == QStringLiteral("linebreak")) {
        return 2;
    }
    return 0;
}

QString typeName(ToolbarButtonType type)
{
    switch (type) {
    case ToolbarButtonType::Action:
        return QStringLiteral("action");
    case ToolbarButtonType::Program:
        return QStringLiteral("program");
    case ToolbarButtonType::Separator:
        return QStringLiteral("separator");
    case ToolbarButtonType::Submenu:
        return QStringLiteral("submenu");
    case ToolbarButtonType::Script:
        return QStringLiteral("script");
    }
    return {};
}

bool parseType(const QString& value, ToolbarButtonType* type)
{
    if (value == QStringLiteral("action")) {
        *type = ToolbarButtonType::Action;
    } else if (value == QStringLiteral("program")) {
        *type = ToolbarButtonType::Program;
    } else if (value == QStringLiteral("separator")) {
        *type = ToolbarButtonType::Separator;
    } else if (value == QStringLiteral("submenu")) {
        *type = ToolbarButtonType::Submenu;
    } else if (value == QStringLiteral("script")) {
        *type = ToolbarButtonType::Script;
    } else {
        return false;
    }
    return true;
}

QString scriptModeName(ToolbarScriptMode mode)
{
    return mode == ToolbarScriptMode::Inline ? QStringLiteral("inline") : QStringLiteral("file");
}

bool parseScriptMode(const QString& value, ToolbarScriptMode* mode)
{
    if (value == QStringLiteral("file")) {
        *mode = ToolbarScriptMode::File;
    } else if (value == QStringLiteral("inline")) {
        *mode = ToolbarScriptMode::Inline;
    } else {
        return false;
    }
    return true;
}

QString loopModeName(ToolbarLoopMode mode)
{
    switch (mode) {
    case ToolbarLoopMode::Auto:
        return QStringLiteral("auto");
    case ToolbarLoopMode::PerFile:
        return QStringLiteral("perfile");
    case ToolbarLoopMode::Once:
        return QStringLiteral("once");
    }
    return {};
}

bool parseLoopMode(const QString& value, ToolbarLoopMode* mode)
{
    if (value == QStringLiteral("auto")) {
        *mode = ToolbarLoopMode::Auto;
    } else if (value == QStringLiteral("perfile")) {
        *mode = ToolbarLoopMode::PerFile;
    } else if (value == QStringLiteral("once")) {
        *mode = ToolbarLoopMode::Once;
    } else {
        return false;
    }
    return true;
}

QString submenuModeName(ToolbarSubmenuMode mode)
{
    return mode == ToolbarSubmenuMode::Subbar ? QStringLiteral("subbar") : QStringLiteral("flyout");
}

bool parseSubmenuMode(const QString& value, ToolbarSubmenuMode* mode)
{
    if (value == QStringLiteral("flyout")) {
        *mode = ToolbarSubmenuMode::Flyout;
    } else if (value == QStringLiteral("subbar")) {
        *mode = ToolbarSubmenuMode::Subbar;
    } else {
        return false;
    }
    return true;
}

QString buttonSeed(const ToolbarButtonDef& button)
{
    QString seed = typeName(button.type) + QLatin1Char('|') + button.id + QLatin1Char('|') +
                   button.command + QLatin1Char('|') + button.label + QLatin1Char('|') +
                   button.iconPath + QLatin1Char('|') + button.scriptPath + QLatin1Char('|') +
                   button.inlineCode + QLatin1Char('|') + button.shortcut;
    for (const QString& argument : button.arguments) {
        seed += QLatin1Char('|') + argument;
    }
    for (const ToolbarButtonDef& child : button.children) {
        seed += QLatin1Char('|') + buttonSeed(child);
    }
    return seed;
}

void assignMissingUids(ToolbarButtonDef& button, const QString& seed)
{
    if (button.uid.isEmpty()) {
        button.uid = stableUid(seed + QLatin1Char('|') + buttonSeed(button));
    }
    for (int index = 0; index < button.children.size(); ++index) {
        assignMissingUids(button.children[index],
                          seed + QStringLiteral("/child/") + QString::number(index));
    }
}

void assignMissingUids(QList<ToolbarDef>& defs, const QString& seed)
{
    for (int toolbarIndex = 0; toolbarIndex < defs.size(); ++toolbarIndex) {
        for (int buttonIndex = 0; buttonIndex < defs[toolbarIndex].buttons.size(); ++buttonIndex) {
            assignMissingUids(defs[toolbarIndex].buttons[buttonIndex],
                              seed + QStringLiteral("/toolbar/") + QString::number(toolbarIndex) +
                                  QStringLiteral("/button/") + QString::number(buttonIndex));
        }
    }
}

bool parseStringArray(const QJsonValue& value, QStringList* result, QString* error,
                      const QString& field, bool splitString)
{
    result->clear();
    if (value.isArray()) {
        const QJsonArray array = value.toArray();
        if (array.size() > kMaxButtonsPerContainer) {
            setError(error, field + QStringLiteral(" has too many entries"));
            return false;
        }
        for (const QJsonValue& item : array) {
            if (!item.isString()) {
                setError(error, field + QStringLiteral(" must contain strings"));
                return false;
            }
            result->append(item.toString());
        }
        return true;
    }
    if (splitString && value.isString()) {
        const QString text = value.toString();
        if (!text.isEmpty()) {
            for (const QString& line : text.split(QChar::LineFeed, Qt::SkipEmptyParts)) {
                const QString argument = line.trimmed();
                if (!argument.isEmpty()) {
                    result->append(argument);
                }
            }
        }
        return true;
    }
    setError(error, field + QStringLiteral(" must be an array of strings"));
    return false;
}

bool hasOnlyKeys(const QJsonObject& object, const QStringList& allowed, QString* error,
                const QString& context)
{
    for (const QString& key : object.keys()) {
        if (!allowed.contains(key)) {
            setError(error, context + QStringLiteral(" contains unsupported field: ") + key);
            return false;
        }
    }
    return true;
}

bool readOptionalString(const QJsonObject& object, const QString& key, QString* result,
                        QString* error)
{
    if (!object.contains(key)) {
        return true;
    }
    if (!object.value(key).isString()) {
        setError(error, key + QStringLiteral(" must be a string"));
        return false;
    }
    *result = object.value(key).toString();
    return true;
}

bool readOptionalBool(const QJsonObject& object, const QString& key, bool* result, QString* error)
{
    if (!object.contains(key)) {
        return true;
    }
    if (!object.value(key).isBool()) {
        setError(error, key + QStringLiteral(" must be a boolean"));
        return false;
    }
    *result = object.value(key).toBool();
    return true;
}

bool jsonInt(const QJsonValue& value, int* result)
{
    if (!value.isDouble()) {
        return false;
    }
    const double number = value.toDouble();
    if (!std::isfinite(number) || std::floor(number) != number ||
        number < static_cast<double>(std::numeric_limits<int>::min()) ||
        number > static_cast<double>(std::numeric_limits<int>::max())) {
        return false;
    }
    *result = static_cast<int>(number);
    return true;
}

bool readOptionalInt(const QJsonObject& object, const QString& key, int* result, QString* error)
{
    if (!object.contains(key)) {
        return true;
    }
    if (!jsonInt(object.value(key), result)) {
        setError(error, key + QStringLiteral(" must be an integer"));
        return false;
    }
    return true;
}

bool parseButtonJson(const QJsonObject& object, ToolbarButtonDef* result, QString* error,
                     int depth, bool generateUid, ButtonTreeLimits* limits)
{
    if (!limits->visit(depth, error)) {
        return false;
    }
    if (!hasOnlyKeys(object,
                     {QStringLiteral("id"), QStringLiteral("type"), QStringLiteral("actionId"),
                      QStringLiteral("label"), QStringLiteral("tooltip"), QStringLiteral("shortcut"),
                      QStringLiteral("icon"), QStringLiteral("execution"), QStringLiteral("parameters"),
                      QStringLiteral("separatorStyle"), QStringLiteral("submenuMode"),
                      QStringLiteral("children")},
                     error, QStringLiteral("button"))) {
        return false;
    }
    if (!object.contains(QStringLiteral("type")) ||
        !object.value(QStringLiteral("type")).isString()) {
        setError(error, QStringLiteral("button.type must be a string"));
        return false;
    }

    ToolbarButtonDef parsed;
    parsed.uid.clear();
    if (!parseType(object.value(QStringLiteral("type")).toString(), &parsed.type)) {
        setError(error, QStringLiteral("unknown button type"));
        return false;
    }

    if (object.contains(QStringLiteral("id"))) {
        if (!object.value(QStringLiteral("id")).isString()) {
            setError(error, QStringLiteral("button.id must be a string"));
            return false;
        }
        parsed.uid = object.value(QStringLiteral("id")).toString();
    }
    if (parsed.uid.isEmpty() && generateUid) {
        parsed.uid = stableUid(QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    }

    const QStringList topLevelStrings = {QStringLiteral("label"), QStringLiteral("tooltip"),
                                         QStringLiteral("shortcut")};
    for (const QString& key : topLevelStrings) {
        QString* destination = key == QStringLiteral("label") ? &parsed.label
                            : key == QStringLiteral("tooltip") ? &parsed.tooltip
                                                                  : &parsed.shortcut;
        if (!readOptionalString(object, key, destination, error)) {
            return false;
        }
    }

    if (object.contains(QStringLiteral("actionId"))) {
        if (!object.value(QStringLiteral("actionId")).isString()) {
            setError(error, QStringLiteral("actionId must be a string"));
            return false;
        }
        parsed.id = object.value(QStringLiteral("actionId")).toString();
    }
    if (object.contains(QStringLiteral("separatorStyle")) &&
        !readOptionalInt(object, QStringLiteral("separatorStyle"), &parsed.separatorStyle, error)) {
        return false;
    }
    if (parsed.separatorStyle < 0 || parsed.separatorStyle > 2) {
        setError(error, QStringLiteral("separatorStyle is out of range"));
        return false;
    }

    if (object.contains(QStringLiteral("parameters")) &&
        !parseStringArray(object.value(QStringLiteral("parameters")), &parsed.parameters, error,
                          QStringLiteral("parameters"), true)) {
        return false;
    }

    if (object.contains(QStringLiteral("icon"))) {
        if (!object.value(QStringLiteral("icon")).isObject()) {
            setError(error, QStringLiteral("icon must be an object"));
            return false;
        }
        const QJsonObject icon = object.value(QStringLiteral("icon")).toObject();
        if (!hasOnlyKeys(icon, {QStringLiteral("source"), QStringLiteral("index")}, error,
                         QStringLiteral("icon"))) {
            return false;
        }
        if (!readOptionalString(icon, QStringLiteral("source"), &parsed.iconPath, error) ||
            !readOptionalInt(icon, QStringLiteral("index"), &parsed.iconIndex, error)) {
            return false;
        }
        if (parsed.iconIndex < 0) {
            setError(error, QStringLiteral("icon.index is out of range"));
            return false;
        }
    }

    if (object.contains(QStringLiteral("execution"))) {
        if (!object.value(QStringLiteral("execution")).isObject()) {
            setError(error, QStringLiteral("execution must be an object"));
            return false;
        }
        const QJsonObject execution = object.value(QStringLiteral("execution")).toObject();
        if (!hasOnlyKeys(execution,
                         {QStringLiteral("command"), QStringLiteral("scriptMode"),
                          QStringLiteral("scriptPath"), QStringLiteral("inlineCode"),
                          QStringLiteral("arguments"), QStringLiteral("workingDir"),
                          QStringLiteral("loopMode"), QStringLiteral("directives"),
                          QStringLiteral("runMode"), QStringLiteral("wait"),
                          QStringLiteral("throughShell"), QStringLiteral("closeShell")},
                         error, QStringLiteral("execution"))) {
            return false;
        }
        if (!readOptionalString(execution, QStringLiteral("command"), &parsed.command, error) ||
            !readOptionalString(execution, QStringLiteral("scriptPath"), &parsed.scriptPath, error) ||
            !readOptionalString(execution, QStringLiteral("inlineCode"), &parsed.inlineCode, error) ||
            !readOptionalString(execution, QStringLiteral("workingDir"), &parsed.workingDirectory, error) ||
            !readOptionalInt(execution, QStringLiteral("runMode"), &parsed.runMode, error) ||
            !readOptionalBool(execution, QStringLiteral("wait"), &parsed.waitForExit, error) ||
            !readOptionalBool(execution, QStringLiteral("throughShell"), &parsed.throughShell, error) ||
            !readOptionalBool(execution, QStringLiteral("closeShell"), &parsed.closeShell, error)) {
            return false;
        }
        if (execution.contains(QStringLiteral("arguments")) &&
            !parseStringArray(execution.value(QStringLiteral("arguments")), &parsed.arguments, error,
                              QStringLiteral("execution.arguments"), true)) {
            return false;
        }
        if (execution.contains(QStringLiteral("directives")) &&
            !parseStringArray(execution.value(QStringLiteral("directives")), &parsed.directives, error,
                              QStringLiteral("execution.directives"), false)) {
            return false;
        }
        if (execution.contains(QStringLiteral("scriptMode"))) {
            if (!execution.value(QStringLiteral("scriptMode")).isString() ||
                !parseScriptMode(execution.value(QStringLiteral("scriptMode")).toString(),
                                 &parsed.scriptMode)) {
                setError(error, QStringLiteral("execution.scriptMode is invalid"));
                return false;
            }
        }
        if (execution.contains(QStringLiteral("loopMode"))) {
            if (!execution.value(QStringLiteral("loopMode")).isString() ||
                !parseLoopMode(execution.value(QStringLiteral("loopMode")).toString(),
                               &parsed.loopMode)) {
                setError(error, QStringLiteral("execution.loopMode is invalid"));
                return false;
            }
        }
        if (parsed.runMode < 0 || parsed.runMode > 4) {
            setError(error, QStringLiteral("execution.runMode is out of range"));
            return false;
        }
    }

    if (object.contains(QStringLiteral("submenuMode"))) {
        if (!object.value(QStringLiteral("submenuMode")).isString() ||
            !parseSubmenuMode(object.value(QStringLiteral("submenuMode")).toString(),
                               &parsed.submenuMode)) {
            setError(error, QStringLiteral("submenuMode is invalid"));
            return false;
        }
    }

    if (object.contains(QStringLiteral("children"))) {
        if (!object.value(QStringLiteral("children")).isArray()) {
            setError(error, QStringLiteral("children must be an array"));
            return false;
        }
        const QJsonArray children = object.value(QStringLiteral("children")).toArray();
        if (!buttonContainerWithinLimits(children.size(), error)) {
            return false;
        }
        for (const QJsonValue& childValue : children) {
            if (!childValue.isObject()) {
                setError(error, QStringLiteral("children must contain objects"));
                return false;
            }
            ToolbarButtonDef child;
            if (!parseButtonJson(childValue.toObject(), &child, error, depth + 1, generateUid,
                                 limits)) {
                return false;
            }
            parsed.children.append(child);
        }
    }

    if (parsed.type == ToolbarButtonType::Action && parsed.id.isEmpty()) {
        setError(error, QStringLiteral("action button requires actionId"));
        return false;
    }
    if (parsed.type == ToolbarButtonType::Script) {
        if (parsed.scriptPath.isEmpty() && !parsed.command.isEmpty()) {
            parsed.scriptPath = parsed.command;
        } else if (parsed.command.isEmpty() && !parsed.scriptPath.isEmpty()) {
            parsed.command = parsed.scriptPath;
        }
    }
    *result = parsed;
    return true;
}

QJsonObject buttonToJson(const ToolbarButtonDef& button)
{
    QJsonObject result;
    result.insert(QStringLiteral("id"), button.uid.isEmpty() ? stableUid(buttonSeed(button)) : button.uid);
    result.insert(QStringLiteral("type"), typeName(button.type));
    result.insert(QStringLiteral("actionId"), button.id);
    result.insert(QStringLiteral("label"), button.label);
    result.insert(QStringLiteral("tooltip"), button.tooltip);
    result.insert(QStringLiteral("shortcut"), button.shortcut);

    QJsonObject icon;
    icon.insert(QStringLiteral("source"), button.iconPath);
    icon.insert(QStringLiteral("index"), button.iconIndex);
    result.insert(QStringLiteral("icon"), icon);

    QJsonObject execution;
    execution.insert(QStringLiteral("command"), button.command);
    execution.insert(QStringLiteral("scriptMode"), scriptModeName(button.scriptMode));
    execution.insert(QStringLiteral("scriptPath"), button.scriptPath);
    execution.insert(QStringLiteral("inlineCode"), button.inlineCode);
    QJsonArray arguments;
    for (const QString& argument : button.arguments) {
        arguments.append(argument);
    }
    execution.insert(QStringLiteral("arguments"), arguments);
    execution.insert(QStringLiteral("workingDir"), button.workingDirectory);
    execution.insert(QStringLiteral("loopMode"), loopModeName(button.loopMode));
    QJsonArray directives;
    for (const QString& directive : button.directives) {
        directives.append(directive);
    }
    execution.insert(QStringLiteral("directives"), directives);
    execution.insert(QStringLiteral("runMode"), button.runMode);
    execution.insert(QStringLiteral("wait"), button.waitForExit);
    execution.insert(QStringLiteral("throughShell"), button.throughShell);
    execution.insert(QStringLiteral("closeShell"), button.closeShell);
    result.insert(QStringLiteral("execution"), execution);

    QJsonArray parameters;
    for (const QString& parameter : button.parameters) {
        parameters.append(parameter);
    }
    result.insert(QStringLiteral("parameters"), parameters);
    result.insert(QStringLiteral("separatorStyle"), button.separatorStyle);
    result.insert(QStringLiteral("submenuMode"), submenuModeName(button.submenuMode));

    QJsonArray children;
    for (const ToolbarButtonDef& child : button.children) {
        children.append(buttonToJson(child));
    }
    result.insert(QStringLiteral("children"), children);
    return result;
}

bool parseToolbarJson(const QJsonObject& object, ToolbarDef* result, QString* error, int index)
{
    if (!hasOnlyKeys(object,
                     {QStringLiteral("name"), QStringLiteral("position"), QStringLiteral("iconSize"),
                      QStringLiteral("buttonSize"), QStringLiteral("textMode"),
                      QStringLiteral("visible"), QStringLiteral("breakBefore"),
                      QStringLiteral("flat"), QStringLiteral("reportErrors"),
                      QStringLiteral("movable"), QStringLiteral("floatable"),
                      QStringLiteral("dynamicDrives"), QStringLiteral("buttons")},
                     error, QStringLiteral("toolbar[%1]").arg(index))) {
        return false;
    }
    if (!object.contains(QStringLiteral("name")) ||
        !object.value(QStringLiteral("name")).isString() ||
        object.value(QStringLiteral("name")).toString().isEmpty()) {
        setError(error, QStringLiteral("toolbar[%1].name is required").arg(index));
        return false;
    }
    ToolbarDef parsed;
    parsed.name = object.value(QStringLiteral("name")).toString();
    if (!readOptionalString(object, QStringLiteral("position"), &parsed.position, error) ||
        !readOptionalInt(object, QStringLiteral("iconSize"), &parsed.iconSize, error) ||
        !readOptionalInt(object, QStringLiteral("buttonSize"), &parsed.buttonSize, error) ||
        !readOptionalInt(object, QStringLiteral("textMode"), &parsed.textMode, error) ||
        !readOptionalBool(object, QStringLiteral("visible"), &parsed.visible, error) ||
        !readOptionalBool(object, QStringLiteral("breakBefore"), &parsed.breakBefore, error) ||
        !readOptionalBool(object, QStringLiteral("flat"), &parsed.flat, error) ||
        !readOptionalBool(object, QStringLiteral("reportErrors"), &parsed.reportErrors, error) ||
        !readOptionalBool(object, QStringLiteral("movable"), &parsed.movable, error) ||
        !readOptionalBool(object, QStringLiteral("floatable"), &parsed.floatable, error) ||
        !readOptionalBool(object, QStringLiteral("dynamicDrives"), &parsed.dynamicDrives, error)) {
        return false;
    }
    if (!isValidPosition(parsed.position) || !isValidIconSize(parsed.iconSize) ||
        !isValidButtonSize(parsed.buttonSize) || parsed.textMode < 0 || parsed.textMode > 2) {
        setError(error, QStringLiteral("toolbar[%1] has an invalid display setting").arg(index));
        return false;
    }
    if (object.contains(QStringLiteral("buttons"))) {
        if (!object.value(QStringLiteral("buttons")).isArray()) {
            setError(error, QStringLiteral("toolbar[%1].buttons must be an array").arg(index));
            return false;
        }
        const QJsonArray buttons = object.value(QStringLiteral("buttons")).toArray();
        if (!buttonContainerWithinLimits(buttons.size(), error)) {
            return false;
        }
        ButtonTreeLimits limits;
        for (const QJsonValue& buttonValue : buttons) {
            if (!buttonValue.isObject()) {
                setError(error, QStringLiteral("toolbar[%1].buttons must contain objects").arg(index));
                return false;
            }
            ToolbarButtonDef button;
            if (!parseButtonJson(buttonValue.toObject(), &button, error, 0, false, &limits)) {
                return false;
            }
            parsed.buttons.append(button);
        }
    }
    *result = parsed;
    return true;
}

bool parseJsonBytes(const QByteArray& data, QList<ToolbarDef>* result, QString* error)
{
    if (data.size() > kMaxConfigurationBytes) {
        setError(error, QStringLiteral("Toolbar JSON is %1 bytes; the configuration limit is %2 bytes")
                            .arg(data.size()).arg(kMaxConfigurationBytes));
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(data, &parseError);
    if (document.isNull() || !document.isObject()) {
        setError(error, QStringLiteral("invalid JSON: %1").arg(parseError.errorString()));
        return false;
    }
    const QJsonObject root = document.object();
    if (!hasOnlyKeys(root, {QStringLiteral("version"), QStringLiteral("toolbars")}, error,
                     QStringLiteral("JSON root"))) {
        return false;
    }
    int version = 0;
    if (!root.contains(QStringLiteral("version")) ||
        !jsonInt(root.value(QStringLiteral("version")), &version) || version != 1) {
        setError(error, QStringLiteral("unsupported JSON toolbar version"));
        return false;
    }
    if (!root.contains(QStringLiteral("toolbars")) ||
        !root.value(QStringLiteral("toolbars")).isArray()) {
        setError(error, QStringLiteral("toolbars must be an array"));
        return false;
    }
    const QJsonArray toolbars = root.value(QStringLiteral("toolbars")).toArray();
    if (toolbars.size() > kMaxToolbars) {
        setError(error, QStringLiteral("too many toolbars"));
        return false;
    }
    QList<ToolbarDef> parsed;
    for (int index = 0; index < toolbars.size(); ++index) {
        if (!toolbars.at(index).isObject()) {
            setError(error, QStringLiteral("toolbar[%1] must be an object").arg(index));
            return false;
        }
        ToolbarDef toolbar;
        if (!parseToolbarJson(toolbars.at(index).toObject(), &toolbar, error, index)) {
            return false;
        }
        parsed.append(toolbar);
    }
    assignMissingUids(parsed, QStringLiteral("json"));
    *result = parsed;
    return true;
}

bool xmlButtonTreeIsRepresentable(const ToolbarButtonDef& button, QString* error)
{
    if (!button.children.isEmpty() && button.type != ToolbarButtonType::Submenu) {
        setError(error, QStringLiteral("only submenu buttons may contain children in XML"));
        return false;
    }
    for (const ToolbarButtonDef& child : button.children) {
        if (!xmlButtonTreeIsRepresentable(child, error)) {
            return false;
        }
    }
    return true;
}

std::optional<ToolbarButtonDef> parseButtonXml(QXmlStreamReader& reader, int depth,
                                              ButtonTreeLimits* limits)
{
    QString limitError;
    if (!limits->visit(depth, &limitError)) {
        reader.raiseError(limitError);
        return std::nullopt;
    }

    ToolbarButtonDef def;
    def.uid.clear();
    if (!parseType(attribute(reader, "type"), &def.type)) {
        reader.skipCurrentElement();
        return std::nullopt;
    }
    def.uid = attribute(reader, "uid");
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
    }
    if (def.type == ToolbarButtonType::Program || def.type == ToolbarButtonType::Script) {
        def.command = attribute(reader, "command");
    }
    if (def.type == ToolbarButtonType::Script) {
        def.scriptPath = attribute(reader, "scriptPath");
        if (reader.attributes().hasAttribute(QStringLiteral("scriptMode")) &&
            !parseScriptMode(attribute(reader, "scriptMode"), &def.scriptMode)) {
            reader.skipCurrentElement();
            return std::nullopt;
        }
    }
    if (reader.attributes().hasAttribute(QStringLiteral("loopMode")) &&
        !parseLoopMode(attribute(reader, "loopMode"), &def.loopMode)) {
        reader.skipCurrentElement();
        return std::nullopt;
    }
    if (reader.attributes().hasAttribute(QStringLiteral("submenuMode")) &&
        !parseSubmenuMode(attribute(reader, "submenuMode"), &def.submenuMode)) {
        reader.skipCurrentElement();
        return std::nullopt;
    }

    int childCount = 0;
    while (!reader.hasError() && reader.readNext() != QXmlStreamReader::EndDocument) {
        if (reader.isEndElement() && reader.name() == QStringLiteral("button")) {
            break;
        }
        if (!reader.isStartElement()) {
            continue;
        }
        const QString name = reader.name().toString();
        if (name == QStringLiteral("args") || name == QStringLiteral("params")) {
            const bool isArguments = name == QStringLiteral("args");
            while (!reader.hasError() && reader.readNext() != QXmlStreamReader::EndDocument) {
                if (reader.isEndElement() && reader.name() == name) {
                    break;
                }
                if (reader.isStartElement() &&
                    ((isArguments && reader.name() == QStringLiteral("arg")) ||
                     (!isArguments && reader.name() == QStringLiteral("param")))) {
                    const QString text = reader.readElementText(QXmlStreamReader::IncludeChildElements);
                    if (isArguments) {
                        def.arguments.append(text);
                    } else {
                        def.parameters.append(text);
                    }
                } else if (reader.isStartElement()) {
                    reader.skipCurrentElement();
                }
            }
        } else if (name == QStringLiteral("arg")) {
            def.arguments.append(reader.readElementText(QXmlStreamReader::IncludeChildElements));
        } else if (name == QStringLiteral("inlineCode")) {
            def.inlineCode = reader.readElementText(QXmlStreamReader::IncludeChildElements);
        } else if (name == QStringLiteral("directives")) {
            while (!reader.hasError() && reader.readNext() != QXmlStreamReader::EndDocument) {
                if (reader.isEndElement() && reader.name() == QStringLiteral("directives")) {
                    break;
                }
                if (reader.isStartElement() && reader.name() == QStringLiteral("directive")) {
                    def.directives.append(reader.readElementText(QXmlStreamReader::IncludeChildElements));
                } else if (reader.isStartElement()) {
                    reader.skipCurrentElement();
                }
            }
        } else if (name == QStringLiteral("button") && def.type == ToolbarButtonType::Submenu) {
            if (!buttonContainerWithinLimits(++childCount, &limitError)) {
                reader.raiseError(limitError);
            } else if (const std::optional<ToolbarButtonDef> child =
                           parseButtonXml(reader, depth + 1, limits)) {
                def.children.append(*child);
            }
        } else if (name == QStringLiteral("button")) {
            reader.raiseError(QStringLiteral("only submenu buttons may contain children"));
        } else {
            reader.skipCurrentElement();
        }
        if (reader.hasError()) {
            break;
        }
    }

    if (def.type == ToolbarButtonType::Action && def.id.isEmpty()) {
        return std::nullopt;
    }
    if (def.type == ToolbarButtonType::Script) {
        if (def.scriptPath.isEmpty() && !def.command.isEmpty()) {
            def.scriptPath = def.command;
        } else if (def.command.isEmpty() && !def.scriptPath.isEmpty()) {
            def.command = def.scriptPath;
        }
    }
    return def;
}

std::optional<ToolbarDef> parseToolbarXml(QXmlStreamReader& reader)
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
    def.textMode = qBound(0, textMode, 2);
    const QString visible = attribute(reader, "visible");
    def.visible = visible != QStringLiteral("false") && visible != QStringLiteral("0");
    def.breakBefore = parseBoolAttribute(reader, "breakBefore");
    def.dynamicDrives = parseBoolAttribute(reader, "dynamicDrives");
    def.flat = parseBoolAttribute(reader, "flat");
    def.reportErrors = parseBoolAttribute(reader, "reportErrors");
    def.movable = parseBoolAttribute(reader, "movable");
    def.floatable = parseBoolAttribute(reader, "floatable");

    ButtonTreeLimits limits;
    int buttonCount = 0;
    while (!reader.hasError() && reader.readNext() != QXmlStreamReader::EndDocument) {
        if (reader.isEndElement() && reader.name() == QStringLiteral("toolbar")) {
            break;
        }
        if (reader.isStartElement() && reader.name() == QStringLiteral("button")) {
            QString limitError;
            if (!buttonContainerWithinLimits(++buttonCount, &limitError)) {
                reader.raiseError(limitError);
            } else if (const std::optional<ToolbarButtonDef> button =
                           parseButtonXml(reader, 0, &limits)) {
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

bool parseXmlBytes(const QByteArray& data, QList<ToolbarDef>* result, QString* error,
                   const QString& uidSeed)
{
    QXmlStreamReader reader(data);
    QList<ToolbarDef> parsed;
    bool sawToolbars = false;
    int toolbarCount = 0;
    while (!reader.hasError() && reader.readNext() != QXmlStreamReader::EndDocument) {
        if (reader.isStartElement() && reader.name() == QStringLiteral("toolbars")) {
            sawToolbars = true;
        } else if (reader.isStartElement() && reader.name() == QStringLiteral("toolbar")) {
            if (++toolbarCount <= kMaxToolbars) {
                if (const std::optional<ToolbarDef> toolbar = parseToolbarXml(reader)) {
                    parsed.append(*toolbar);
                }
            } else {
                reader.raiseError(QStringLiteral("too many toolbars"));
            }
        } else if (reader.isStartElement()) {
            reader.skipCurrentElement();
        }
        if (reader.hasError()) {
            break;
        }
    }
    if (reader.hasError()) {
        setError(error, QStringLiteral("invalid XML: %1").arg(reader.errorString()));
        return false;
    }
    if (!sawToolbars) {
        setError(error, QStringLiteral("XML has no toolbars root"));
        return false;
    }
    assignMissingUids(parsed, uidSeed);
    *result = parsed;
    return true;
}

void writeButtonXml(QXmlStreamWriter& writer, const ToolbarButtonDef& def)
{
    writer.writeStartElement(QStringLiteral("button"));
    writer.writeAttribute(QStringLiteral("type"), typeName(def.type));
    if (!def.uid.isEmpty()) {
        writer.writeAttribute(QStringLiteral("uid"), def.uid);
    }
    if (def.type == ToolbarButtonType::Action) {
        writer.writeAttribute(QStringLiteral("id"), def.id);
    }
    if (def.type == ToolbarButtonType::Program || def.type == ToolbarButtonType::Script) {
        const QString command = def.command.isEmpty() && def.type == ToolbarButtonType::Script
                                    ? def.scriptPath
                                    : def.command;
        writer.writeAttribute(QStringLiteral("command"), command);
    }
    if (def.type == ToolbarButtonType::Script) {
        writer.writeAttribute(QStringLiteral("scriptMode"), scriptModeName(def.scriptMode));
        writer.writeAttribute(QStringLiteral("scriptPath"), def.scriptPath);
    }
    if (def.type == ToolbarButtonType::Submenu) {
        writer.writeAttribute(QStringLiteral("submenuMode"), submenuModeName(def.submenuMode));
    }
    writer.writeAttribute(QStringLiteral("label"), def.label);
    writer.writeAttribute(QStringLiteral("icon"), def.iconPath);
    writer.writeAttribute(QStringLiteral("iconIndex"), QString::number(def.iconIndex));
    writer.writeAttribute(QStringLiteral("tooltip"), def.tooltip);
    if (def.type == ToolbarButtonType::Separator) {
        const QString styleName = def.separatorStyle == 1 ? QStringLiteral("space")
                                  : def.separatorStyle == 2 ? QStringLiteral("break")
                                                            : QStringLiteral("line");
        writer.writeAttribute(QStringLiteral("style"), styleName);
    }
    writer.writeAttribute(QStringLiteral("hotkey"), def.shortcut);
    writer.writeAttribute(QStringLiteral("workDir"), def.workingDirectory);
    writer.writeAttribute(QStringLiteral("runMode"), QString::number(qBound(0, def.runMode, 4)));
    writer.writeAttribute(QStringLiteral("loopMode"), loopModeName(def.loopMode));
    writer.writeAttribute(QStringLiteral("wait"), def.waitForExit ? QStringLiteral("true")
                                                                    : QStringLiteral("false"));
    writer.writeAttribute(QStringLiteral("throughShell"), def.throughShell ? QStringLiteral("true")
                                                                             : QStringLiteral("false"));
    writer.writeAttribute(QStringLiteral("closeShell"), def.closeShell ? QStringLiteral("true")
                                                                         : QStringLiteral("false"));

    if (def.type == ToolbarButtonType::Program || def.type == ToolbarButtonType::Script) {
        writer.writeStartElement(QStringLiteral("args"));
        for (const QString& argument : def.arguments) {
            writer.writeTextElement(QStringLiteral("arg"), argument);
        }
        writer.writeEndElement();
    }
    if (!def.parameters.isEmpty()) {
        writer.writeStartElement(QStringLiteral("params"));
        for (const QString& parameter : def.parameters) {
            writer.writeTextElement(QStringLiteral("param"), parameter);
        }
        writer.writeEndElement();
    }
    if (def.type == ToolbarButtonType::Script && !def.inlineCode.isEmpty()) {
        writer.writeTextElement(QStringLiteral("inlineCode"), def.inlineCode);
    }
    if (!def.directives.isEmpty()) {
        writer.writeStartElement(QStringLiteral("directives"));
        for (const QString& directive : def.directives) {
            writer.writeTextElement(QStringLiteral("directive"), directive);
        }
        writer.writeEndElement();
    }
    for (const ToolbarButtonDef& child : def.children) {
        writeButtonXml(writer, child);
    }
    writer.writeEndElement();
}

QByteArray xmlBytes(const QList<ToolbarDef>& defs)
{
    QByteArray data;
    QBuffer buffer(&data);
    buffer.open(QIODevice::WriteOnly);
    QXmlStreamWriter writer(&buffer);
    writer.setAutoFormatting(true);
    writer.writeStartDocument();
    writer.writeStartElement(QStringLiteral("toolbars"));
    writer.writeAttribute(QStringLiteral("version"), QStringLiteral("2"));
    const auto boolText = [](bool value) {
        return value ? QStringLiteral("true") : QStringLiteral("false");
    };
    for (const ToolbarDef& def : defs) {
        writer.writeStartElement(QStringLiteral("toolbar"));
        writer.writeAttribute(QStringLiteral("name"), def.name);
        writer.writeAttribute(QStringLiteral("position"),
                              isValidPosition(def.position) ? def.position : QStringLiteral("top"));
        writer.writeAttribute(QStringLiteral("iconSize"), QString::number(isValidIconSize(def.iconSize)
                                                                               ? def.iconSize
                                                                               : 0));
        writer.writeAttribute(QStringLiteral("buttonSize"), QString::number(
                                                                   isValidButtonSize(def.buttonSize)
                                                                       ? def.buttonSize
                                                                       : 0));
        writer.writeAttribute(QStringLiteral("textMode"), QString::number(qBound(0, def.textMode, 2)));
        writer.writeAttribute(QStringLiteral("visible"), boolText(def.visible));
        writer.writeAttribute(QStringLiteral("breakBefore"), boolText(def.breakBefore));
        writer.writeAttribute(QStringLiteral("dynamicDrives"), boolText(def.dynamicDrives));
        writer.writeAttribute(QStringLiteral("flat"), boolText(def.flat));
        writer.writeAttribute(QStringLiteral("reportErrors"), boolText(def.reportErrors));
        writer.writeAttribute(QStringLiteral("movable"), boolText(def.movable));
        writer.writeAttribute(QStringLiteral("floatable"), boolText(def.floatable));
        for (const ToolbarButtonDef& button : def.buttons) {
            writeButtonXml(writer, button);
        }
        writer.writeEndElement();
    }
    writer.writeEndElement();
    writer.writeEndDocument();
    buffer.close();
    return writer.hasError() ? QByteArray() : data;
}

QJsonObject toolbarToJson(const ToolbarDef& def)
{
    QJsonObject object;
    object.insert(QStringLiteral("name"), def.name);
    object.insert(QStringLiteral("position"), def.position);
    object.insert(QStringLiteral("iconSize"), def.iconSize);
    object.insert(QStringLiteral("buttonSize"), def.buttonSize);
    object.insert(QStringLiteral("textMode"), def.textMode);
    object.insert(QStringLiteral("visible"), def.visible);
    object.insert(QStringLiteral("breakBefore"), def.breakBefore);
    object.insert(QStringLiteral("flat"), def.flat);
    object.insert(QStringLiteral("reportErrors"), def.reportErrors);
    object.insert(QStringLiteral("movable"), def.movable);
    object.insert(QStringLiteral("floatable"), def.floatable);
    object.insert(QStringLiteral("dynamicDrives"), def.dynamicDrives);
    QJsonArray buttons;
    for (const ToolbarButtonDef& button : def.buttons) {
        buttons.append(buttonToJson(button));
    }
    object.insert(QStringLiteral("buttons"), buttons);
    return object;
}

QByteArray jsonBytes(QList<ToolbarDef> defs)
{
    assignMissingUids(defs, QStringLiteral("save"));
    QJsonArray toolbars;
    for (const ToolbarDef& def : defs) {
        toolbars.append(toolbarToJson(def));
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("toolbars"), toolbars);
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

bool validateConfigBytes(const QString& path, const QByteArray& data, QString* error)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    QList<ToolbarDef> parsed;
    if (suffix == QStringLiteral("json")) {
        return parseJsonBytes(data, &parsed, error);
    }
    if (suffix == QStringLiteral("xml")) {
        return parseXmlBytes(data, &parsed, error, path);
    }
    setError(error, QStringLiteral("unsupported toolbar file extension: %1").arg(path));
    return false;
}

bool atomicWrite(const QString& path, const QByteArray& data, QString* error)
{
    if (path.isEmpty()) {
        setError(error, QStringLiteral("path is empty"));
        return false;
    }
    const QString backupPath = path + QStringLiteral(".bak");
    const bool targetExists = QFileInfo::exists(path);
    QByteArray oldData;
    bool backupCandidateValid = false;
    if (targetExists) {
        QFile source(path);
        if (!source.open(QIODevice::ReadOnly)) {
            setError(error, QStringLiteral("could not read existing toolbar file %1")
                                .arg(path));
            return false;
        }
        oldData = source.readAll();
        if (source.error() != QFileDevice::NoError) {
            setError(error, QStringLiteral("could not read existing toolbar file %1")
                                .arg(path));
            return false;
        }
        source.close();
        QString validationError;
        backupCandidateValid = validateConfigBytes(path, oldData, &validationError);
        // Invalid primary bytes are never promoted to .bak. A valid new write
        // may therefore repair the primary while retaining any good recovery.
    }

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        setError(error, QStringLiteral("could not open %1 for writing").arg(path));
        return false;
    }
    if (file.write(data) != data.size() || !file.commit()) {
        setError(error, QStringLiteral("could not atomically write %1").arg(path));
        return false;
    }
    if (backupCandidateValid) {
        QSaveFile backup(backupPath);
        if (!backup.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
            backup.write(oldData) != oldData.size() || !backup.commit()) {
            // The new primary is already committed; QSaveFile preserves the
            // previous backup if this maintenance write fails.
            qWarning().noquote() << "Toolbar saved, but backup update failed:" << backupPath;
        }
    }
    return true;
}

template <typename Parser>
QList<ToolbarDef> loadWithBackup(const QString& path, Parser parser, QString* error)
{
    QString primaryError;
    QFile file(path);
    if (file.open(QIODevice::ReadOnly)) {
        const QByteArray data = file.readAll();
        QList<ToolbarDef> result;
        if (parser(data, &result, &primaryError)) {
            setError(error, {});
            return result;
        }
    } else {
        primaryError = QStringLiteral("could not open %1").arg(path);
    }

    const QString backupPath = path + QStringLiteral(".bak");
    QFile backup(backupPath);
    if (backup.open(QIODevice::ReadOnly)) {
        const QByteArray data = backup.readAll();
        QList<ToolbarDef> result;
        if (parser(data, &result, error)) {
            setError(error, {});
            return result;
        }
    }
    setError(error, primaryError.isEmpty() ? QStringLiteral("could not load %1").arg(path)
                                           : primaryError);
    return {};
}

ToolbarButtonDef makeActionButton(const char* id)
{
    ToolbarButtonDef def;
    def.uid = newUid();
    def.type = ToolbarButtonType::Action;
    def.id = QString::fromLatin1(id);
    return def;
}

ToolbarButtonDef makeSeparatorButton(int separatorStyle = 0)
{
    ToolbarButtonDef def;
    def.uid = newUid();
    def.type = ToolbarButtonType::Separator;
    def.separatorStyle = separatorStyle;
    return def;
}

ToolbarButtonDef makeProgramButton(const char* command, const char* label)
{
    ToolbarButtonDef def;
    def.uid = newUid();
    def.type = ToolbarButtonType::Program;
    def.command = QString::fromLatin1(command);
    def.label = QString::fromLatin1(label);
    def.tooltip = QString::fromLatin1(label);
    return def;
}

}  // namespace

QJsonObject toolbarButtonToJson(const ToolbarButtonDef& button)
{
    ButtonTreeLimits limits;
    limits.limitTotal = true;
    if (!buttonTreeWithinLimits(button, 0, &limits, nullptr)) {
        return {};
    }
    return buttonToJson(button);
}

bool toolbarButtonFromJson(const QJsonObject& object, ToolbarButtonDef* button, QString* error)
{
    if (button == nullptr) {
        setError(error, QStringLiteral("button output is null"));
        return false;
    }
    QString localError;
    ButtonTreeLimits limits;
    limits.limitTotal = true;
    if (!parseButtonJson(object, button, &localError, 0, true, &limits)) {
        setError(error, localError);
        return false;
    }
    setError(error, {});
    return true;
}

QByteArray serializeToolbarButton(const ToolbarButtonDef& button)
{
    const QJsonObject object = toolbarButtonToJson(button);
    if (object.isEmpty()) {
        return {};
    }
    QJsonObject root;
    root.insert(QStringLiteral("format"), QStringLiteral("FileCommander.ToolbarButton"));
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("button"), object);
    const QByteArray data = QJsonDocument(root).toJson(QJsonDocument::Indented);
    return data.size() <= kMaxClipboardBytes ? data : QByteArray();
}

bool deserializeToolbarButton(const QByteArray& data, ToolbarButtonDef* button, QString* error)
{
    if (button == nullptr) {
        setError(error, QStringLiteral("button output is null"));
        return false;
    }
    if (data.size() > kMaxClipboardBytes) {
        setError(error, QStringLiteral("clipboard JSON is too large"));
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(data, &parseError);
    if (document.isNull() || !document.isObject()) {
        setError(error, QStringLiteral("invalid clipboard JSON: %1").arg(parseError.errorString()));
        return false;
    }
    const QJsonObject root = document.object();
    if (!hasOnlyKeys(root, {QStringLiteral("format"), QStringLiteral("version"),
                            QStringLiteral("button")}, error, QStringLiteral("clipboard"))) {
        return false;
    }
    if (!root.contains(QStringLiteral("format")) ||
        !root.value(QStringLiteral("format")).isString() ||
        root.value(QStringLiteral("format")).toString() != QStringLiteral("FileCommander.ToolbarButton")) {
        setError(error, QStringLiteral("invalid clipboard format"));
        return false;
    }
    int version = 0;
    if (!root.contains(QStringLiteral("version")) ||
        !jsonInt(root.value(QStringLiteral("version")), &version) || version != 1) {
        setError(error, QStringLiteral("unsupported clipboard version"));
        return false;
    }
    if (!root.contains(QStringLiteral("button")) ||
        !root.value(QStringLiteral("button")).isObject()) {
        setError(error, QStringLiteral("clipboard button must be an object"));
        return false;
    }
    return toolbarButtonFromJson(root.value(QStringLiteral("button")).toObject(), button, error);
}

QString ToolbarDefinitions::filePath()
{
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("toolbars.json"));
}

QString ToolbarDefinitions::legacyFilePath()
{
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("toolbars.xml"));
}

QList<ToolbarDef> ToolbarDefinitions::loadFromFile(const QString& path, QString* error)
{
    setError(error, {});
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QStringLiteral("json")) {
        return loadWithBackup(path, parseJsonBytes,
                              error);
    }
    if (suffix == QStringLiteral("xml")) {
        const auto parser = [&path](const QByteArray& data, QList<ToolbarDef>* result,
                                    QString* parserError) {
            return parseXmlBytes(data, result, parserError, path);
        };
        return loadWithBackup(path, parser, error);
    }
    setError(error, QStringLiteral("unsupported toolbar file extension: %1").arg(path));
    return {};
}

bool ToolbarDefinitions::saveToFile(const QString& path, const QList<ToolbarDef>& defs, QString* error)
{
    setError(error, {});
    const QString suffix = QFileInfo(path).suffix().toLower();
    // Check the in-memory trees before recursive UID generation/encoding and
    // before atomicWrite can touch either the primary or its backup.
    if (!toolbarTreesWithinLimits(defs, error)) {
        return false;
    }
    QByteArray data;
    if (suffix == QStringLiteral("json")) {
        data = jsonBytes(defs);
        // Validate the exact encoded document before touching the target or its
        // backup, including the same size and schema limits used by loading.
        QList<ToolbarDef> validated;
        QString validationError;
        if (!parseJsonBytes(data, &validated, &validationError)) {
            setError(error, QStringLiteral("Could not save toolbar JSON: %1").arg(validationError));
            return false;
        }
    } else if (suffix == QStringLiteral("xml")) {
        for (const ToolbarDef& def : defs) {
            for (const ToolbarButtonDef& button : def.buttons) {
                if (!xmlButtonTreeIsRepresentable(button, error)) {
                    return false;
                }
            }
        }
        QList<ToolbarDef> copy = defs;
        assignMissingUids(copy, QStringLiteral("xml-save"));
        data = xmlBytes(copy);
        QList<ToolbarDef> validated;
        if (!parseXmlBytes(data, &validated, error, path)) {
            return false;
        }
    } else {
        setError(error, QStringLiteral("unsupported toolbar file extension: %1").arg(path));
        return false;
    }
    if (data.isEmpty()) {
        setError(error, QStringLiteral("could not serialize toolbar definitions"));
        return false;
    }
    return atomicWrite(path, data, error);
}

QList<ToolbarDef> ToolbarDefinitions::load()
{
    const QString jsonPath = filePath();
    if (QFileInfo::exists(jsonPath) || QFileInfo::exists(jsonPath + QStringLiteral(".bak"))) {
        QString error;
        const QList<ToolbarDef> loaded = loadFromFile(jsonPath, &error);
        if (!error.isEmpty()) {
            qWarning().noquote() << "Could not load toolbar JSON:" << error;
        }
        return loaded;
    }

    const QString xmlPath = legacyFilePath();
    if (!QFileInfo::exists(xmlPath) && !QFileInfo::exists(xmlPath + QStringLiteral(".bak"))) {
        return {};
    }
    QString error;
    const QList<ToolbarDef> migrated = loadFromFile(xmlPath, &error);
    if (error.isEmpty()) {
        QString saveError;
        if (!saveToFile(jsonPath, migrated, &saveError)) {
            qWarning().noquote() << "Could not save migrated toolbar JSON:" << saveError;
        }
    } else {
        qWarning().noquote() << "Could not load legacy toolbar XML:" << error;
    }
    return migrated;
}

QList<ToolbarDef> ToolbarDefinitions::load(const QString& path)
{
    QString error;
    return loadFromFile(path, &error);
}

bool ToolbarDefinitions::save(const QList<ToolbarDef>& defs)
{
    QString error;
    return saveToFile(filePath(), defs, &error);
}

bool ToolbarDefinitions::save(const QList<ToolbarDef>& defs, const QString& path)
{
    QString error;
    return saveToFile(path, defs, &error);
}

QList<ToolbarDef> ToolbarDefinitions::defaultMainToolbar()
{
    ToolbarDef main;
    main.name = QStringLiteral("Main Toolbar");
    main.position = QStringLiteral("top");
    main.iconSize = 0;
    main.textMode = 0;
    main.visible = true;
    // Separators use style 1 (space): the 12 px gap divides button groups
    // visibly on dark and light themes, where a 1 px line is nearly invisible.
    main.buttons = {makeActionButton("refresh"),          makeSeparatorButton(1),
                    makeActionButton("briefView"),       makeActionButton("detailsView"),
                    makeActionButton("thumbsView"),      makeActionButton("separateTree"),
                    makeSeparatorButton(1),              makeActionButton("flatView"),
                    makeSeparatorButton(1),              makeActionButton("invertSelection"),
                    makeSeparatorButton(1),              makeActionButton("back"),
                    makeActionButton("forward"),         makeSeparatorButton(1),
                    makeActionButton("createArchive"),   makeActionButton("unpackArchive"),
                    makeSeparatorButton(1),              makeActionButton("networkConnect"),
                    makeActionButton("networkConnectNew"), makeSeparatorButton(1),
                    makeActionButton("find"),            makeActionButton("multiRename"),
                    makeActionButton("sync"),            makeActionButton("copyFullNames"),
                    makeSeparatorButton(1),              makeProgramButton("notepad.exe", "Notepad")};
    return {main};
}

}  // namespace fc
