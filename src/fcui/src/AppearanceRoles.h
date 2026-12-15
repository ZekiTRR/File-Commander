#pragma once

#include <QCoreApplication>
#include <QList>
#include <QPalette>
#include <QString>

namespace fcappearance {

struct Region {
    QString id;
    QString label;
};

namespace detail {

struct ElementRegion {
    QString id;
    QString parent;
    const char *label;
    int paneNumber;
};

inline const QList<ElementRegion> &elementRegions()
{
    static const QList<ElementRegion> elements = [] {
        QList<ElementRegion> result;
        for (int i = 0; i < 4; ++i) {
            const QString prefix = QStringLiteral("pane.%1.").arg(i);
            result.append(ElementRegion{prefix + QStringLiteral("pathEdit"), QStringLiteral("path"), QT_TRANSLATE_NOOP("AppearanceRoles", "Panel %1: path field"), i + 1});
            result.append(ElementRegion{prefix + QStringLiteral("filterEdit"), QStringLiteral("inputs"), QT_TRANSLATE_NOOP("AppearanceRoles", "Panel %1: filter field"), i + 1});
            result.append(ElementRegion{prefix + QStringLiteral("driveCombo"), QStringLiteral("drives"), QT_TRANSLATE_NOOP("AppearanceRoles", "Panel %1: drive selector"), i + 1});
            result.append(ElementRegion{prefix + QStringLiteral("statusLabel"), QStringLiteral("status"), QT_TRANSLATE_NOOP("AppearanceRoles", "Panel %1: status label"), i + 1});
            result.append(ElementRegion{prefix + QStringLiteral("files"), QStringLiteral("panels"), QT_TRANSLATE_NOOP("AppearanceRoles", "Panel %1: file list"), i + 1});
            result.append(ElementRegion{prefix + QStringLiteral("header"), QStringLiteral("header"), QT_TRANSLATE_NOOP("AppearanceRoles", "Panel %1: column headers"), i + 1});
            result.append(ElementRegion{prefix + QStringLiteral("tree"), QStringLiteral("tree"), QT_TRANSLATE_NOOP("AppearanceRoles", "Panel %1: directory tree"), i + 1});
        }
        result.append(ElementRegion{QStringLiteral("main.commandLine"), QStringLiteral("command"), QT_TRANSLATE_NOOP("AppearanceRoles", "Main window: command line"), 0});
        result.append(ElementRegion{QStringLiteral("main.operationsDock"), QStringLiteral("interface"), QT_TRANSLATE_NOOP("AppearanceRoles", "Main window: operations panel"), 0});
        result.append(ElementRegion{QStringLiteral("main.menuBar"), QStringLiteral("menuBar"), QT_TRANSLATE_NOOP("AppearanceRoles", "Main window: menu bar"), 0});
        result.append(ElementRegion{QStringLiteral("main.statusBar"), QStringLiteral("status"), QT_TRANSLATE_NOOP("AppearanceRoles", "Main window: status bar"), 0});
        return result;
    }();
    return elements;
}

} // namespace detail

inline QString parentRegion(const QString &id)
{
    for (const auto &element : detail::elementRegions()) {
        if (element.id == id)
            return element.parent;
    }
    return {};
}

inline QList<Region> regions()
{
    QList<Region> result = {
        {QStringLiteral("global"), QCoreApplication::translate("AppearanceRoles", "Entire application")},
        {QStringLiteral("interface"), QCoreApplication::translate("AppearanceRoles", "Main interface")},
        {QStringLiteral("panels"), QCoreApplication::translate("AppearanceRoles", "File panels")},
        {QStringLiteral("header"), QCoreApplication::translate("AppearanceRoles", "Column headers")},
        {QStringLiteral("tabs"), QCoreApplication::translate("AppearanceRoles", "Panel tabs")},
        {QStringLiteral("path"), QCoreApplication::translate("AppearanceRoles", "Path bar")},
        {QStringLiteral("drives"), QCoreApplication::translate("AppearanceRoles", "Drive bar")},
        {QStringLiteral("tree"), QCoreApplication::translate("AppearanceRoles", "Directory tree")},
        {QStringLiteral("status"), QCoreApplication::translate("AppearanceRoles", "Status bar")},
        {QStringLiteral("toolbar"), QCoreApplication::translate("AppearanceRoles", "Toolbars")},
        {QStringLiteral("menuBar"), QCoreApplication::translate("AppearanceRoles", "Menu bar")},
        {QStringLiteral("menu"), QCoreApplication::translate("AppearanceRoles", "Menus")},
        {QStringLiteral("submenu"), QCoreApplication::translate("AppearanceRoles", "Submenus")},
        {QStringLiteral("buttons"), QCoreApplication::translate("AppearanceRoles", "Buttons")},
        {QStringLiteral("inputs"), QCoreApplication::translate("AppearanceRoles", "Input fields")},
        {QStringLiteral("lists"), QCoreApplication::translate("AppearanceRoles", "Lists")},
        {QStringLiteral("dialogs"), QCoreApplication::translate("AppearanceRoles", "Dialogs")},
        {QStringLiteral("settings"), QCoreApplication::translate("AppearanceRoles", "Settings")},
        {QStringLiteral("tooltip"), QCoreApplication::translate("AppearanceRoles", "Tooltips")},
        {QStringLiteral("command"), QCoreApplication::translate("AppearanceRoles", "Command line")},
        {QStringLiteral("functionKeys"), QCoreApplication::translate("AppearanceRoles", "Function key bar")},
        {QStringLiteral("viewer"), QCoreApplication::translate("AppearanceRoles", "File viewer")},
        {QStringLiteral("editor"), QCoreApplication::translate("AppearanceRoles", "Text editor")},
        {QStringLiteral("progress"), QCoreApplication::translate("AppearanceRoles", "Progress bars")},
        {QStringLiteral("scrollbars"), QCoreApplication::translate("AppearanceRoles", "Scroll bars")},
        {QStringLiteral("splitter"), QCoreApplication::translate("AppearanceRoles", "Panel splitter")},
    };
    for (const auto &element : detail::elementRegions()) {
        const QString label = QCoreApplication::translate("AppearanceRoles", element.label);
        result.append(Region{element.id, element.paneNumber ? label.arg(element.paneNumber) : label});
    }
    return result;
}

struct Role {
    QString id;
    QString label;
    QPalette::ColorRole role;
    QPalette::ColorGroup group;
};

inline QList<Role> roles()
{
    using P = QPalette;
    const QList<Role> common = {
        {QStringLiteral("Window"), QCoreApplication::translate("AppearanceRoles", "Window background"), P::Window, P::All},
        {QStringLiteral("WindowText"), QCoreApplication::translate("AppearanceRoles", "Window text"), P::WindowText, P::All},
        {QStringLiteral("Base"), QCoreApplication::translate("AppearanceRoles", "Field and list background"), P::Base, P::All},
        {QStringLiteral("AlternateBase"), QCoreApplication::translate("AppearanceRoles", "Alternate row background"), P::AlternateBase, P::All},
        {QStringLiteral("Text"), QCoreApplication::translate("AppearanceRoles", "Field and list text"), P::Text, P::All},
        {QStringLiteral("PlaceholderText"), QCoreApplication::translate("AppearanceRoles", "Placeholder text"), P::PlaceholderText, P::All},
        {QStringLiteral("Button"), QCoreApplication::translate("AppearanceRoles", "Button background"), P::Button, P::All},
        {QStringLiteral("ButtonText"), QCoreApplication::translate("AppearanceRoles", "Button text"), P::ButtonText, P::All},
        {QStringLiteral("Highlight"), QCoreApplication::translate("AppearanceRoles", "Selection background"), P::Highlight, P::All},
        {QStringLiteral("HighlightedText"), QCoreApplication::translate("AppearanceRoles", "Selected text"), P::HighlightedText, P::All},
        {QStringLiteral("Accent"), QCoreApplication::translate("AppearanceRoles", "Accent color"), P::Accent, P::All},
        {QStringLiteral("Link"), QCoreApplication::translate("AppearanceRoles", "Link"), P::Link, P::All},
        {QStringLiteral("LinkVisited"), QCoreApplication::translate("AppearanceRoles", "Visited link"), P::LinkVisited, P::All},
        {QStringLiteral("ToolTipBase"), QCoreApplication::translate("AppearanceRoles", "Tooltip background"), P::ToolTipBase, P::All},
        {QStringLiteral("ToolTipText"), QCoreApplication::translate("AppearanceRoles", "Tooltip text"), P::ToolTipText, P::All},
        {QStringLiteral("BrightText"), QCoreApplication::translate("AppearanceRoles", "Bright text"), P::BrightText, P::All},
        {QStringLiteral("Light"), QCoreApplication::translate("AppearanceRoles", "Light edge"), P::Light, P::All},
        {QStringLiteral("Midlight"), QCoreApplication::translate("AppearanceRoles", "Medium light edge"), P::Midlight, P::All},
        {QStringLiteral("Mid"), QCoreApplication::translate("AppearanceRoles", "Midtone edge"), P::Mid, P::All},
        {QStringLiteral("Dark"), QCoreApplication::translate("AppearanceRoles", "Dark edge"), P::Dark, P::All},
        {QStringLiteral("Shadow"), QCoreApplication::translate("AppearanceRoles", "Shadow"), P::Shadow, P::All},
    };

    QList<Role> result = common;
    result.reserve(common.size() * 3);
    const QString disabled = QCoreApplication::translate("AppearanceRoles", "Disabled: %1");
    const QString inactive = QCoreApplication::translate("AppearanceRoles", "Inactive: %1");
    for (const Role &entry : common)
        result.append(Role{QStringLiteral("Disabled.") + entry.id, disabled.arg(entry.label), entry.role, P::Disabled});
    for (const Role &entry : common)
        result.append(Role{QStringLiteral("Inactive.") + entry.id, inactive.arg(entry.label), entry.role, P::Inactive});
    return result;
}

inline QList<Role> specialRoles(const QString &region)
{
    using P = QPalette;
    if (region == QStringLiteral("panels")) {
        return {
            {QStringLiteral("NewFile"), QCoreApplication::translate("AppearanceRoles", "Recently modified text (under 1 hour)"), P::NoRole, P::All},
            {QStringLiteral("RecentFile"), QCoreApplication::translate("AppearanceRoles", "Recently modified text (1 hour or more)"), P::NoRole, P::All},
            {QStringLiteral("CutFile"), QCoreApplication::translate("AppearanceRoles", "Cut file text"), P::NoRole, P::All},
            {QStringLiteral("MarkedFile"), QCoreApplication::translate("AppearanceRoles", "Marked file text"), P::NoRole, P::All},
            {QStringLiteral("MarkedBackground"), QCoreApplication::translate("AppearanceRoles", "Marked file background"), P::NoRole, P::All},
            {QStringLiteral("Folder"), QCoreApplication::translate("AppearanceRoles", "Folder name"), P::NoRole, P::All},
            {QStringLiteral("SecondaryText"), QCoreApplication::translate("AppearanceRoles", "Secondary text"), P::NoRole, P::All},
        };
    }
    if (region == QStringLiteral("tabs")) {
        return {
            {QStringLiteral("ActiveTab"), QCoreApplication::translate("AppearanceRoles", "Active tab background"), P::NoRole, P::All},
            {QStringLiteral("InactiveTab"), QCoreApplication::translate("AppearanceRoles", "Inactive tab background"), P::NoRole, P::All},
            {QStringLiteral("ActiveTabText"), QCoreApplication::translate("AppearanceRoles", "Active tab text"), P::NoRole, P::All},
            {QStringLiteral("InactiveTabText"), QCoreApplication::translate("AppearanceRoles", "Inactive tab text"), P::NoRole, P::All},
        };
    }
    return {};
}

inline QString colorKey(const QString &region, const QString &role)
{
    return QStringLiteral("appearance/colorsV1/") + region + QLatin1Char('/') + role;
}

inline QString fontKey(const QString &region)
{
    return QStringLiteral("appearance/fontsV1/") + region;
}

} // namespace fcappearance
