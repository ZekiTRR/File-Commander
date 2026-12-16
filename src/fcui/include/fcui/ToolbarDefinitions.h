#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <QUuid>

namespace fc {

enum class ToolbarButtonType
{
    Action,
    Program,
    Separator,
    Submenu,
    Script
};

enum class ToolbarScriptMode { File, Inline };
enum class ToolbarLoopMode { Auto, PerFile, Once };
enum class ToolbarSubmenuMode { Flyout, Subbar };

struct ToolbarButtonDef
{
    ToolbarButtonType type = ToolbarButtonType::Action;
    QString id;             // Action: id in MainWindow's toolbar-action registry
    QString command;        // Program: executable
    QStringList arguments;  // Program: one entry per argument
    QString label;          // Caption override / submenu caption (empty = action text)
    QString iconPath;       // Optional icon file (png/ico/icl/dll/...); empty = default icon
    int iconIndex = 0;      // Zero-based index into an icon library (icl/dll/exe/ico)
    QString tooltip;
    int separatorStyle = 0; // Separator only: 0 line, 1 space (divider), 2 line break (new row)
    QStringList parameters;   // Action: parameters for parameterized internal commands
    // Program launch options (placeholders expand in workingDirectory):
    QString workingDirectory;
    QString shortcut;         // Optional per-button hotkey (e.g. "Ctrl+Shift+X")
    int runMode = 0;          // 0 normal, 1 terminal stay, 2 terminal close, 3 hidden, 4 elevated
    bool waitForExit = false;
    bool throughShell = false; // run via a generated .bat (one call per invocation)
    bool closeShell = true;    // throughShell: /C (close) vs /K (stay open)
    QList<ToolbarButtonDef> children;  // Submenu: nested buttons
    QString uid = QStringLiteral("btn_") + QUuid::createUuid().toString(QUuid::WithoutBraces);
    ToolbarScriptMode scriptMode = ToolbarScriptMode::File;
    QString scriptPath;
    QString inlineCode;
    ToolbarLoopMode loopMode = ToolbarLoopMode::Auto;
    QStringList directives;
    ToolbarSubmenuMode submenuMode = ToolbarSubmenuMode::Flyout;
};

struct ToolbarDef
{
    QString name;
    QString position = QStringLiteral("top");  // top | bottom | left | right
    int iconSize = 0;                          // 0 = auto (global zoom), else px (16/24/32/48)
    int buttonSize = 0;                        // 0 = auto, else square button px (20..80)
    int textMode = 0;                          // 0 icon only, 1 beside icon, 2 under icon
    bool visible = true;
    bool breakBefore = false;   // Start a new row on this edge (stacked bars)
    bool flat = false;          // Flat buttons (no 3D frame)
    bool reportErrors = false;  // Report launch/command failures to the user
    bool movable = false;       // Allow dragging the bar to another position
    bool floatable = false;     // Allow detaching the bar as a floating palette
    // Buttons are generated from the mounted drives when the bar is built;
    // def.buttons is not edited for this bar.
    bool dynamicDrives = false;
    QList<ToolbarButtonDef> buttons;
};

// Persistent toolbar layout (toolbars.json, with legacy toolbars.xml import).
// Double-Commander-style concepts only (button types, dock position,
// icon size, captions); the XML schema below is our own:
//
//   <toolbars version="2">
//     <toolbar name="Main Toolbar" position="top" iconSize="0" buttonSize="0"
//              textMode="0" visible="true" breakBefore="false" flat="false"
//              reportErrors="false" movable="false" floatable="false"
//              dynamicDrives="false">
//       <button type="action" id="copy" label=".." icon=".." tooltip=".."/>
//       <button type="program" command=".." label=".." icon=".." tooltip="..">
//         <args><arg>..</arg></args>
//       </button>
//       <button type="separator" style="line|space|break"/>
//       <button type="submenu" label=".." icon=".." tooltip="..">
//         ... nested <button> children ...
//       </button>
//     </toolbar>
//   </toolbars>
// Multiple toolbars on one edge stack as separate rows when breakBefore
// is set (new bars created in the editors default to breakBefore).
// A toolbar with dynamicDrives="true" shows one button per mounted drive
// instead of its stored <button> children.
class ToolbarDefinitions final
{
public:
    [[nodiscard]] static QString filePath();  // <exeDir>/toolbars.json
    [[nodiscard]] static QString legacyFilePath();  // <exeDir>/toolbars.xml
    // Returns an empty list when no valid document can be loaded. Invalid
    // legacy XML entries are skipped; invalid JSON is rejected as a document.
    [[nodiscard]] static QList<ToolbarDef> load();
    // Explicit-path operations never trigger legacy migration.
    [[nodiscard]] static QList<ToolbarDef> load(const QString& path);
    static bool save(const QList<ToolbarDef>& defs);
    static bool save(const QList<ToolbarDef>& defs, const QString& path);
    [[nodiscard]] static QList<ToolbarDef> loadFromFile(const QString& path, QString* error = nullptr);
    static bool saveToFile(const QString& path, const QList<ToolbarDef>& defs, QString* error = nullptr);
    // Built-in layout mirroring MainWindow's registerToolbarAction() ids, in
    // registration order: back, forward, up, refresh | copy, move, delete,
    // view | settings, duplicate | copyfiles, cutfiles, pastefiles |
    // attributes, runas, shortcut (separators "|" between those groups).
    // NOTE: these are the toolbar-registry ids, not the hotkey-registry ids
    // ("goBack"/"goForward" there, "back"/"forward" here).
    [[nodiscard]] static QList<ToolbarDef> defaultMainToolbar();

private:
    ToolbarDefinitions() = delete;
};

}  // namespace fc

namespace fc {
QJsonObject toolbarButtonToJson(const ToolbarButtonDef& button);
bool toolbarButtonFromJson(const QJsonObject& object, ToolbarButtonDef* button, QString* error = nullptr);
QByteArray serializeToolbarButton(const ToolbarButtonDef& button);
bool deserializeToolbarButton(const QByteArray& data, ToolbarButtonDef* button, QString* error = nullptr);
}  // namespace fc
