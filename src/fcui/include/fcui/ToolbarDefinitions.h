#pragma once

#include <QList>
#include <QString>
#include <QStringList>

namespace fc {

enum class ToolbarButtonType
{
    Action,
    Program,
    Separator,
    Submenu
};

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
    QList<ToolbarButtonDef> children;  // Submenu: nested buttons
};

struct ToolbarDef
{
    QString name;
    QString position = QStringLiteral("top");  // top | bottom | left | right
    int iconSize = 0;                          // 0 = auto (global zoom), else px (16/24/32/48)
    int textMode = 0;                          // 0 icon only, 1 beside icon, 2 under icon
    bool visible = true;
    QList<ToolbarButtonDef> buttons;
};

// Persistent (toolbars.xml next to the executable) toolbar layout.
// Double-Commander-style concepts only (button types, dock position,
// icon size, captions); the XML schema below is our own:
//
//   <toolbars>
//     <toolbar name="Main Toolbar" position="top" iconSize="0" textMode="0" visible="true">
//       <button type="action" id="copy" label=".." icon=".." tooltip=".."/>
//       <button type="program" command=".." label=".." icon=".." tooltip="..">
//         <args><arg>..</arg></args>
//       </button>
//       <button type="separator"/>
//       <button type="submenu" label=".." icon=".." tooltip="..">
//         ... nested <button> children ...
//       </button>
//     </toolbar>
//   </toolbars>
class ToolbarDefinitions final
{
public:
    [[nodiscard]] static QString filePath();  // <exeDir>/toolbars.xml
    // Returns an empty list when the file is missing or is not well-formed XML
    // with a <toolbars> root. Malformed individual entries (a toolbar without
    // a name, an action without an id, a program without a command, an unknown
    // button type) are skipped without losing the remaining entries.
    [[nodiscard]] static QList<ToolbarDef> load();
    static bool save(const QList<ToolbarDef>& defs);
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
