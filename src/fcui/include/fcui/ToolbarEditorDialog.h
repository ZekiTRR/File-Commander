#pragma once

#include "fcui/ToolbarDefinitions.h"
#include "fcui/PlaceholderExpander.h"

#include <QDialog>
#include <QHash>
#include <QStringList>

#include <functional>

class QComboBox;
class QHBoxLayout;
class QLineEdit;
class QListWidget;
class QMenu;
class QPushButton;
class QWidget;

namespace fc {

namespace uistyle {
class SegmentedControl;
class ToggleSwitch;
}

// Modal editor for toolbars.json (Double-Commander-style: a list of toolbars
// on the left, the selected toolbar's buttons in the right column with a
// live preview, and an inspector for per-toolbar position/icon-size/text-mode/
// visibility settings). Works on an in-memory copy; nothing is written until
// Save is pressed, which persists via ToolbarDefinitions::save() and emits
// changed().
//
// The button list shows the selected toolbar's top-level buttons only.
// Submenu children are edited recursively in the per-button dialog.
class ToolbarEditorDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit ToolbarEditorDialog(const QStringList& knownActionIds, QWidget* parent = nullptr,
                                 const QHash<QString, QString>& actionCategories = {});

    // Shared per-button edit dialogs, also used by the Settings toolbars
    // page. Each returns true when accepted and updates def in place.
    static bool editActionButton(QWidget* parent, ToolbarButtonDef& def, const QStringList& knownActionIds,
                                 const QHash<QString, QString>& actionCategories = {});
    static bool editProgramButton(QWidget* parent, ToolbarButtonDef& def);
    using ContextProvider = std::function<placeholders::Context()>;
    static bool editProgramButton(QWidget* parent, ToolbarButtonDef& def, const ContextProvider& contextProvider);
    static bool editSubmenuButton(QWidget* parent, ToolbarButtonDef& def,
                                  const QStringList& knownActionIds = {},
                                  const QHash<QString, QString>& actionCategories = {},
                                  const ContextProvider& contextProvider = {});
    static bool editSeparatorButton(QWidget* parent, ToolbarButtonDef& def);
    static bool editScriptButton(QWidget* parent, ToolbarButtonDef& def);
    static bool editScriptButton(QWidget* parent, ToolbarButtonDef& def, const ContextProvider& contextProvider);
    void setContextProvider(ContextProvider provider);

    // Recursive find & replace over one toolbar's buttons (incl. submenu
    // children). Returns the number of replacements made.
    static int searchReplaceInToolbar(QWidget* parent, ToolbarDef& bar);

signals:
    void changed();
    // Live preview of in-memory edits (not yet persisted until Save).
    void previewChanged(const QList<ToolbarDef>& defs);

private:
    void buildUi();
    [[nodiscard]] int currentToolbarIndex() const;
    [[nodiscard]] bool currentToolbarIsDynamic() const;
    void commitSettings();
    void loadSettingsForCurrent();
    void refreshToolbarList();
    void refreshButtonList();
    void rebuildPreview();
    [[nodiscard]] QString buttonDisplayText(const ToolbarButtonDef& def) const;
    [[nodiscard]] QString uniqueToolbarName(const QString& wanted) const;
    void insertButton(const ToolbarButtonDef& def);
    void addActionButton();
    void addProgramButton();
    void addScriptButton();
    void addSubmenuButton();
    void editSelectedButton();
    void deleteSelectedButton();
    void duplicateSelectedButton();
    void moveSelectedButton(int direction);
    void reorderButtonsFromList(int destRow);
    bool saveToFile();
    bool editActionDef(ToolbarButtonDef& def);
    [[nodiscard]] int selectedButtonIndex() const;
    QStringList m_knownActionIds;
    QHash<QString, QString> m_knownActionCategories;
    QList<ToolbarDef> m_toolbars;
    int m_currentIndex = -1;
    bool m_loading = false;
    bool m_previewEnabled = false;
    bool m_toolbarConfigValid = true;
    ContextProvider m_contextProvider;
    QLineEdit* m_buttonFilter = nullptr;              // NOLINT: Qt-parented widget
    QListWidget* m_toolbarList = nullptr;             // NOLINT: Qt-parented widget
    QListWidget* m_buttonList = nullptr;              // NOLINT: Qt-parented widget
    QPushButton* m_addButton = nullptr;               // NOLINT: Qt-parented widget
    QMenu* m_addMenu = nullptr;                       // NOLINT: Qt-parented widget
    uistyle::SegmentedControl* m_positionCombo = nullptr; // NOLINT: Qt-parented widget
    uistyle::SegmentedControl* m_iconSizeCombo = nullptr; // NOLINT: Qt-parented widget
    QComboBox* m_buttonSizeCombo = nullptr;           // NOLINT: Qt-parented widget
    uistyle::SegmentedControl* m_textModeCombo = nullptr; // NOLINT: Qt-parented widget
    uistyle::ToggleSwitch* m_visibleCheck = nullptr;  // NOLINT: Qt-parented widget
    uistyle::ToggleSwitch* m_breakBeforeCheck = nullptr; // NOLINT: Qt-parented widget
    uistyle::ToggleSwitch* m_flatCheck = nullptr;     // NOLINT: Qt-parented widget
    uistyle::ToggleSwitch* m_reportErrorsCheck = nullptr; // NOLINT: Qt-parented widget
    uistyle::ToggleSwitch* m_movableCheck = nullptr;  // NOLINT: Qt-parented widget
    uistyle::ToggleSwitch* m_floatableCheck = nullptr; // NOLINT: Qt-parented widget
    QPushButton* m_deleteToolbarButton = nullptr;     // NOLINT: Qt-parented widget
    QPushButton* m_renameToolbarButton = nullptr;     // NOLINT: Qt-parented widget
    QPushButton* m_duplicateToolbarButton = nullptr;  // NOLINT: Qt-parented widget
    QPushButton* m_editButtonButton = nullptr;        // NOLINT: Qt-parented widget
    QPushButton* m_deleteButtonButton = nullptr;      // NOLINT: Qt-parented widget
    QPushButton* m_duplicateButtonButton = nullptr;   // NOLINT: Qt-parented widget
    QPushButton* m_moveUpButton = nullptr;            // NOLINT: Qt-parented widget
    QPushButton* m_moveDownButton = nullptr;          // NOLINT: Qt-parented widget
    QPushButton* m_searchReplaceButton = nullptr;     // NOLINT: Qt-parented widget
    QWidget* m_previewFrame = nullptr;                // NOLINT: Qt-parented widget
    QHBoxLayout* m_previewLayout = nullptr;           // NOLINT: owned by m_previewFrame
};

}  // namespace fc
